/**
 * @file MissionPlanningService.cc
 * @brief Validate and atomically publish local mission requests without aircraft commands.
 * @author Codex
 * @date 2026-11-12
 * @ingroup MissionManager
 */
#include "MissionPlanningService.h"

#include <QtCore/QCryptographicHash>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QSet>
#include <QtCore/QUuid>
#include <cmath>
#include <limits>

#include "MissionDraftBuilder.h"
#include "MultiVehicleManager.h"
#include "PlanMasterController.h"
#include "Vehicle.h"

namespace
{
// These are this draft feature's input bounds, not a certification of route safety.
constexpr int MAX_WAYPOINTS = 50;
constexpr int MAX_LABEL_LENGTH = 32;
constexpr double MIN_FLIGHT_ALTITUDE_M = 1.0;
constexpr double MAX_FLIGHT_ALTITUDE_M = 500.0;
constexpr double MAX_LANDING_ALTITUDE_M = 500.0;
constexpr double MIN_SPEED_M_S = 0.5;
constexpr double MAX_SPEED_M_S = 20.0;
constexpr double MIN_AMSL_ALTITUDE_M = -1000.0;
constexpr double MAX_AMSL_ALTITUDE_M = 10000.0;

void addError(QJsonArray &errors, const QString &field, const QString &message,
              const QString &code = QStringLiteral("invalid_input"))
{
    errors.append(QJsonObject{{"field", field}, {"message", message}, {"code", code}});
}

void checkKeys(const QJsonObject &object, const QSet<QString> &allowed, const QString &path, QJsonArray &errors)
{
    for (auto it = object.constBegin(); it != object.constEnd(); ++it)
    {
        if (!allowed.contains(it.key()))
        {
            addError(errors, path + it.key(), QObject::tr("不支持此字段，请移除或使用本阶段支持的普通航线字段。"));
        }
    }
}

double readNumber(const QJsonObject &object, const QString &key, double minimum, double maximum, const QString &path,
                  QJsonArray &errors)
{
    const QJsonValue value = object.value(key);
    const double number = value.toDouble(std::numeric_limits<double>::quiet_NaN());
    if (!value.isDouble() || !std::isfinite(number) || number < minimum || number > maximum)
    {
        addError(errors, path + key, QObject::tr("必须填写 %1 至 %2 之间的有限数值。").arg(minimum).arg(maximum));
    }
    return number;
}

QJsonObject readOrigin(const QJsonObject &request, QJsonArray &errors)
{
    const QString source = request.value("origin").toString();
    QJsonObject origin;
    if (source == QStringLiteral("vehicle_home"))
    {
        if (request.contains("origin_coordinate"))
        {
            addError(errors, "origin_coordinate", QObject::tr("使用飞机 Home 时不能同时指定另一组起点。"));
        }
        Vehicle *vehicle = MultiVehicleManager::instance()->activeVehicle();
        if (!vehicle || !vehicle->px4Firmware() || !vehicle->multiRotor())
        {
            addError(errors, "origin", QObject::tr("请连接 PX4 多旋翼，或明确填写规划起点。"));
            return {};
        }
        const QGeoCoordinate home = vehicle->homePosition();
        origin = {{"latitude", home.latitude()}, {"longitude", home.longitude()}, {"altitude_amsl_m", home.altitude()}};
    }
    else if (source == QStringLiteral("explicit") && request.value("origin_coordinate").isObject())
    {
        origin = request.value("origin_coordinate").toObject();
    }
    else
    {
        addError(errors, "origin", QObject::tr("起点须为 vehicle_home 或 explicit；后者必须提供起点坐标及海拔。"));
        return {};
    }
    checkKeys(origin, {"latitude", "longitude", "altitude_amsl_m"}, "origin_coordinate.", errors);
    readNumber(origin, "latitude", -90.0, 90.0, "origin_coordinate.", errors);
    readNumber(origin, "longitude", -180.0, 180.0, "origin_coordinate.", errors);
    readNumber(origin, "altitude_amsl_m", MIN_AMSL_ALTITUDE_M, MAX_AMSL_ALTITUDE_M, "origin_coordinate.", errors);
    return origin;
}

QJsonArray readWaypoints(const QJsonObject &request, double default_altitude, QJsonArray &errors)
{
    const QJsonArray input = request.value("waypoints").toArray();
    if (!request.value("waypoints").isArray() || input.isEmpty() || input.size() > MAX_WAYPOINTS)
    {
        addError(errors, "waypoints",
                 QObject::tr("航点数量必须为 1 至 %1。适用范围为普通 PX4 多旋翼任务。").arg(MAX_WAYPOINTS));
        return {};
    }
    QJsonArray waypoints;
    QSet<QString> ids;
    QSet<QString> names;
    for (const QJsonValue &value : input)
    {
        const int number = waypoints.size() + 1;
        const QString path = QStringLiteral("waypoints[%1].").arg(number - 1);
        if (!value.isObject())
        {
            addError(errors, path, QObject::tr("航点必须为包含经纬度的对象。"));
            // Keep field indices aligned with the original request, even after a rejected item.
            waypoints.append(QJsonObject{});
            continue;
        }
        QJsonObject point = value.toObject();
        checkKeys(point, {"id", "name", "latitude", "longitude", "altitude_m"}, path, errors);
        readNumber(point, "latitude", -90.0, 90.0, path, errors);
        readNumber(point, "longitude", -180.0, 180.0, path, errors);
        if (!point.contains("altitude_m"))
        {
            point.insert("altitude_m", default_altitude);
        }
        readNumber(point, "altitude_m", MIN_FLIGHT_ALTITUDE_M, MAX_FLIGHT_ALTITUDE_M, path, errors);
        const QString id =
            point.contains("id") ? point.value("id").toString().trimmed() : QStringLiteral("wp-%1").arg(number);
        const QString name =
            point.contains("name") ? point.value("name").toString().trimmed() : QStringLiteral("%1").arg(number);
        if (id.isEmpty() || id.size() > MAX_LABEL_LENGTH || ids.contains(id))
        {
            addError(errors, path + "id", QObject::tr("航点标识须为不重复的 1 至 32 字符文本。"));
        }
        if (name.isEmpty() || name.size() > MAX_LABEL_LENGTH || names.contains(name))
        {
            addError(errors, path + "name", QObject::tr("航点名称须为不重复的 1 至 32 字符文本。"));
        }
        ids.insert(id);
        names.insert(name);
        point.insert("id", id);
        point.insert("name", name);
        waypoints.append(point);
    }
    return waypoints;
}

QJsonObject normalizeRequest(const QVariantMap &input, QJsonArray &errors)
{
    QJsonObject request = QJsonObject::fromVariantMap(input);
    checkKeys(request,
              {"coordinate_frame", "altitude_reference", "origin", "origin_coordinate", "takeoff_altitude_m",
               "default_altitude_m", "mission_speed_m_s", "waypoints", "end_action", "landing_altitude_m",
               "requested_return_altitude_m"},
              {}, errors);
    if (request.value("coordinate_frame").toString() != QStringLiteral("WGS84"))
    {
        addError(errors, "coordinate_frame", QObject::tr("当前只支持明确指定的 WGS84 经纬度。"));
    }
    if (request.value("altitude_reference").toString() != QStringLiteral("relative_home"))
    {
        addError(errors, "altitude_reference", QObject::tr("当前只支持相对 Home 的高度，单位为米。"));
    }
    const QJsonObject origin = readOrigin(request, errors);
    readNumber(request, "takeoff_altitude_m", MIN_FLIGHT_ALTITUDE_M, MAX_FLIGHT_ALTITUDE_M, {}, errors);
    const double altitude =
        readNumber(request, "default_altitude_m", MIN_FLIGHT_ALTITUDE_M, MAX_FLIGHT_ALTITUDE_M, {}, errors);
    readNumber(request, "mission_speed_m_s", MIN_SPEED_M_S, MAX_SPEED_M_S, {}, errors);
    request.insert("waypoints", readWaypoints(request, altitude, errors));
    const QString end_action = request.value("end_action").toString();
    if (end_action != QStringLiteral("return_to_launch") && end_action != QStringLiteral("land"))
    {
        addError(errors, "end_action", QObject::tr("结束动作只支持 return_to_launch 或 land。"));
    }
    if (end_action == QStringLiteral("land"))
    {
        readNumber(request, "landing_altitude_m", -MAX_LANDING_ALTITUDE_M, MAX_LANDING_ALTITUDE_M, {}, errors);
        if (request.contains("requested_return_altitude_m"))
        {
            addError(errors, "requested_return_altitude_m", QObject::tr("降落任务不能同时要求返航高度。"));
        }
    }
    else if (request.contains("landing_altitude_m"))
    {
        addError(errors, "landing_altitude_m", QObject::tr("返航任务不能同时指定末点降落高度。"));
    }
    if (request.contains("requested_return_altitude_m"))
    {
        readNumber(request, "requested_return_altitude_m", MIN_FLIGHT_ALTITUDE_M, MAX_FLIGHT_ALTITUDE_M, {}, errors);
    }
    // Resolve Home once for reproducible geometry; subsequent telemetry drift does not mutate a draft.
    request.insert("origin", "explicit");
    request.insert("origin_coordinate", origin);
    return request;
}

QString describeDraft(const QJsonObject &mission)
{
    QStringList lines{QObject::tr("本地草稿 · 尚未应用 / 尚未上传"),
                      QObject::tr("设置任务地速 %1 米/秒，从规划起点起飞至相对 Home 高度 %2 米。")
                          .arg(mission.value("mission_speed_m_s").toDouble())
                          .arg(mission.value("takeoff_altitude_m").toDouble())};
    for (const QJsonValue &value : mission.value("waypoints").toArray())
    {
        const QJsonObject point = value.toObject();
        lines.append(QObject::tr("经过 %1：纬度 %2，经度 %3，相对 Home 高度 %4 米。")
                         .arg(point.value("name").toString())
                         .arg(point.value("latitude").toDouble(), 0, 'f', 8)
                         .arg(point.value("longitude").toDouble(), 0, 'f', 8)
                         .arg(point.value("altitude_m").toDouble()));
    }
    if (mission.value("end_action").toString() == QStringLiteral("land"))
    {
        lines.append(QObject::tr("最后在末航点位置降落，目标高度相对 Home 为 %1 米。")
                         .arg(mission.value("landing_altitude_m").toDouble()));
    }
    else
    {
        lines.append(QObject::tr("最后执行返航；实际返航高度、路线及落地行为由飞控返航设置决定。"));
    }
    return lines.join('\n');
}

QByteArray planSignature(PlanMasterController &target)
{
    QJsonObject plan = target.saveToJson().object();
    QJsonObject mission = plan.value("mission").toObject();
    QJsonArray items;
    for (const QJsonValue &value : mission.value("items").toArray())
    {
        QJsonObject item = value.toObject();
        item.remove("AMSLAltAboveTerrain");
        items.append(item);
    }
    mission.insert("items", items);
    plan.insert("mission", mission);
    plan.insert("isDirty", target.dirty());
    plan.insert("currentPlanFile", target.currentPlanFile());
    return QCryptographicHash::hash(QJsonDocument(plan).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256);
}
}  // namespace

