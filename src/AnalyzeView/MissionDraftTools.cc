/**
 * @file MissionDraftTools.cc
 * @brief Translate model requests into validated isolated ordinary mission drafts.
 * @author Codex
 * @date 2026-11-12
 * @ingroup AnalyzeView
 */
#include "MissionDraftTools.h"

#include <QtCore/QObject>

#include "AIToolSchema.h"
#include "MissionPlanningService.h"

namespace
{
// Match the supported ordinary-mission input domain; the service also validates every value.
constexpr int MAX_WAYPOINTS = 50;
constexpr int MAX_LABEL_LENGTH = 32;
constexpr double MIN_ALTITUDE_M = 1.0;
constexpr double MAX_ALTITUDE_M = 500.0;
constexpr double MIN_SPEED_M_S = 0.5;
constexpr double MAX_SPEED_M_S = 20.0;
constexpr double MIN_AMSL_M = -1000.0;
constexpr double MAX_AMSL_M = 10000.0;

QJsonObject objectSchema(const QJsonObject &properties, const QJsonArray &required = {})
{
    return {{"type", "object"}, {"properties", properties}, {"required", required}, {"additionalProperties", false}};
}

QJsonObject numberSchema(double minimum, double maximum, const QString &description)
{
    return {{"type", "number"}, {"minimum", minimum}, {"maximum", maximum}, {"description", description}};
}

QJsonObject labelSchema()
{
    return {{"type", "string"}, {"minLength", 1}, {"maxLength", MAX_LABEL_LENGTH}};
}

QJsonObject waypointSchema()
{
    return objectSchema(
        {{"id", labelSchema()},
         {"name", labelSchema()},
         {"latitude", numberSchema(-90.0, 90.0, "WGS84 latitude in degrees, explicitly identified by the user.")},
         {"longitude", numberSchema(-180.0, 180.0, "WGS84 longitude in degrees, explicitly identified by the user.")},
         {"altitude_m",
          numberSchema(MIN_ALTITUDE_M, MAX_ALTITUDE_M, "Metres relative to Home; otherwise use default.")}},
        {"name", "latitude", "longitude"});
}

QJsonObject missionSchema()
{
    const QJsonObject origin = objectSchema(
        {{"latitude", numberSchema(-90.0, 90.0, "WGS84 origin latitude in degrees.")},
         {"longitude", numberSchema(-180.0, 180.0, "WGS84 origin longitude in degrees.")},
         {"altitude_amsl_m", numberSchema(MIN_AMSL_M, MAX_AMSL_M, "Origin altitude above mean sea level in metres.")}},
        {"latitude", "longitude", "altitude_amsl_m"});
    return objectSchema(
        {{"coordinate_frame", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"WGS84"}}}},
         {"altitude_reference", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"relative_home"}}}},
         {"origin", QJsonObject{{"type", "string"},
                                {"enum", QJsonArray{"explicit", "vehicle_home"}},
                                {"description",
                                 "Use vehicle_home only when the user selects the connected PX4 Home; "
                                 "it is captured once. For explicit, supply origin_coordinate with AMSL."}}},
         {"origin_coordinate", origin},
         {"takeoff_altitude_m", numberSchema(MIN_ALTITUDE_M, MAX_ALTITUDE_M, "Takeoff height above Home in metres.")},
         {"default_altitude_m", numberSchema(MIN_ALTITUDE_M, MAX_ALTITUDE_M, "Waypoint height above Home in metres.")},
         {"mission_speed_m_s", numberSchema(MIN_SPEED_M_S, MAX_SPEED_M_S, "Explicit target ground speed in m/s.")},
         {"waypoints",
          QJsonObject{{"type", "array"}, {"minItems", 1}, {"maxItems", MAX_WAYPOINTS}, {"items", waypointSchema()}}},
         {"end_action", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"return_to_launch", "land"}}}},
         {"landing_altitude_m", numberSchema(-MAX_ALTITUDE_M, MAX_ALTITUDE_M,
                                             "Required only for land: ground height relative to Home in metres.")},
         {"requested_return_altitude_m", numberSchema(MIN_ALTITUDE_M, MAX_ALTITUDE_M,
                                                      "Optional RTL height requirement, recorded as NOT APPLIED. "
                                                      "Blocks applying the draft until resolved by the human.")}},
        {"coordinate_frame", "altitude_reference", "origin", "takeoff_altitude_m", "default_altitude_m",
         "mission_speed_m_s", "waypoints", "end_action"});
}

