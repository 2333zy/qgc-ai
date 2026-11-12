/**
 * @file MissionDraftTools.cc
 * @brief Translate model requests into validated isolated ordinary mission drafts.
 * @author Codex
 * @date 2026-11-12
 * @ingroup AnalyzeView
 */
#include "MissionDraftTools.h"

#include <QtCore/QMap>
#include <QtCore/QObject>
#include <QtCore/QSet>
#include <limits>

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
                                                      "Optional minimum return height above the destination, "
                                                      "in metres, not GPS altitude. Blocks applying until the "
                                                      "human confirms native setting and readback succeeds.")}},
        {"coordinate_frame", "altitude_reference", "origin", "takeoff_altitude_m", "default_altitude_m",
         "mission_speed_m_s", "waypoints", "end_action"});
}

QJsonObject toolDefinition(const QString &name, const QString &description, const QJsonObject &parameters)
{
    return {{"type", "function"},
            {"function", QJsonObject{{"name", name}, {"description", description}, {"parameters", parameters}}}};
}

QJsonObject arraySchema(const QJsonObject &items, int minimum = 0)
{
    return {{"type", "array"}, {"items", items}, {"minItems", minimum}, {"maxItems", MAX_WAYPOINTS}};
}

QJsonObject updateSchema()
{
    const QJsonObject properties = missionSchema().value("properties").toObject();
    QJsonObject settings;
    for (const QString &key :
         {QStringLiteral("takeoff_altitude_m"), QStringLiteral("default_altitude_m"),
          QStringLiteral("mission_speed_m_s"), QStringLiteral("end_action"), QStringLiteral("landing_altitude_m"),
          QStringLiteral("requested_return_altitude_m"), QStringLiteral("origin_coordinate")})
    {
        settings.insert(key, properties.value(key));
    }
    QJsonObject global_altitude = settings.value("default_altitude_m").toObject();
    global_altitude.insert("description",
                           "Set ALL existing waypoint heights relative to Home in metres. "
                           "waypoint_updates in this same call override individual points. "
                           "Takeoff height is independent; change takeoff_altitude_m if requested.");
    settings.insert("default_altitude_m", global_altitude);
    const QJsonObject point_properties = waypointSchema().value("properties").toObject();
    const QJsonObject changes = objectSchema(
        {{"settings", objectSchema(settings)},
         {"waypoint_updates", arraySchema(objectSchema(point_properties, {"id"}))},
         {"remove_waypoint_ids", arraySchema(labelSchema())},
         {"append_waypoints", arraySchema(objectSchema(point_properties, {"id", "name", "latitude", "longitude"}))},
         {"waypoint_order", arraySchema(labelSchema(), 1)},
         {"clear_return_altitude_requirement",
          QJsonObject{{"type", "boolean"},
                      {"description",
                       "Only true if the user explicitly drops the pending RTL-height requirement or "
                       "chooses the aircraft's current RTL settings. Does not write any parameter."}}}});
    return objectSchema(
        {{"draft_id", QJsonObject{{"type", "string"}, {"minLength", 1}}},
         {"expected_revision",
          QJsonObject{{"type", "integer"}, {"minimum", 1}, {"maximum", std::numeric_limits<int>::max() - 1}}},
         {"changes", changes}},
        {"draft_id", "expected_revision", "changes"});
}

void addEditError(QJsonArray &errors, const QString &field, const QString &message,
                  const QString &code = QStringLiteral("invalid_input"))
{
    errors.append(QJsonObject{{"field", field}, {"message", message}, {"code", code}});
}

QVariantMap failedEdit(const QJsonArray &errors)
{
    return {{"ok", false}, {"errors", errors.toVariantList()}};
}