MissionPlanningService::MissionPlanningService(QObject *parent) : QObject(parent)
{
}

MissionPlanningService::~MissionPlanningService() = default;

MissionController *MissionPlanningService::previewController() const
{
    return preview_ ? preview_->missionController() : nullptr;
}

QJsonObject MissionPlanningService::missionDocument() const
{
    return mission_document_;
}

QVariantMap MissionPlanningService::draft() const
{
    return draft_;
}

QVariantMap MissionPlanningService::validation() const
{
    return validation_;
}

bool MissionPlanningService::hasDraft() const
{
    return !draft_.isEmpty();
}

void MissionPlanningService::requestPreview()
{
    if (hasDraft())
    {
        emit previewRequested();
    }
}

bool MissionPlanningService::matchesVersion(const QString &draftId, int expectedRevision) const
{
    return hasDraft() && draft_.value("draftId").toString() == draftId &&
           draft_.value("revision").toInt() == expectedRevision;
}

QVariantMap MissionPlanningService::failure(const QString &field, const QString &message, const QString &code)
{
    QJsonArray errors;
    addError(errors, field, message, code);
    validation_ = {{"ok", false}, {"errors", errors.toVariantList()}};
    emit validationChanged();
    QVariantMap result = validation_;
    result.insert("draft", draft_);
    return result;
}

