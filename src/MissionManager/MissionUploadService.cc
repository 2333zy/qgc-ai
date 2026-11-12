/**
 * @file MissionUploadService.cc
 * @brief Keep upload ACK, downloaded route verification and human takeoff authorization separate.
 * @author Codex
 * @date 2026-11-12
 * @ingroup MissionManager
 */
#include "MissionUploadService.h"

#include <QtCore/QDateTime>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QUuid>
#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

#include "AIDiagnosticContextBuilder.h"
#include "FirmwarePlugin.h"
#include "FlightSessionService.h"
#include "MissionManager.h"
#include "MultiVehicleManager.h"
#include "PlanMasterController.h"
#include "Vehicle.h"
#include "VehicleLinkManager.h"
#include "VisualMissionItem.h"

namespace
{
// MISSION_ITEM_INT truncates global latitude/longitude to 1e-7 degrees; other fields travel as float32.
constexpr double COORDINATE_TOLERANCE_DEG = 1.1e-7;
constexpr double FLOAT_ROUNDTRIP_ULPS = 4.0;
constexpr int PARAMETER_COUNT = 7;
constexpr int YAW_INDEX = 3;
constexpr int LATITUDE_INDEX = 4;
constexpr int LONGITUDE_INDEX = 5;

QJsonObject persisted(const QJsonObject &object)
{
    // Native optional yaw is NaN; use the same explicit null representation as saved .plan/session files.
    return QJsonDocument::fromJson(QJsonDocument(object).toJson(QJsonDocument::Compact)).object();
}

QJsonObject aircraftMission(Vehicle *vehicle)
{
    if (!vehicle)
    {
        return {};
    }
    return persisted(AIDiagnosticContextBuilder::buildPreflightSnapshot(vehicle).value("mission").toObject());
}

bool matchesParameter(const QJsonValue &expected, const QJsonValue &actual, int index, int frame)
{
    if (expected.isNull() || actual.isNull())
    {
        return index == YAW_INDEX && expected.isNull() && actual.isNull();
    }
    if (!expected.isDouble() || !actual.isDouble())
    {
        return false;
    }
    const double left = expected.toDouble();
    const double right = actual.toDouble();
    if (!std::isfinite(left) || !std::isfinite(right))
    {
        return false;
    }
    const bool is_coordinate = frame != MAV_FRAME_MISSION && (index == LATITUDE_INDEX || index == LONGITUDE_INDEX);
    const double tolerance =
        is_coordinate ? COORDINATE_TOLERANCE_DEG
                      : FLOAT_ROUNDTRIP_ULPS * std::numeric_limits<float>::epsilon() * std::max(1.0, std::abs(left));
    return std::abs(left - right) <= tolerance;
}
}  // namespace

MissionUploadService::MissionUploadService(QObject *parent) : QObject(parent)
{
    watchdog_.setSingleShot(true);
    connect(&watchdog_, &QTimer::timeout, this, [this]()
            { setState("failed", tr("航线同步超时，飞机任务结果未核实。请等待原生同步结束后重新确认上传。")); });
    binding_timer_.setInterval(BINDING_POLL_MS);
    connect(&binding_timer_, &QTimer::timeout, this, &MissionUploadService::checkBinding);
}

QVariantMap MissionUploadService::state() const
{
    return state_;
}

bool MissionUploadService::busy() const
{
    const QString phase = state_.value("state").toString();
    return phase == "uploading" || phase == "awaiting_readback" || phase == "reading_back";
}

QString MissionUploadService::uploadError(PlanMasterController *target)
{
    if (!target || target->offline() || target->property("flyView").toBool())
    {
        return tr("请在规划页连接 PX4 多旋翼后再上传；离线仍可应用到本地规划。");
    }
    Vehicle *vehicle = target->managerVehicle();
    if (!vehicle || vehicle != MultiVehicleManager::instance()->activeVehicle() || !vehicle->px4Firmware() ||
        !vehicle->multiRotor())
    {
        return tr("上传仅支持当前连接的 PX4 多旋翼。请重新核对飞机。");
    }
    const auto link = vehicle->vehicleLinkManager()->primaryLink().lock();
    if (!link || !link->isConnected() || vehicle->vehicleLinkManager()->communicationLost() ||
        !vehicle->isInitialConnectComplete())
    {
        return tr("飞机连接不可用或初始同步尚未完成。");
    }
    if (vehicle->armed() || vehicle->flying())
    {
        return tr("本功能仅允许在地面、上锁状态上传航线。");
    }
    if (target->syncInProgress() || vehicle->missionManager()->inProgress())
    {
        return tr("已有任务同步正在进行，请等待完成。");
    }
    if (target->missionController()->sendToVehiclePreCheck() != MissionController::SendToVehiclePreCheckStateOk)
    {
        return tr("规划固件或机型与当前飞机不匹配，请重新核对。");
    }
    return {};
}

