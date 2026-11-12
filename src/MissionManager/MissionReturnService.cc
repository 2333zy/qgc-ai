/**
 * @file MissionReturnService.cc
 * @brief Write only RTL_RETURN_ALT after native human approval; separate cached edits, ACK and readback.
 * @author Codex
 * @date 2026-11-12
 * @ingroup MissionManager
 */
#include "MissionReturnService.h"

#include <QtCore/QDateTime>
#include <QtCore/QUuid>
#include <cmath>
#include <utility>

#include "Fact.h"
#include "MissionManager.h"
#include "MissionReturnSettings.h"
#include "MultiVehicleManager.h"
#include "ParameterManager.h"
#include "Vehicle.h"
#include "VehicleLinkManager.h"

namespace
{
QString utcNow()
{
    return QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
}

bool matchesDraft(const QVariantMap &record, const QVariantMap &draft)
{
    return !record.isEmpty() && !draft.isEmpty() && record.value("draftId") == draft.value("draftId") &&
           record.value("revision") == draft.value("revision") &&
           record.value("contentHash") == draft.value("contentHash");
}
}  // namespace

MissionReturnService::MissionReturnService(QObject *parent) : QObject(parent)
{
    watchdog_.setSingleShot(true);
    connect(&watchdog_, &QTimer::timeout, this,
            [this]()
            {
                setState("failed", tr("返航参数同步超时，要求尚未核实。已发送的写入可能仍在原生重试，"
                                      "不会自动回滚；请等待参数同步结束后重新核对。"));
            });
    guard_timer_.setInterval(GUARD_INTERVAL_MS);
    connect(&guard_timer_, &QTimer::timeout, this, &MissionReturnService::guard);
    connect(MultiVehicleManager::instance(), &MultiVehicleManager::activeVehicleChanged, this,
            &MissionReturnService::bindVehicle);
    bindVehicle(MultiVehicleManager::instance()->activeVehicle());
}

QVariantMap MissionReturnService::configuration() const
{
    return MissionReturnSettings::snapshot(vehicle_);
}

QVariantMap MissionReturnService::state() const
{
    return state_;
}

bool MissionReturnService::busy() const
{
    const QString phase = state_.value("state").toString();
    return phase == "checking" || phase == "writing" || phase == "awaiting_readback" || phase == "reading_back";
}

QVariantMap MissionReturnService::failure(const QString &message)
{
    return {{"ok", false}, {"statusText", message}};
}

void MissionReturnService::setState(const QString &phase, const QString &message)
{
    state_.insert("state", phase);
    state_.insert("statusText", message);
    state_.insert("verified", phase == "verified");
    if (!busy())
    {
        watchdog_.stop();
    }
    if (phase != "prepared")
    {
        confirmation_id_.clear();
        confirmation_age_.invalidate();
    }
    emit changed();
}

void MissionReturnService::invalidate(const QString &reason)
{
    if (busy() || state_.value("verified").toBool() || state_.value("state").toString() == "prepared")
    {
        setState("invalidated", reason);
    }
}