QVariantMap MissionPlanningService::createDraft(const QVariantMap &request)
{
    return storeDraft(request, false);
}

QVariantMap MissionPlanningService::replaceDraft(const QString &draftId, int expectedRevision,
                                                 const QVariantMap &request)
{
    if (!matchesVersion(draftId, expectedRevision) || expectedRevision == std::numeric_limits<int>::max())
    {
        return failure("revision", tr("草稿版本已变化，请读取当前草稿后重试。"), "version_conflict");
    }
    return storeDraft(request, true);
}

QVariantMap MissionPlanningService::storeDraft(const QVariantMap &request, bool is_replacement)
{
    QJsonArray errors;
    const QJsonObject normalized = normalizeRequest(request, errors);
    validation_ = {{"ok", errors.isEmpty()}, {"errors", errors.toVariantList()}};
    if (!errors.isEmpty())
    {
        emit validationChanged();
        QVariantMap result = validation_;
        result.insert("draft", draft_);
        return result;
    }
    const QByteArray content = QJsonDocument(normalized).toJson(QJsonDocument::Compact);
    const QString hash = QString::fromLatin1(QCryptographicHash::hash(content, QCryptographicHash::Sha256).toHex());
    if (draft_.value("contentHash").toString() != hash)
    {
        QString error;
        auto candidate = MissionDraftBuilder::build(normalized, error);
        if (!candidate)
        {
            return failure("mission", error, "generation_failed");
        }
        QJsonObject document;
        candidate->missionController()->save(document);
        if (document.value("items").toArray().isEmpty())
        {
            return failure("mission", tr("生成的任务没有可保存的指令。"), "generation_failed");
        }
        // Native items use NaN for an unspecified yaw. Store its actual .plan JSON representation (null).
        const QJsonDocument persisted = QJsonDocument::fromJson(QJsonDocument(document).toJson());
        if (!persisted.isObject())
        {
            return failure("mission", tr("无法序列化生成的任务。"), "generation_failed");
        }
        const QString id =
            is_replacement ? draft_.value("draftId").toString() : QUuid::createUuid().toString(QUuid::WithoutBraces);
        const int revision = is_replacement ? draft_.value("revision").toInt() + 1 : 1;
        QVariantList pending;
        if (normalized.contains("requested_return_altitude_m"))
        {
            pending.append(QVariantMap{{"field", "requested_return_altitude_m"},
                                       {"value", normalized.value("requested_return_altitude_m").toDouble()},
                                       {"unit", "m"},
                                       {"status", "not_applied"},
                                       {"message", tr("指定返航高度尚未写入飞控；本阶段只能预览此要求。")}});
        }
        draft_ = {{"draftId", id},
                  {"revision", revision},
                  {"contentHash", hash},
                  {"source", "local_draft"},
                  {"originSource", request.value("origin")},
                  {"summaryText", describeDraft(normalized)},
                  {"mission", normalized.toVariantMap()},
                  {"pendingRequirements", pending},
                  {"hasUnappliedRequirements", !pending.isEmpty()}};
        clearApplication();
        // Retain the old QObject tree until QML has switched its bindings to the new preview.
        auto previous = std::move(preview_);
        preview_ = std::move(candidate);
        mission_document_ = persisted.object();
        emit draftChanged();
    }
    emit validationChanged();
    QVariantMap result = validation_;
    result.insert("draft", draft_);
    return result;
}

