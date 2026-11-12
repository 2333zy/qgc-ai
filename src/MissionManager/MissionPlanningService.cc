/**
 * @file MissionPlanningService.cc
 * @brief Validate local drafts and route native human-confirmed applications and uploads.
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
#include <utility>

#include "MissionDraftBuilder.h"
#include "MissionManager.h"
#include "MissionPlanSummary.h"
#include "MultiVehicleManager.h"
#include "PlanMasterController.h"
#include "Vehicle.h"
#include "VehicleLinkManager.h"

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

MissionPlanningService::MissionPlanningService(QObject *parent) : QObject(parent), uploads_(this), return_service_(this)
{
    connect(
        &return_service_, &MissionReturnService::changed, this,
        [this]()
        {
            emit returnSettingsChanged();
            emit draftChanged();
            const QVariantMap binding = uploads_.state().value("returnSetting").toMap();
            if (!binding.isEmpty() &&
                !return_service_.bindingProblems(MultiVehicleManager::instance()->activeVehicle(), binding).isEmpty())
            {
                uploads_.invalidate(tr("本次航线关联的返航配置已变化，请重新核实并上传。"));
            }
        });
    connect(&uploads_, &MissionUploadService::changed, this, &MissionPlanningService::uploadStateChanged);
    connect(&uploads_, &MissionUploadService::verified, this,
            [this]()
            {
                const QVariantMap uploaded = uploads_.state();
                const QString id = uploaded.value("draftId").toString();
                const int revision = uploaded.value("revision").toInt();
                if (matchesVersion(id, revision))
                {
                    cancelDraft(id, revision);
                }
            });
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

QVariantMap MissionPlanningService::uploadState() const
{
    return uploads_.state();
}

MissionUploadService *MissionPlanningService::uploads()
{
    return &uploads_;
}

QVariantMap MissionPlanningService::returnSettings() const
{
    return return_service_.configuration();
}

QVariantMap MissionPlanningService::returnSettingState() const
{
    return return_service_.state();
}

MissionReturnService *MissionPlanningService::returnService()
{
    return &return_service_;
}

QVariantMap MissionPlanningService::prepareReturnSetting(const QString &draftId, int expectedRevision)
{
    if (!matchesVersion(draftId, expectedRevision))
    {
        return {{"ok", false}, {"statusText", tr("草稿版本已变化，请重新核对返航要求。")}};
    }
    if (uploads_.busy())
    {
        return {{"ok", false}, {"statusText", tr("航线正在同步，请等待完成后再操作返航设置。")}};
    }
    return return_service_.prepare(draft_);
}

QVariantMap MissionPlanningService::confirmReturnSetting(const QString &confirmationId)
{
    return return_service_.confirm(confirmationId, draft_);
}

void MissionPlanningService::dismissReturnSetting(const QString &confirmationId)
{
    return_service_.dismiss(confirmationId);
}

QVariantMap MissionPlanningService::draft() const
{
    QVariantMap result = draft_;
    if (result.isEmpty())
    {
        return result;
    }
    const QVariantMap binding = return_service_.verifiedBinding(draft_);
    QVariantList pending;
    const QVariantMap mission = draft_.value("mission").toMap();
    if (mission.contains("requested_return_altitude_m") && binding.isEmpty())
    {
        pending.append(QVariantMap{{"field", "requested_return_altitude_m"},
                                   {"value", mission.value("requested_return_altitude_m")},
                                   {"unit", "m"},
                                   {"status", "not_verified"},
                                   {"message", tr("返航高度要求待核实，请人工确认设置并等待回读通过。")}});
    }
    result.insert("returnSetting", binding);
    result.insert("pendingRequirements", pending);
    result.insert("hasUnappliedRequirements", !pending.isEmpty());
    return result;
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
    result.insert("draft", draft());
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
        result.insert("draft", draft());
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
                                       {"message", tr("返航高度要求待人工确认设置和回读核实。")}});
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
        uploads_.invalidate(tr("草稿版本已更新，请重新核对并确认上传。"));
        return_service_.invalidate(tr("草稿版本已更新，返航高度要求需要重新核实。"));
        // Retain the old QObject tree until QML has switched its bindings to the new preview.
        auto previous = std::move(preview_);
        preview_ = std::move(candidate);
        mission_document_ = persisted.object();
        emit draftChanged();
    }
    emit validationChanged();
    QVariantMap result = validation_;
    result.insert("draft", draft());
    return result;
}

QVariantMap MissionPlanningService::cancelDraft(const QString &draftId, int expectedRevision)
{
    if (!matchesVersion(draftId, expectedRevision))
    {
        return failure("revision", tr("草稿版本已变化，请读取当前草稿后重试。"), "version_conflict");
    }
    draft_.clear();
    if (return_service_.busy() || return_service_.state().value("state").toString() == "prepared")
    {
        return_service_.invalidate(tr("草稿已取消，返航要求不再绑定此草稿；已发送写入不会自动回滚。"));
    }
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
    if (uploads_.busy())
    {
        return tr("草稿任务正在上传或回读，请等待完成后再操作。");
    }
    Vehicle *vehicle = target->managerVehicle();
    if (!vehicle || (!target->offline() && (!vehicle->px4Firmware() || !vehicle->multiRotor())))
    {
        return tr("本阶段只支持 PX4 多旋翼普通航线。");
    }
    if (return_service_.busy())
    {
        return tr("返航设置正在同步，请等待完成。");
    }
    if (draft().value("hasUnappliedRequirements").toBool())
    {
        return tr("返航高度要求尚未核实。请先人工确认返航设置并等待回读通过。");
    }
    return {};
}

void MissionPlanningService::clearApplication()
{
    for (const auto &connection : std::as_const(application_connections_))
    {
        disconnect(connection);
    }
    application_connections_.clear();
    application_target_.clear();
    application_vehicle_.clear();
    application_plan_signature_.clear();
    application_id_.clear();
    application_draft_id_.clear();
    application_revision_ = 0;
    should_upload_ = false;
    application_age_.invalidate();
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
    clearApplication();
    application_target_ = target;
    application_vehicle_ = target->managerVehicle();
    application_plan_signature_ = planSignature(*target);
    application_id_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
    application_draft_id_ = draftId;
    application_revision_ = expectedRevision;
    application_age_.start();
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
    return consumeApplication(applicationId, false);
}

QVariantMap MissionPlanningService::prepareUpload(PlanMasterController *target, const QString &draftId,
                                                  int expectedRevision)
{
    if (!target)
    {
        return failure("plan", tr("规划页不可用。"), "plan_unavailable");
    }
    const QString error = MissionUploadService::uploadError(target);
    if (!error.isEmpty())
    {
        return failure("upload", error, "upload_blocked");
    }
    QVariantMap proposal = prepareApplication(target, draftId, expectedRevision);
    if (!proposal.value("ok").toBool())
    {
        return proposal;
    }
    should_upload_ = true;
    Vehicle *vehicle = target->managerVehicle();
    auto expire = [this]() { clearApplication(); };
    application_connections_.append(
        connect(MultiVehicleManager::instance(), &MultiVehicleManager::activeVehicleChanged, this, expire));
    application_connections_.append(
        connect(vehicle->vehicleLinkManager(), &VehicleLinkManager::primaryLinkChanged, this, expire));
    application_connections_.append(
        connect(vehicle->vehicleLinkManager(), &VehicleLinkManager::allLinksRemoved, this, expire));
    application_connections_.append(connect(vehicle->missionManager(), &MissionManager::inProgressChanged, this,
                                            [expire](bool is_active)
                                            {
                                                if (is_active)
                                                {
                                                    expire();
                                                }
                                            }));
    application_connections_.append(connect(vehicle->vehicleLinkManager(),
                                            &VehicleLinkManager::communicationLostChanged, this,
                                            [expire](bool is_lost)
                                            {
                                                if (is_lost)
                                                {
                                                    expire();
                                                }
                                            }));
    const QJsonObject current = MissionUploadService::editorMission(target);
    proposal.insert("shouldUpload", true);
    proposal.insert("vehicleId", vehicle->id());
    QJsonObject current_facts = current;
    current_facts.insert("available", true);
    QStringList current_lines{tr("当前本地规划含 %1 条任务指令。").arg(current.value("items").toArray().size())};
    for (const QJsonValue &value : MissionPlanSummary::build(current_facts).value("steps").toArray())
    {
        const QJsonObject step = value.toObject();
        current_lines.append(
            tr("指令 %1：%2").arg(step.value("sequenceNumber").toInt()).arg(step.value("description").toString()));
    }
    proposal.insert("currentSummary", current_lines.join('\n'));
    proposal.insert("description", tr("将替换当前规划航线，并上传到飞机 %1；原有飞机任务将被替换。"
                                      "仅上传航线，围栏和集结点不会上传或删除。上传后自动下载逐项核对。"
                                      "这不会解锁或起飞；参数修改也不包含在此授权中。")
                                       .arg(vehicle->id()));
    return proposal;
}

QVariantMap MissionPlanningService::applyAndUpload(const QString &applicationId)
{
    return consumeApplication(applicationId, true);
}

QVariantMap MissionPlanningService::consumeApplication(const QString &applicationId, bool should_upload)
{
    if (application_id_.isEmpty() || applicationId != application_id_ || !application_target_)
    {
        return failure("applicationId", tr("应用确认已失效，请重新核对草稿。"), "application_expired");
    }
    if (should_upload_ != should_upload || !application_age_.isValid() ||
        application_age_.elapsed() >= APPLICATION_TIMEOUT_MS)
    {
        clearApplication();
        return failure("applicationId", tr("确认类型不符或已超时，请重新核对。"), "application_expired");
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
    QString error = applicationError(target);
    if (error.isEmpty() && should_upload)
    {
        error = MissionUploadService::uploadError(target);
    }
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
    if (should_upload && !uploads_.start(target, draft()))
    {
        return failure("upload", tr("草稿已应用到本地规划，但上传未开始。请重新核对连接并确认上传。"),
                       "upload_not_started");
    }
    QVariantMap result{{"ok", true},
                       {"draftId", draft_id},
                       {"revision", revision},
                       {"contentHash", draft_.value("contentHash")},
                       {"state", should_upload ? "uploading" : "applied_to_plan"}};
    // Keep a retryable draft until readback succeeds. Local-only application keeps M2's consume behavior.
    result.insert("draftCleared", !should_upload && cancelDraft(draft_id, revision).value("ok").toBool());
    return result;
}

void MissionPlanningService::dismissApplication(const QString &applicationId)
{
    if (application_id_ == applicationId)
    {
        clearApplication();
    }
}