QJsonObject MissionUploadService::editorMission(PlanMasterController *target)
{
    if (!target || !target->managerVehicle() || !target->missionController()->visualItems())
    {
        return {};
    }
    QObject owner;
    QList<MissionItem *> items;
    MissionController::_convertToMissionItems(target->missionController()->visualItems(), items, &owner);
    QJsonArray serialized;
    const bool should_skip_home = !target->managerVehicle()->firmwarePlugin()->sendHomePositionToVehicle();
    const int offset = should_skip_home ? 1 : 0;
    for (int index = offset; index < items.size(); ++index)
    {
        const MissionItem *item = items.at(index);
        if (!item)
        {
            return {};
        }
        const double parameters[] = {item->param1(), item->param2(), item->param3(), item->param4(),
                                     item->param5(), item->param6(), item->param7()};
        for (int parameter = 0; parameter < PARAMETER_COUNT; ++parameter)
        {
            if (!std::isfinite(parameters[parameter]) && !(parameter == YAW_INDEX && std::isnan(parameters[parameter])))
            {
                qWarning("MissionUploadService: rejected non-finite mission parameter");
                return {};
            }
        }
        serialized.append(
            QJsonObject{{"sequenceNumber", item->sequenceNumber() - offset},
                        {"command", static_cast<int>(item->command())},
                        {"frame", static_cast<int>(item->frame())},
                        {"autoContinue", item->autoContinue()},
                        {"parameters", QJsonArray{item->param1(), item->param2(), item->param3(), item->param4(),
                                                  item->param5(), item->param6(), item->param7()}}});
    }
    return persisted(QJsonObject{{"items", serialized}});
}

QStringList MissionUploadService::compare(const QJsonObject &expected, const QJsonObject &actual)
{
    const QJsonArray left = expected.value("items").toArray();
    const QJsonArray right = actual.value("items").toArray();
    if (left.isEmpty() || left.size() != right.size())
    {
        return {tr("任务项数量不一致：期望 %1，实际 %2。").arg(left.size()).arg(right.size())};
    }
    for (int index = 0; index < left.size(); ++index)
    {
        const QJsonObject requested = left.at(index).toObject();
        const QJsonObject downloaded = right.at(index).toObject();
        for (const QString &key : {QStringLiteral("sequenceNumber"), QStringLiteral("command"), QStringLiteral("frame"),
                                   QStringLiteral("autoContinue")})
        {
            if (!requested.contains(key) || requested.value(key) != downloaded.value(key))
            {
                return {tr("任务项 %1 的 %2 与确认版本不一致。").arg(index).arg(key)};
            }
        }
        const QJsonArray parameters = requested.value("parameters").toArray();
        const QJsonArray received = downloaded.value("parameters").toArray();
        if (parameters.size() != PARAMETER_COUNT || received.size() != PARAMETER_COUNT)
        {
            return {tr("任务项 %1 的参数数量不完整。").arg(index)};
        }
        for (int parameter = 0; parameter < PARAMETER_COUNT; ++parameter)
        {
            if (!matchesParameter(parameters.at(parameter), received.at(parameter), parameter,
                                  requested.value("frame").toInt()))
            {
                return {tr("任务项 %1 的参数 %2 与确认版本不一致。").arg(index).arg(parameter + 1)};
            }
        }
    }
    return {};
}

void MissionUploadService::detach()
{
    for (const auto &connection : std::as_const(connections_))
    {
        disconnect(connection);
    }
    connections_.clear();
    watchdog_.stop();
    binding_timer_.stop();
}

void MissionUploadService::setState(const QString &phase, const QString &message)
{
    state_.insert("state", phase);
    state_.insert("statusText", message);
    state_.insert("verified", phase == "verified");
    if (!busy())
    {
        watchdog_.stop();
    }
    emit changed();
}