QVariantMap MissionPlanningService::cancelDraft(const QString &draftId, int expectedRevision)
{
    if (!matchesVersion(draftId, expectedRevision))
    {
        return failure("revision", tr("草稿版本已变化，请读取当前草稿后重试。"), "version_conflict");
    }
    draft_.clear();
    clearApplication();
    auto previous = std::move(preview_);
    mission_document_ = {};
    validation_ = {{"ok", true}, {"errors", QVariantList{}}};
    emit draftChanged();
    emit validationChanged();
    return validation_;
}

QString MissionPlanningService::applicationError(PlanMasterController *target) const
{
    if (!target)
    {
        return tr("规划页已关闭，请重新打开规划页。");
    }
    if (target->property("flyView").toBool() || !target->missionController()->visualItems() ||
        target->missionController()->visualItems()->count() < 1)
    {
        return tr("只能应用到已初始化的规划页。");
    }
    if (target->syncInProgress())
    {
        return tr("正在同步任务，请等待完成后再应用。");
    }
    Vehicle *vehicle = target->managerVehicle();
    if (!vehicle || (!target->offline() && (!vehicle->px4Firmware() || !vehicle->multiRotor())))
    {
        return tr("本阶段只支持 PX4 多旋翼普通航线。");
    }
    if (draft_.value("hasUnappliedRequirements").toBool())
    {
        return tr("指定返航高度尚未应用。若决定使用当前飞控设置，请移除高度要求后重新生成草稿。");
    }
    return {};
}