void MissionReturnService::bindVehicle(Vehicle *vehicle)
{
    invalidate(tr("飞机或连接已变化，返航设置需要重新核实；已发送的写入不会自动回滚。"));
    for (const auto &connection : std::as_const(vehicle_connections_))
    {
        disconnect(connection);
    }
    vehicle_connections_.clear();
    for (const auto &connection : std::as_const(parameter_connections_))
    {
        disconnect(connection);
    }
    parameter_connections_.clear();
    vehicle_ = vehicle;
    session_id_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
    if (vehicle)
    {
        auto invalidate_connection = [this]()
        {
            session_id_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
            invalidate(tr("飞机链路已变化，返航设置需要重新核实。"));
            emit changed();
        };
        vehicle_connections_.append(connect(vehicle->vehicleLinkManager(), &VehicleLinkManager::primaryLinkChanged,
                                            this, invalidate_connection));
        vehicle_connections_.append(
            connect(vehicle->vehicleLinkManager(), &VehicleLinkManager::allLinksRemoved, this, invalidate_connection));
        vehicle_connections_.append(connect(vehicle->vehicleLinkManager(),
                                            &VehicleLinkManager::communicationLostChanged, this,
                                            [invalidate_connection](bool is_lost)
                                            {
                                                if (is_lost)
                                                {
                                                    invalidate_connection();
                                                }
                                            }));
        vehicle_connections_.append(connect(vehicle, &Vehicle::armedChanged, this, &MissionReturnService::guard));
        vehicle_connections_.append(connect(vehicle, &Vehicle::flyingChanged, this, &MissionReturnService::guard));
        vehicle_connections_.append(connect(vehicle->parameterManager(), &ParameterManager::parametersReadyChanged,
                                            this,
                                            [this]()
                                            {
                                                observeParameters();
                                                guard();
                                                emit changed();
                                            }));
        vehicle_connections_.append(connect(vehicle->parameterManager(), &ParameterManager::factAdded, this,
                                            [this](int, Fact *fact)
                                            {
                                                if (fact &&
                                                    MissionReturnSettings::parameterNames().contains(fact->name()))
                                                {
                                                    observeParameters();
                                                    guard();
                                                    emit changed();
                                                }
                                            }));
    }
    observeParameters();
    emit changed();
}

void MissionReturnService::observeParameters()
{
    for (const auto &connection : std::as_const(parameter_connections_))
    {
        disconnect(connection);
    }
    parameter_connections_.clear();
    if (!vehicle_)
    {
        return;
    }
    ParameterManager *manager = vehicle_->parameterManager();
    for (const QString &name : MissionReturnSettings::parameterNames())
    {
        if (!manager->parameterExists(ParameterManager::defaultComponentId, name))
        {
            continue;
        }
        Fact *fact = manager->getParameter(ParameterManager::defaultComponentId, name);
        parameter_connections_.append(
            connect(fact, &Fact::vehicleUpdated, this, [this, name](const QVariant &value) { received(name, value); }));
        parameter_connections_.append(connect(fact, &Fact::rawValueChanged, this,
                                              [this]()
                                              {
                                                  guard();
                                                  emit changed();
                                              }));
    }
}

QString MissionReturnService::operationError() const
{
    if (!vehicle_ || vehicle_ != MultiVehicleManager::instance()->activeVehicle() || !vehicle_->px4Firmware() ||
        !vehicle_->multiRotor())
    {
        return tr("请连接当前 PX4 多旋翼后再核实返航设置。");
    }
    const auto link = vehicle_->vehicleLinkManager()->primaryLink().lock();
    if (!link || !link->isConnected() || vehicle_->vehicleLinkManager()->communicationLost() ||
        !vehicle_->isInitialConnectComplete() || !vehicle_->parameterManager()->parametersReady())
    {
        return tr("飞机连接不可用或参数初始同步未完成。");
    }
    if (vehicle_->armed() || vehicle_->flying())
    {
        return tr("返航参数核实和写入仅允许在地面、上锁状态进行。");
    }
    if (vehicle_->parameterManager()->pendingWrites() || vehicle_->missionManager()->inProgress())
    {
        return tr("仍有参数写入或任务同步，请等待完成。");
    }
    return {};
}