void applySettings(QJsonObject &mission, const QJsonObject &changes)
{
    const QJsonObject settings = changes.value("settings").toObject();
    for (auto it = settings.constBegin(); it != settings.constEnd(); ++it)
    {
        mission.insert(it.key(), it.value());
    }
    if (settings.contains("default_altitude_m"))
    {
        QJsonArray points;
        for (const QJsonValue &value : mission.value("waypoints").toArray())
        {
            QJsonObject point = value.toObject();
            point.insert("altitude_m", settings.value("default_altitude_m"));
            points.append(point);
        }
        mission.insert("waypoints", points);
    }
    if (settings.value("end_action").toString() == "return_to_launch" && !settings.contains("landing_altitude_m"))
    {
        mission.remove("landing_altitude_m");
    }
    if (changes.value("clear_return_altitude_requirement").toBool())
    {
        mission.remove("requested_return_altitude_m");
    }
}

QSet<QString> removalIds(const QJsonArray &input, const QSet<QString> &existing, QJsonArray &errors)
{
    QSet<QString> removed;
    for (const QJsonValue &value : input)
    {
        const QString id = value.toString().trimmed();
        if (!existing.contains(id) || removed.contains(id))
        {
            addEditError(errors, "changes.remove_waypoint_ids",
                         QObject::tr("航点标识 %1 不存在或重复；请读取最新草稿。").arg(id));
        }
        removed.insert(id);
    }
    return removed;
}

void updatePoints(QMap<QString, QJsonObject> &points, const QSet<QString> &removed, const QJsonArray &input,
                  QJsonArray &errors)
{
    QSet<QString> updated;
    for (const QJsonValue &value : input)
    {
        const QJsonObject patch = value.toObject();
        const QString id = patch.value("id").toString().trimmed();
        if (!points.contains(id) || removed.contains(id) || updated.contains(id) || patch.size() < 2)
        {
            addEditError(errors, "changes.waypoint_updates",
                         QObject::tr("航点 %1 不存在、被重复修改、同时删除，或没有填写修改字段。").arg(id));
            continue;
        }
        updated.insert(id);
        QJsonObject point = points.value(id);
        for (auto it = patch.constBegin(); it != patch.constEnd(); ++it)
        {
            if (it.key() != "id")
            {
                point.insert(it.key(), it.value());
            }
        }
        points.insert(id, point);
    }
}

QJsonArray reorderPoints(const QJsonArray &points, const QJsonArray &order, QJsonArray &errors)
{
    QMap<QString, QJsonObject> indexed;
    for (const QJsonValue &value : points)
    {
        const QJsonObject point = value.toObject();
        indexed.insert(point.value("id").toString(), point);
    }
    QJsonArray result;
    QSet<QString> seen;
    for (const QJsonValue &value : order)
    {
        const QString id = value.toString().trimmed();
        if (!indexed.contains(id) || seen.contains(id))
        {
            addEditError(errors, "changes.waypoint_order", QObject::tr("排序含未知或重复航点：%1。").arg(id));
            continue;
        }
        seen.insert(id);
        result.append(indexed.value(id));
    }
    if (seen.size() != points.size())
    {
        addEditError(errors, "changes.waypoint_order", QObject::tr("排序必须完整列出本次修改后的所有航点标识。"));
    }
    return result;
}

QJsonArray editPoints(const QJsonArray &original, const QJsonObject &changes, QJsonArray &errors)
{
    QMap<QString, QJsonObject> indexed;
    QSet<QString> existing;
    for (const QJsonValue &value : original)
    {
        const QJsonObject point = value.toObject();
        const QString id = point.value("id").toString();
        indexed.insert(id, point);
        existing.insert(id);
    }
    const QSet<QString> removed = removalIds(changes.value("remove_waypoint_ids").toArray(), existing, errors);
    updatePoints(indexed, removed, changes.value("waypoint_updates").toArray(), errors);
    QJsonArray result;
    for (const QJsonValue &value : original)
    {
        const QString id = value.toObject().value("id").toString();
        if (!removed.contains(id))
        {
            result.append(indexed.value(id));
        }
    }
    for (const QJsonValue &value : changes.value("append_waypoints").toArray())
    {
        QJsonObject point = value.toObject();
        const QString id = point.value("id").toString().trimmed();
        if (existing.contains(id))
        {
            addEditError(errors, "changes.append_waypoints", QObject::tr("新增航点标识 %1 已被使用。").arg(id));
            continue;
        }
        point.insert("id", id);
        existing.insert(id);
        result.append(point);
    }
    return changes.contains("waypoint_order") ? reorderPoints(result, changes.value("waypoint_order").toArray(), errors)
                                              : result;
}