QJsonObject toolDefinition(const QString &name, const QString &description, const QJsonObject &parameters)
{
    return {{"type", "function"},
            {"function", QJsonObject{{"name", name}, {"description", description}, {"parameters", parameters}}}};
}
}  // namespace

QJsonArray MissionDraftTools::definitions()
{
    return {
        toolDefinition("get_mission_draft",
                       "Read the current LOCAL draft, its stable waypoint IDs, revision and pending requirements. "
                       "This is separate from get_mission_plan (vehicle_uploaded). No aircraft is needed.",
                       objectSchema({})),
        toolDefinition("create_mission_draft",
                       "Create an isolated local ordinary PX4 multicopter draft from explicit WGS84 coordinates, "
                       "relative-Home metre heights and m/s speed. Ask for missing or ambiguous values first; "
                       "never invent coordinates from place names or assume GCJ-02 is WGS84. "
                       "A successful call only previews a draft; it does not apply, upload, write parameters or fly. "
                       "Identical requests reuse the existing draft. Use current Home only if selected by the user.",
                       missionSchema())};
}

bool MissionDraftTools::handles(const QString &name)
{
    return name == "get_mission_draft" || name == "create_mission_draft";
}

QJsonObject MissionDraftTools::snapshot(const MissionPlanningService *service)
{
    return {{"source", "local_draft"},
            {"available", service && service->hasDraft()},
            {"draft", service ? QJsonObject::fromVariantMap(service->draft()) : QJsonObject{}},
            {"applicationRequiresHuman", true},
            {"aircraftActionsPerformed", false}};
}

QJsonObject MissionDraftTools::execute(const QString &name, const QJsonObject &arguments,
                                       MissionPlanningService *service)
{
    if (!service)
    {
        return {{"status", "unavailable"}, {"message", QObject::tr("本地航线草稿服务不可用。")}};
    }
    QJsonObject parameters;
    for (const QJsonValue &value : definitions())
    {
        const QJsonObject function = value.toObject().value("function").toObject();
        if (function.value("name").toString() == name)
        {
            parameters = function.value("parameters").toObject();
            break;
        }
    }
    if (parameters.isEmpty())
    {
        return {{"status", "rejected"}, {"message", QObject::tr("不支持此本地草稿工具。")}};
    }
    const QString error = AIToolSchema::argumentError(arguments, parameters);
    if (!error.isEmpty())
    {
        return {{"status", "invalid_arguments"}, {"message", error}, {"data", snapshot(service)}};
    }
    if (name == "get_mission_draft")
    {
        return {{"status", service->hasDraft() ? "ok" : "unavailable"},
                {"message", QObject::tr("读取本地草稿；此结果不是飞机已保存的航线。")},
                {"data", snapshot(service)}};
    }
    const QVariantMap previous = service->draft();
    const QVariantMap outcome = service->createDraft(arguments.toVariantMap());
    const bool is_ok = outcome.value("ok").toBool();
    QJsonObject data = snapshot(service);
    data.insert("ok", is_ok);
    data.insert("changed", is_ok && previous != service->draft());
    data.insert("errors", QJsonArray::fromVariantList(outcome.value("errors").toList()));
    return {{"status", is_ok ? "ok" : "invalid_arguments"},
            {"message", is_ok ? QObject::tr("本地草稿已就绪，请核对地图。应用到规划仍需人工确认。")
                              : QObject::tr("草稿校验失败，请按 errors 中的字段修正；上一份有效草稿保持不变。")},
            {"data", data}};
}