QVariantMap MissionReturnService::prepare(const QVariantMap &draft)
{
    if (busy())
    {
        return failure(tr("返航参数正在同步，请等待完成。"));
    }
    const QVariantMap mission = draft.value("mission").toMap();
    bool is_numeric = false;
    const double altitude = mission.value("requested_return_altitude_m").toDouble(&is_numeric);
    QString error = operationError();
    if (error.isEmpty())
    {
        error = is_numeric ? MissionReturnSettings::altitudeError(vehicle_, altitude)
                           : tr("此草稿没有明确的返航高度要求。");
    }
    const QVariantMap settings = configuration();
    if (error.isEmpty() && !settings.value("available").toBool())
    {
        error = tr("当前返航高度不可用，请在参数页核对。");
    }
    if (!error.isEmpty() || draft.value("draftId").toString().isEmpty() ||
        mission.value("end_action") != "return_to_launch")
    {
        return failure(error.isEmpty() ? tr("请先生成带返航高度要求的普通返航草稿。") : error);
    }
    baseline_parameters_ = settings.value("parameters").toMap();
    expected_signature_ = MissionReturnSettings::signature(vehicle_);
    confirmation_id_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
    confirmation_age_.start();
    const double previous = baseline_parameters_.value("RTL_RETURN_ALT").toMap().value("value").toDouble();
    state_ = {{"operationId", QUuid::createUuid().toString(QUuid::WithoutBraces)},
              {"draftId", draft.value("draftId")},
              {"revision", draft.value("revision")},
              {"contentHash", draft.value("contentHash")},
              {"vehicleId", vehicle_->id()},
              {"vehicleUid", QString::number(vehicle_->vehicleUID())},
              {"vehicleSessionId", session_id_},
              {"parameter", "RTL_RETURN_ALT"},
              {"unit", "m"},
              {"previousValue", previous},
              {"requestedValue", altitude},
              {"writeRequired", !MissionReturnSettings::equivalent(previous, altitude)},
              {"writeAttempted", false},
              {"writeAcknowledged", false},
              {"readbackComplete", false},
              {"createdAtUtc", utcNow()}};
    guard_timer_.start();
    setState("prepared", tr("已准备返航高度操作，尚未写入；请核对当前值、目标值和作用范围。"));
    return {{"ok", true}, {"confirmationId", confirmation_id_}, {"operation", state_}, {"settings", settings}};
}

void MissionReturnService::dismiss(const QString &confirmationId)
{
    if (!confirmation_id_.isEmpty() && confirmationId == confirmation_id_)
    {
        setState("cancelled", tr("返航设置确认已取消，未发送参数写入。"));
    }
}

QVariantMap MissionReturnService::confirm(const QString &confirmationId, const QVariantMap &draft)
{
    if (confirmation_id_.isEmpty() || confirmationId != confirmation_id_)
    {
        return failure(tr("返航设置确认已失效，请重新核对。"));
    }
    const bool has_valid_age = confirmation_age_.isValid() && confirmation_age_.elapsed() < CONFIRMATION_TIMEOUT_MS;
    const QString error = operationError();
    if (!has_valid_age || !matchesDraft(state_, draft) || !error.isEmpty() ||
        expected_signature_ != MissionReturnSettings::signature(vehicle_))
    {
        invalidate(tr("草稿、飞机或返航设置已变化，或确认已超时；请重新核对。"));
        return failure(error.isEmpty() ? state_.value("statusText").toString() : error);
    }
    // A fresh pre-write read prevents a cached/optimistic edit from authorizing an unseen aircraft value.
    beginRead("checking");
    return {{"ok", true}, {"operationId", state_.value("operationId")}};
}

void MissionReturnService::beginRead(const QString &phase)
{
    pending_reads_.clear();
    if (!vehicle_)
    {
        invalidate(tr("飞机已断开，请重新核对返航设置。"));
        return;
    }
    const QVariantMap parameters = configuration().value("parameters").toMap();
    for (auto it = parameters.constBegin(); it != parameters.constEnd(); ++it)
    {
        if (it.value().toMap().value("available").toBool())
        {
            pending_reads_.insert(it.key());
        }
    }
    if (!pending_reads_.contains("RTL_RETURN_ALT"))
    {
        setState("failed", tr("返航高度参数不可用，未能回读核实。"));
        return;
    }
    const QVariant operation_id = state_.value("operationId");
    setState(phase, phase == "checking" ? tr("正在读取飞机当前返航配置；尚未写入。")
                                        : tr("写入已应答，正在独立读取返航配置进行核对。"));
    // Direct signal handlers may replace the draft or disconnect the aircraft before this call resumes.
    if (state_.value("state").toString() != phase || state_.value("operationId") != operation_id)
    {
        return;
    }
    watchdog_.start(TRANSACTION_TIMEOUT_MS);
    const QSet<QString> names = pending_reads_;
    for (const QString &name : names)
    {
        vehicle_->parameterManager()->refreshParameter(ParameterManager::defaultComponentId, name);
    }
}