QVariantMap updateDraft(const QJsonObject &arguments, MissionPlanningService &service)
{
    const QVariantMap current = service.draft();
    const QString id = arguments.value("draft_id").toString();
    const int revision = arguments.value("expected_revision").toInt();
    QJsonArray errors;
    if (current.isEmpty() || current.value("draftId").toString() != id || current.value("revision").toInt() != revision)
    {
        addEditError(errors, "expected_revision", QObject::tr("草稿版本已变化，请读取当前草稿后重试。"),
                     "version_conflict");
        return failedEdit(errors);
    }
    const QJsonObject changes = arguments.value("changes").toObject();
    if (changes.value("clear_return_altitude_requirement").toBool() &&
        changes.value("settings").toObject().contains("requested_return_altitude_m"))
    {
        addEditError(errors, "changes", QObject::tr("同一次修改不能同时设置和清除返航高度要求。"));
        return failedEdit(errors);
    }
    if (changes.value("settings").toObject().isEmpty() && changes.value("waypoint_updates").toArray().isEmpty() &&
        changes.value("remove_waypoint_ids").toArray().isEmpty() &&
        changes.value("append_waypoints").toArray().isEmpty() && !changes.contains("waypoint_order") &&
        !changes.value("clear_return_altitude_requirement").toBool())
    {
        addEditError(errors, "changes", QObject::tr("请提供至少一项明确修改。"));
        return failedEdit(errors);
    }
    QJsonObject mission = QJsonObject::fromVariantMap(current.value("mission").toMap());
    applySettings(mission, changes);
    mission.insert("waypoints", editPoints(mission.value("waypoints").toArray(), changes, errors));
    if (!errors.isEmpty())
    {
        return failedEdit(errors);
    }
    // Publish exactly once, after every requested edit has been checked on a private copy.
    return service.replaceDraft(id, revision, mission.toVariantMap());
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
                       missionSchema()),
        toolDefinition(
            "update_mission_draft",
            "Atomically edit the current LOCAL draft using draft_id, expected_revision and stable waypoint IDs "
            "from the latest context or get_mission_draft. Preserve all unspecified fields. "
            "Set settings, patch individual waypoints, remove IDs, append new unique IDs, or give a complete "
            "waypoint_order after edits. default_altitude_m sets ALL existing waypoint heights; per-point "
            "patches override it. Takeoff height is separate. Unknown IDs, duplicate edits or ANY invalid "
            "field reject the WHOLE batch. Stale retries return version_conflict, never duplicate points; "
            "read again before retrying. Do not recreate the draft for an edit. "
            "No application, upload, parameter write or flight command is available.",
            updateSchema())};
}

bool MissionDraftTools::handles(const QString &name)
{
    return name == "get_mission_draft" || name == "create_mission_draft" || name == "update_mission_draft";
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
    const QVariantMap outcome = name == "update_mission_draft" ? updateDraft(arguments, *service)
                                                               : service->createDraft(arguments.toVariantMap());
    const bool is_ok = outcome.value("ok").toBool();
    const bool is_changed = is_ok && previous != service->draft();
    if (is_changed)
    {
        service->requestPreview();
    }
    QJsonObject data = snapshot(service);
    data.insert("ok", is_ok);
    data.insert("changed", is_changed);
    data.insert("errors", QJsonArray::fromVariantList(outcome.value("errors").toList()));
    const QJsonArray errors = data.value("errors").toArray();
    const bool is_conflict =
        !errors.isEmpty() && errors.first().toObject().value("code").toString() == "version_conflict";
    return {{"status", is_ok ? "ok" : (is_conflict ? "version_conflict" : "invalid_arguments")},
            {"message", is_ok ? QObject::tr("本地草稿已就绪，请核对地图。应用到规划仍需人工确认。")
                              : QObject::tr("草稿校验失败，请按 errors 中的字段修正；上一份有效草稿保持不变。")},
            {"data", data}};
}