void MissionPlanningService::clearApplication()
{
    application_target_.clear();
    application_vehicle_.clear();
    application_plan_signature_.clear();
    application_id_.clear();
    application_draft_id_.clear();
    application_revision_ = 0;
}

QVariantMap MissionPlanningService::prepareApplication(PlanMasterController *target, const QString &draftId,
                                                       int expectedRevision)
{
    if (!target)
    {
        return failure("plan", tr("规划页不可用。"), "plan_unavailable");
    }
    if (!matchesVersion(draftId, expectedRevision))
    {
        return failure("revision", tr("草稿版本已变化，请读取当前草稿后重试。"), "version_conflict");
    }
    const QString error = applicationError(target);
    if (!error.isEmpty())
    {
        return failure("plan", error, "application_blocked");
    }
    application_target_ = target;
    application_vehicle_ = target->managerVehicle();
    application_plan_signature_ = planSignature(*target);
    application_id_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
    application_draft_id_ = draftId;
    application_revision_ = expectedRevision;
    const bool has_existing_mission = target->missionController()->containsItems();
    const QString description =
        has_existing_mission ? tr("将用此草稿替换当前规划航线。当前未保存的航线编辑将被替换，请先保存需要保留的内容。")
                             : tr("将把此草稿应用到当前规划页。");
    return {{"ok", true},
            {"applicationId", application_id_},
            {"draftId", draftId},
            {"revision", expectedRevision},
            {"replacesMission", has_existing_mission},
            {"hasUnsavedChanges", target->dirty()},
            {"description", description + tr("围栏和集结点会保留；应用后请另存文件。")},
            {"summaryText", draft_.value("summaryText")}};
}

QVariantMap MissionPlanningService::applyToPlan(const QString &applicationId)
{
    if (application_id_.isEmpty() || applicationId != application_id_ || !application_target_)
    {
        return failure("applicationId", tr("应用确认已失效，请重新核对草稿。"), "application_expired");
    }
    PlanMasterController *target = application_target_.data();
    const QString draft_id = application_draft_id_;
    const int revision = application_revision_;
    if (!matchesVersion(draft_id, revision) || target->managerVehicle() != application_vehicle_ ||
        planSignature(*target) != application_plan_signature_)
    {
        clearApplication();
        return failure("plan", tr("草稿、连接或当前计划已变化，请重新核对后应用。"), "plan_conflict");
    }
    const QString error = applicationError(target);
    clearApplication();
    if (!error.isEmpty())
    {
        return failure("plan", error, "application_blocked");
    }
    QString load_error;
    if (!target->applyMissionDraft(mission_document_, load_error))
    {
        return failure("plan", load_error, "application_failed");
    }
    QVariantMap result{{"ok", true},
                       {"draftId", draft_id},
                       {"revision", revision},
                       {"contentHash", draft_.value("contentHash")},
                       {"state", "applied_to_plan"}};
    result.insert("draftCleared", cancelDraft(draft_id, revision).value("ok").toBool());
    return result;
}

void MissionPlanningService::dismissApplication(const QString &applicationId)
{
    if (application_id_ == applicationId)
    {
        clearApplication();
    }
}