void MissionReturnService::received(const QString &name, const QVariant &value)
{
    const QString phase = state_.value("state").toString();
    bool is_numeric = false;
    const double number = value.toDouble(&is_numeric);
    if (!is_numeric || !std::isfinite(number))
    {
        if (busy())
        {
            setState("failed", tr("返航参数 %1 返回了无效数值，未能核实。").arg(name));
        }
        return;
    }
    if (phase == "writing" && name == "RTL_RETURN_ALT")
    {
        state_.insert("acknowledgedValue", number);
        if (!MissionReturnSettings::equivalent(number, state_.value("requestedValue").toDouble()))
        {
            setState("mismatch", tr("飞控应答的返航高度与请求不一致，要求仍未完成。请重新读取核对。"));
            return;
        }
        state_.insert("writeAcknowledged", true);
        setState("awaiting_readback", tr("飞控已应答返航高度写入，尚未独立回读核实。"));
        QMetaObject::invokeMethod(
            this,
            [this]()
            {
                if (state_.value("state").toString() == "awaiting_readback")
                {
                    beginRead("reading_back");
                }
            },
            Qt::QueuedConnection);
    }
    else if ((phase == "checking" || phase == "reading_back") && pending_reads_.remove(name) &&
             pending_reads_.isEmpty())
    {
        QMetaObject::invokeMethod(this, &MissionReturnService::finishRead, Qt::QueuedConnection);
    }
    else
    {
        guard();
    }
}

void MissionReturnService::finishRead()
{
    const QString phase = state_.value("state").toString();
    if ((phase != "checking" && phase != "reading_back") || !pending_reads_.isEmpty())
    {
        return;
    }
    const QString error = operationError();
    if (!error.isEmpty())
    {
        invalidate(error);
        return;
    }
    const QVariantMap parameters = configuration().value("parameters").toMap();
    const double actual = parameters.value("RTL_RETURN_ALT").toMap().value("value").toDouble();
    const double target = state_.value("requestedValue").toDouble();
    if (phase == "reading_back")
    {
        state_.insert("readbackComplete", true);
        state_.insert("readbackValue", actual);
    }
    const QString value_error = MissionReturnSettings::altitudeError(vehicle_, target);
    QVariantMap remaining = parameters;
    QVariantMap baseline = baseline_parameters_;
    remaining.remove("RTL_RETURN_ALT");
    baseline.remove("RTL_RETURN_ALT");
    if (!value_error.isEmpty() || remaining != baseline ||
        (phase == "checking" && MissionReturnSettings::signature(vehicle_) != expected_signature_))
    {
        setState("mismatch", tr("返航配置在确认后发生变化，本次要求未核实；请重新查看实际设置。"));
        return;
    }
    if (phase == "checking" && !MissionReturnSettings::equivalent(actual, target))
    {
        const QVariant operation_id = state_.value("operationId");
        setState("writing", tr("已确认当前值，正在写入 RTL_RETURN_ALT；尚未收到飞控应答。"));
        // Publishing the phase may synchronously invalidate this operation through a Qt signal handler.
        if (state_.value("state").toString() != "writing" || state_.value("operationId") != operation_id)
        {
            return;
        }
        const QString write_error = operationError();
        if (!write_error.isEmpty())
        {
            invalidate(write_error);
            return;
        }
        if (MissionReturnSettings::signature(vehicle_) != expected_signature_ ||
            !MissionReturnSettings::altitudeError(vehicle_, target).isEmpty())
        {
            setState("mismatch", tr("写入前返航配置已变化，未发送参数写入；请重新核对。"));
            return;
        }
        Fact *fact = vehicle_->parameterManager()->getParameter(ParameterManager::defaultComponentId, "RTL_RETURN_ALT");
        if (!fact || !std::isfinite(target))
        {
            qWarning("MissionReturnService: invalid return-height write rejected");
            setState("failed", tr("返航高度写入未能开始，请重新核对参数。"));
            return;
        }
        state_.insert("writeAttempted", true);
        watchdog_.start(TRANSACTION_TIMEOUT_MS);
        fact->setRawValue(static_cast<float>(target));
        return;
    }
    state_.insert("readbackValue", actual);
    state_.insert("readbackComplete", true);
    if (!MissionReturnSettings::equivalent(actual, target))
    {
        setState("mismatch", tr("独立回读的返航高度与请求不一致，已完成的写入不会自动回滚。"));
        return;
    }
    verify();
}