void MissionUploadService::invalidate(const QString &reason)
{
    if (state_.isEmpty() || (!busy() && !state_.value("verified").toBool()))
    {
        return;
    }
    setState("invalidated", reason);
}

QStringList MissionUploadService::bindingProblems() const
{
    if (!vehicle_ || vehicle_ != MultiVehicleManager::instance()->activeVehicle())
    {
        return {tr("飞机连接已变化，请重新确认上传。")};
    }
    if (!target_ || target_->managerVehicle() != vehicle_)
    {
        return {tr("原规划页或飞机绑定已变化，请重新确认上传。")};
    }
    if (editorMission(target_) != editor_snapshot_)
    {
        return {tr("地图航线已编辑，旧上传核实与起飞确认已失效，请重新确认上传。")};
    }
    return {};
}

void MissionUploadService::checkBinding()
{
    if (state_.isEmpty() || (!busy() && !state_.value("verified").toBool()))
    {
        binding_timer_.stop();
        return;
    }
    const QStringList problems = bindingProblems();
    if (!problems.isEmpty())
    {
        invalidate(problems.join('\n'));
    }
}

bool MissionUploadService::start(PlanMasterController *target, const QVariantMap &draft)
{
    if (!target || busy())
    {
        return false;
    }
    const QString error = uploadError(target);
    if (!error.isEmpty() || target->readyForSaveState() != VisualMissionItem::ReadyForSave)
    {
        return false;
    }
    const QJsonObject expected = editorMission(target);
    if (expected.value("items").toArray().isEmpty() || !compare(expected, expected).isEmpty())
    {
        return false;
    }
    detach();
    target_ = target;
    vehicle_ = target->managerVehicle();
    expected_ = expected;
    editor_snapshot_ = expected;
    state_ = {{"uploadId", QUuid::createUuid().toString(QUuid::WithoutBraces)},
              {"draftId", draft.value("draftId")},
              {"revision", draft.value("revision")},
              {"contentHash", draft.value("contentHash")},
              {"returnSetting", draft.value("returnSetting")},
              {"vehicleId", vehicle_->id()},
              {"vehicleUid", QString::number(vehicle_->vehicleUID())},
              {"uploadAcknowledged", false},
              {"readbackComplete", false},
              {"verified", false},
              {"createdAtUtc", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}};
    MissionManager *manager = vehicle_->missionManager();
    connections_.append(connect(manager, &MissionManager::sendComplete, this, &MissionUploadService::uploadFinished));
    connections_.append(
        connect(manager, &MissionManager::newMissionItemsAvailable, this, &MissionUploadService::readbackFinished));
    connections_.append(connect(
        manager, &MissionManager::error, this,
        [this](int, const QString &message)
        {
            if (busy())
            {
                setState("failed", tr("航线同步失败：%1。已写入的任务不会自动回滚，请重新核对上传。").arg(message));
            }
        }));
    connections_.append(connect(manager, &MissionManager::inProgressChanged, this,
                                [this](bool is_active)
                                {
                                    if (is_active && !is_own_transaction_)
                                    {
                                        invalidate(tr("发生了新的任务同步，旧版本核实与起飞确认已失效。"));
                                    }
                                }));
    auto invalidate_link = [this]() { invalidate(tr("飞机连接已变化，请重新确认上传。")); };
    connections_.append(
        connect(MultiVehicleManager::instance(), &MultiVehicleManager::activeVehicleChanged, this, invalidate_link));
    connections_.append(connect(vehicle_->vehicleLinkManager(), &VehicleLinkManager::communicationLostChanged, this,
                                [invalidate_link](bool is_lost)
                                {
                                    if (is_lost)
                                    {
                                        invalidate_link();
                                    }
                                }));
    connections_.append(
        connect(vehicle_->vehicleLinkManager(), &VehicleLinkManager::primaryLinkChanged, this, invalidate_link));
    connections_.append(
        connect(vehicle_->vehicleLinkManager(), &VehicleLinkManager::allLinksRemoved, this, invalidate_link));
    connections_.append(connect(target, &QObject::destroyed, this, invalidate_link));
    connections_.append(connect(vehicle_, &Vehicle::armedChanged, this,
                                [this](bool is_armed)
                                {
                                    if (is_armed && busy())
                                    {
                                        invalidate(
                                            tr("同步期间飞机已解锁，本次任务未核实；请落地上锁后重新确认上传。"));
                                    }
                                }));
    connections_.append(connect(vehicle_, &Vehicle::flyingChanged, this,
                                [this](bool is_flying)
                                {
                                    if (is_flying && busy())
                                    {
                                        invalidate(tr("同步期间飞机已进入飞行状态，请落地上锁后重新核对上传。"));
                                    }
                                }));
    setState("uploading", tr("航线已应用到规划，正在上传任务；尚未回读核实，也未发送起飞指令。"));
    watchdog_.start(TRANSACTION_TIMEOUT_MS);
    binding_timer_.start();
    is_own_transaction_ = true;
    target->missionController()->sendToVehicle();
    is_own_transaction_ = false;
    if (!manager->inProgress() && state_.value("state").toString() == "uploading")
    {
        setState("failed", tr("原生上传没有开始，请重新核对连接与任务。"));
    }
    return true;
}

void MissionUploadService::uploadFinished(bool has_error)
{
    if (state_.value("state").toString() != "uploading")
    {
        return;
    }
    if (has_error)
    {
        setState("failed", tr("飞控没有确认航线上传成功，请重新确认上传。"));
        return;
    }
    state_.insert("uploadAcknowledged", true);
    setState("awaiting_readback", tr("飞控已应答上传，正在准备下载核对；这不代表已经起飞。"));
    // Wait until all native sendComplete slots have returned before starting another protocol transaction.
    QMetaObject::invokeMethod(this, &MissionUploadService::readback, Qt::QueuedConnection);
}

void MissionUploadService::readback()
{
    if (state_.value("state").toString() != "awaiting_readback" || !vehicle_)
    {
        return;
    }
    checkBinding();
    if (state_.value("state").toString() != "awaiting_readback")
    {
        return;
    }
    if (vehicle_->missionManager()->inProgress())
    {
        invalidate(tr("另一项同步已开始，请重新确认上传。"));
        return;
    }
    setState("reading_back", tr("正在从飞控下载已保存任务，逐项核对指令、坐标、高度和速度。"));
    watchdog_.start(TRANSACTION_TIMEOUT_MS);
    is_own_transaction_ = true;
    // Read directly through the native manager so the editable plan is not replaced by the readback.
    vehicle_->missionManager()->loadFromVehicle();
    is_own_transaction_ = false;
}

void MissionUploadService::readbackFinished(bool is_removal)
{
    if (state_.value("state").toString() != "reading_back" || !vehicle_)
    {
        return;
    }
    checkBinding();
    if (state_.value("state").toString() != "reading_back")
    {
        return;
    }
    const QJsonObject actual = aircraftMission(vehicle_);
    const QStringList differences = compare(expected_, actual);
    state_.insert("readbackComplete", actual.value("available").toBool() && !is_removal);
    state_.insert("downloadedMission", actual.toVariantMap());
    if (is_removal || !actual.value("available").toBool() || !differences.isEmpty())
    {
        state_.insert("differences", differences);
        setState("mismatch", tr("飞控任务未通过回读核对，请重新确认上传。%1").arg(differences.join('\n')));
        return;
    }
    state_.insert("verifiedAtUtc", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    state_.insert("routeContentHash", FlightSessionService::routeContentHash(actual));
    state_.insert("mission", actual.toVariantMap());
    setState("verified", tr("上传与回读核对通过。请让 AI 说明飞机实际任务，再由你点击“起飞”。"));
    emit verified();
}

QStringList MissionUploadService::executionProblems(Vehicle *vehicle) const
{
    if (!vehicle || vehicle != vehicle_ || state_.isEmpty())
    {
        return {};
    }
    if (!state_.value("verified").toBool())
    {
        return {state_.value("statusText").toString()};
    }
    QStringList problems = bindingProblems();
    const QJsonObject actual = aircraftMission(vehicle);
    if (!actual.value("available").toBool() || !compare(expected_, actual).isEmpty())
    {
        problems.append(tr("当前飞控任务与已核实版本不一致，请重新确认上传。"));
    }
    return problems;
}

QVariantMap MissionUploadService::verifiedBinding(Vehicle *vehicle) const
{
    if (!vehicle || vehicle != vehicle_ || state_.isEmpty() || !executionProblems(vehicle).isEmpty())
    {
        return {};
    }
    return state_;
}