void MissionReturnService::verify()
{
    expected_signature_ = MissionReturnSettings::signature(vehicle_);
    QVariantMap settings = configuration();
    settings.insert("source", "vehicle_parameter_readback");
    settings.insert("parameterWritePerformed", state_.value("writeAttempted"));
    state_.insert("settings", settings);
    state_.insert("verifiedAtUtc", utcNow());
    setState("verified", state_.value("writeAttempted").toBool()
                             ? tr("返航高度写入、应答及回读核对通过。航线上传仍需单独确认。")
                             : tr("飞机当前返航高度已满足要求，独立读取核对通过，未重复写入。"));
}

void MissionReturnService::guard()
{
    const QString phase = state_.value("state").toString();
    if (!busy() && phase != "prepared" && phase != "verified")
    {
        guard_timer_.stop();
        return;
    }
    if (!vehicle_ || state_.value("vehicleSessionId").toString() != session_id_ ||
        vehicle_->vehicleLinkManager()->communicationLost() || !vehicle_->parameterManager()->parametersReady())
    {
        invalidate(tr("飞机连接或参数同步状态已变化，请重新核实返航设置。"));
        return;
    }
    if ((busy() || phase == "prepared") && (vehicle_->armed() || vehicle_->flying()))
    {
        invalidate(tr("飞机已解锁或进入飞行状态，返航设置操作失效；已发送写入不会自动回滚。"));
        return;
    }
    if ((phase == "prepared" || phase == "verified") &&
        expected_signature_ != MissionReturnSettings::signature(vehicle_))
    {
        invalidate(tr("返航参数已变化，原核实与关联的起飞确认失效，请重新核实。"));
    }
}

QVariantMap MissionReturnService::verifiedBinding(const QVariantMap &draft) const
{
    return matchesDraft(state_, draft) && bindingProblems(vehicle_, state_).isEmpty() ? state_ : QVariantMap{};
}

QStringList MissionReturnService::bindingProblems(Vehicle *vehicle, const QVariantMap &binding) const
{
    if (binding.isEmpty())
    {
        return {};
    }
    if (!vehicle || vehicle != vehicle_ || binding.value("vehicleSessionId").toString() != session_id_ ||
        !state_.value("verified").toBool() || state_.value("operationId") != binding.value("operationId") ||
        expected_signature_ != MissionReturnSettings::signature(vehicle) ||
        vehicle->parameterManager()->pendingWrites())
    {
        return {tr("本次任务的返航设置核实已失效或参数仍在写入，请重新核对。")};
    }
    return {};
}

QStringList MissionReturnService::executionProblems(Vehicle *vehicle) const
{
    if (!vehicle || vehicle != vehicle_)
    {
        return {};
    }
    return busy() || (!state_.isEmpty() && vehicle->parameterManager()->pendingWrites())
               ? QStringList{tr("返航参数操作或原生参数写入尚未结束，暂不能确认起飞。")}
               : QStringList{};
}
