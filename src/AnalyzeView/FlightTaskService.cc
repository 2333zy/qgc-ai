#include "FlightTaskService.h"

#include "AIDiagnosticContextBuilder.h"
#include "AppSettings.h"
#include "FirmwarePlugin.h"
#include "MissionManager.h"
#include "MultiVehicleManager.h"
#include "ParameterManager.h"
#include "QGCCorePlugin.h"
#include "QGCOptions.h"
#include "SettingsManager.h"
#include "Vehicle.h"
#include "VehicleLinkManager.h"

#include <QtCore/QDateTime>
#include <QtCore/QJsonArray>
#include <QtCore/QUuid>

#include <cmath>
#include <utility>

namespace {

bool isQgcSpeedSetting(const QJsonObject &item)
{
    if (item.value(QStringLiteral("command")).toInt(-1) != MAV_CMD_DO_CHANGE_SPEED
        || item.value(QStringLiteral("frame")).toInt(-1) != MAV_FRAME_MISSION
        || !item.value(QStringLiteral("autoContinue")).toBool()) return false;

    // Match SpeedSection::appendSectionItems. Do not skip arbitrary DO actions
    // or speed commands that also change throttle or use relative values.
    const QJsonArray parameters = item.value(QStringLiteral("parameters")).toArray();
    if (parameters.size() != 7) return false;
    for (const QJsonValue &parameter : parameters) {
        if (!parameter.isDouble() || !std::isfinite(parameter.toDouble())) return false;
    }
    return (parameters.at(0).toDouble() == 0 || parameters.at(0).toDouble() == 1)
        && parameters.at(1).toDouble() > 0 && parameters.at(2).toDouble() == -1
        && parameters.at(3).toDouble() == 0 && parameters.at(4).toDouble() == 0
        && parameters.at(5).toDouble() == 0 && parameters.at(6).toDouble() == 0;
}

} // namespace

FlightTaskService::FlightTaskService(QObject *parent)
    : QObject(parent)
    , _preflight(this)
    , _sessions(this)
    , _logAnalysis(&_sessions, this)
{
    connect(&_preflight, &PreflightCheckController::missionReadinessChanged, this, &FlightTaskService::missionReadinessChanged);
    connect(&_preflight, &PreflightCheckController::missionReadinessChanged, this, &FlightTaskService::_refreshMissionExecution);
    connect(&_preflight, &PreflightCheckController::profileChanged, this, [this] {
        _interruptMissionStart(tr("The preflight profile changed during mission start."));
    });
    connect(&_preflight, &PreflightCheckController::busyChanged, this, [this] {
        if (_preflight.busy()) _interruptMissionStart(tr("A new preflight check interrupted mission start."));
    });
    _missionTimer.setInterval(100);
    connect(&_missionTimer, &QTimer::timeout, this, &FlightTaskService::_refreshMissionExecution);
    _automaticCheckTimer.setSingleShot(true);
    _automaticCheckTimer.setInterval(0);
    connect(&_automaticCheckTimer, &QTimer::timeout, this, &FlightTaskService::_runAutomaticCheck);
    connect(MultiVehicleManager::instance(), &MultiVehicleManager::activeVehicleChanged,
            this, &FlightTaskService::_activeVehicleChanged);
    _activeVehicleChanged(MultiVehicleManager::instance()->activeVehicle());
}

void FlightTaskService::_activeVehicleChanged(Vehicle *vehicle)
{
    _automaticCheckTimer.stop();
    for (const auto &connection : std::as_const(_vehicleConnections)) disconnect(connection);
    _vehicleConnections.clear();
    _activeVehicle = vehicle;
    _refreshMissionExecution();

    if (!vehicle) return;

    _vehicleConnections.append(connect(vehicle, &Vehicle::initialConnectComplete, this, [this] {
        _scheduleAutomaticCheck();
    }));
    _vehicleConnections.append(connect(vehicle->parameterManager(), &ParameterManager::parametersReadyChanged,
                                      this, [this](bool ready) {
        if (ready) _scheduleAutomaticCheck();
    }));
    _vehicleConnections.append(connect(vehicle->missionManager(), &MissionManager::newMissionItemsAvailable,
                                      this, [this](bool) {
        _scheduleAutomaticCheck();
    }));
    _vehicleConnections.append(connect(vehicle->missionManager(), &MissionManager::inProgressChanged, this, [this](bool inProgress) {
        if (inProgress) _interruptMissionStart(tr("Mission synchronization interrupted mission start."));
    }));
    _vehicleConnections.append(connect(vehicle, &Vehicle::homePositionChanged, this, [this] {
        // After the one-shot arming request, Home updates are recorded by the
        // session. Continue observing actual takeoff; no further command is sent.
        if (!_armCommandSent) _interruptMissionStart(tr("The Home point changed during mission start."));
    }));
    _vehicleConnections.append(connect(vehicle, &Vehicle::checkListStateChanged, this, &FlightTaskService::_refreshMissionExecution));
    _vehicleConnections.append(connect(vehicle->vehicleLinkManager(), &VehicleLinkManager::communicationLostChanged, this, [this](bool lost) {
        if (lost) _interruptMissionStart(tr("Aircraft communication was lost during mission start."));
    }));
    _vehicleConnections.append(connect(vehicle->vehicleLinkManager(), &VehicleLinkManager::allLinksRemoved, this, [this] {
        _interruptMissionStart(tr("The aircraft disconnected during mission start."));
    }));
    _vehicleConnections.append(connect(vehicle, &Vehicle::mavlinkMessageReceived, this, [this, vehicle](const mavlink_message_t &message) {
        if (!_missionStartInProgress() || vehicle != _missionVehicle || message.sysid != vehicle->id()
            || message.compid != vehicle->defaultComponentId()) return;
        if (message.msgid == MAVLINK_MSG_ID_EXTENDED_SYS_STATE && _armCommandSent) {
            mavlink_extended_sys_state_t flightState{};
            mavlink_msg_extended_sys_state_decode(&message, &flightState);
            _flightStateAge.restart();
            _inAirReported = flightState.landed_state == MAV_LANDED_STATE_IN_AIR || flightState.landed_state == MAV_LANDED_STATE_TAKEOFF;
            QMetaObject::invokeMethod(this, &FlightTaskService::_advanceMissionStart, Qt::QueuedConnection);
            return;
        }
        if (message.msgid != MAVLINK_MSG_ID_HEARTBEAT) return;
        mavlink_heartbeat_t heartbeat{};
        mavlink_msg_heartbeat_decode(&message, &heartbeat);
        _heartbeatAge.restart();
        _heartbeatMissionMode = (heartbeat.base_mode & MAV_MODE_FLAG_CUSTOM_MODE_ENABLED) && heartbeat.custom_mode == _missionCustomMode;
        _heartbeatArmed = heartbeat.base_mode & MAV_MODE_FLAG_SAFETY_ARMED;
        // Vehicle updates armed/mode fields in one heartbeat handler. Advance only after it returns.
        QMetaObject::invokeMethod(this, &FlightTaskService::_advanceMissionStart, Qt::QueuedConnection);
    }));
    _vehicleConnections.append(connect(vehicle, &Vehicle::mavCommandResult, this,
        [this, vehicle](int, int component, int command, int result, int failure) {
        if (!_missionStartInProgress() || vehicle != _missionVehicle || component != vehicle->defaultComponentId()) return;
        if ((command == MAV_CMD_COMPONENT_ARM_DISARM && _armCommandSent) || command == MAV_CMD_DO_SET_MODE) {
            if (failure != Vehicle::MavCmdResultCommandResultOnly) {
                _interruptMissionStart(tr("No conclusive command acknowledgement was received. Check the aircraft in QGC."));
            } else if (result != MAV_RESULT_ACCEPTED && result != MAV_RESULT_IN_PROGRESS) {
                _setMissionState(QStringLiteral("failed"), tr("The flight controller rejected mission start (command %1, result %2).").arg(command).arg(result));
            }
        }
    }));
    _vehicleConnections.append(connect(vehicle, &QObject::destroyed, this, [this] {
        _activeVehicleChanged(nullptr);
    }));

    if (vehicle->isInitialConnectComplete()) _scheduleAutomaticCheck();
}

void FlightTaskService::_scheduleAutomaticCheck()
{
    if (!_activeVehicle || !_activeVehicle->px4Firmware()) return;
    _automaticCheckTimer.start();
}

void FlightTaskService::_runAutomaticCheck()
{
    if (!_activeVehicle || !_activeVehicle->px4Firmware() || !_activeVehicle->isInitialConnectComplete()
        || _missionStartInProgress() || _preflight.busy() || !_preflight.canCheck()) return;
    _preflight.startCheck();
}

QVariantMap FlightTaskService::prepareMissionExecution(Vehicle *expectedVehicle)
{
    if (!expectedVehicle || expectedVehicle != _activeVehicle) {
        return {{QStringLiteral("state"), QStringLiteral("rejected")},
                {QStringLiteral("statusText"), tr("The request does not match the active aircraft.")}};
    }
    _refreshMissionExecution();
    // Repeated proposals never replace the aircraft/route binding or renew the deadline.
    const QString state = _missionExecution.value(QStringLiteral("state")).toString();
    if (_missionStartInProgress() || state == QStringLiteral("awaiting_confirmation")
        || (state == QStringLiteral("started") && _missionVehicle == expectedVehicle && (expectedVehicle->armed() || expectedVehicle->flying()))) return _missionExecution;

    _automaticCheckTimer.stop();
    _missionVehicle = expectedVehicle;
    _armCommandSent = false;
    _requestedReadiness = _preflight.missionReadiness();
    _missionSnapshot = AIDiagnosticContextBuilder::buildPreflightSnapshot(expectedVehicle);
    const QDateTime now = QDateTime::currentDateTimeUtc();
    _missionExecution = {
        {QStringLiteral("requestId"), QUuid::createUuid().toString(QUuid::WithoutBraces)},
        {QStringLiteral("vehicleId"), expectedVehicle->id()},
        {QStringLiteral("checkId"), _requestedReadiness.value(QStringLiteral("checkId"))},
        {QStringLiteral("missionSignature"), _requestedReadiness.value(QStringLiteral("missionSignature"))},
        {QStringLiteral("mission"), _missionSnapshot.value(QStringLiteral("mission")).toObject().toVariantMap()},
        {QStringLiteral("home"), _missionSnapshot.value(QStringLiteral("home")).toObject().toVariantMap()},
        {QStringLiteral("profile"), _preflight.report().value(QStringLiteral("profile"))},
        {QStringLiteral("createdAtUtc"), now.toString(Qt::ISODateWithMs)},
        {QStringLiteral("expiresAtUtc"), now.addMSecs(_confirmationTimeoutMs).toString(Qt::ISODateWithMs)},
        {QStringLiteral("completePreflight"), false}
    };
    _confirmationAge.start();
    const QStringList problems = _confirmationProblems();
    if (!problems.isEmpty()) {
        _setMissionState(QStringLiteral("blocked"), tr("Mission execution cannot be confirmed."), problems);
    } else {
        _setMissionState(QStringLiteral("awaiting_confirmation"), tr("Review the route and confirm within 30 seconds. No flight command has been sent."));
        _missionTimer.start();
    }
    return _missionExecution;
}

QStringList FlightTaskService::_confirmationProblems() const
{
    QStringList reasons = _localControlProblems();
    if (_sessions.observing() && _sessions.currentSession().value(QStringLiteral("requestId"))
        != _missionExecution.value(QStringLiteral("requestId"))) {
        reasons.append(tr("Finish or archive the existing flight observation before confirming another mission."));
    }
    const QVariantMap live = _preflight.missionReadiness();
    if (!_missionVehicle || _missionVehicle != _activeVehicle) reasons.append(tr("The active aircraft changed or disconnected."));
    if (!live.value(QStringLiteral("canConfirm")).toBool()) {
        reasons.append(live.value(QStringLiteral("statusText")).toString());
        reasons.append(live.value(QStringLiteral("reasons")).toStringList());
    }
    for (const QString &key : {QStringLiteral("checkId"), QStringLiteral("vehicleSessionId"), QStringLiteral("missionSignature")}) {
        if (live.value(key).toString().isEmpty() || live.value(key) != _requestedReadiness.value(key)) {
            reasons.append(tr("The aircraft, route, or preflight check changed. Request a new confirmation."));
            break;
        }
    }
    const QJsonObject mission = _missionSnapshot.value(QStringLiteral("mission")).toObject();
    const QJsonArray items = mission.value(QStringLiteral("items")).toArray();
    if (mission.value(QStringLiteral("currentIndex")).toInt(-1) != 0) {
        reasons.append(tr("A new mission must start at current item 0. Re-upload and verify the route; resuming a previous mission is not supported."));
    }
    const int takeoffIndex = !items.isEmpty() && isQgcSpeedSetting(items.first().toObject()) ? 1 : 0;
    if (takeoffIndex >= items.size()
        || items.at(takeoffIndex).toObject().value(QStringLiteral("command")).toInt(-1) != MAV_CMD_NAV_TAKEOFF) {
        reasons.append(tr("The mission must start with an explicit takeoff, optionally preceded by one standard QGC speed setting. Verify and re-upload the route."));
    }
    reasons.removeDuplicates();
    reasons.removeAll(QString());
    return reasons;
}

QStringList FlightTaskService::_localControlProblems() const
{
    QStringList reasons;
    if (!_missionVehicle) return reasons;
    AppSettings *settings = SettingsManager::instance()->appSettings();
    QGCOptions *options = QGCCorePlugin::instance()->options();
    if (settings->useChecklist()->rawValue().toBool() && settings->enforceChecklist()->rawValue().toBool()
        && !options->preFlightChecklistUrl().isEmpty() && _missionVehicle->checkListState() != Vehicle::CheckListPassed) {
        reasons.append(tr("Complete QGC's enforced preflight checklist before starting the mission."));
    }
    if (options->guidedActionsRequireRCRSSI() && (_missionVehicle->rcRSSI() <= 0 || _missionVehicle->rcRSSI() > 100)) {
        reasons.append(tr("QGC requires an available remote-control signal for guided flight actions."));
    }
    return reasons;
}

void FlightTaskService::_refreshMissionExecution()
{
    if (_missionStartInProgress()) {
        // Readiness notifications can occur inside Vehicle's heartbeat handler.
        QMetaObject::invokeMethod(this, &FlightTaskService::_advanceMissionStart, Qt::QueuedConnection);
        return;
    }
    if (_missionExecution.value(QStringLiteral("state")).toString() != QStringLiteral("awaiting_confirmation")) return;
    if (_confirmationAge.elapsed() >= _confirmationTimeoutMs) {
        _setMissionState(QStringLiteral("expired"), tr("Mission confirmation expired. Request a new confirmation."));
        return;
    }
    const QStringList problems = _confirmationProblems();
    if (!problems.isEmpty()) _setMissionState(QStringLiteral("invalidated"), tr("Mission confirmation is no longer valid."), problems);
}

void FlightTaskService::cancelMissionExecution(const QString &requestId)
{
    if (requestId.isEmpty() || requestId != _missionExecution.value(QStringLiteral("requestId")).toString()
        || _missionExecution.value(QStringLiteral("state")).toString() != QStringLiteral("awaiting_confirmation")) return;
    _setMissionState(QStringLiteral("cancelled"), tr("Mission request cancelled. No flight command has been sent."));
}

void FlightTaskService::_setMissionState(const QString &state, const QString &text, const QStringList &reasons)
{
    _missionExecution.insert(QStringLiteral("state"), state);
    _missionExecution.insert(QStringLiteral("statusText"), text);
    _missionExecution.insert(QStringLiteral("reasons"), reasons);
    if (state == QStringLiteral("awaiting_confirmation") || _missionStartInProgress()) _missionTimer.start();
    else _missionTimer.stop();
    _sessions.updateStartup(_missionExecution.value(QStringLiteral("requestId")).toString(), state, text, _armCommandSent);
    emit missionExecutionChanged();
}

bool FlightTaskService::_missionStartInProgress() const
{
    const QString state = _missionExecution.value(QStringLiteral("state")).toString();
    return state == QStringLiteral("setting_mode") || state == QStringLiteral("arming") || state == QStringLiteral("waiting_takeoff");
}

void FlightTaskService::confirmMissionExecution(const QString &requestId)
{
    _refreshMissionExecution();
    if (requestId.isEmpty() || requestId != _missionExecution.value(QStringLiteral("requestId")).toString()
        || _missionExecution.value(QStringLiteral("state")).toString() != QStringLiteral("awaiting_confirmation")) return;
    const QStringList problems = _confirmationProblems();
    if (!problems.isEmpty()) {
        _setMissionState(QStringLiteral("invalidated"), tr("Mission confirmation is no longer valid."), problems);
        return;
    }
    uint8_t baseMode = 0;
    if (!_missionVehicle->firmwarePlugin()->setFlightMode(_missionVehicle->missionFlightMode(), &baseMode, &_missionCustomMode)) {
        _setMissionState(QStringLiteral("failed"), tr("QGC could not resolve the PX4 mission mode."));
        return;
    }
    _heartbeatAge.invalidate();
    _flightStateAge.invalidate();
    _inAirReported = false;
    _heartbeatMissionMode = false;
    _heartbeatArmed = false;
    _stepAge.start();
    // Consume confirmation before invoking any vehicle API. It cannot be clicked twice.
    _missionExecution.insert(QStringLiteral("confirmedAtUtc"), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    // Session notifications can synchronously re-enter the confirmation handler.
    _missionExecution.insert(QStringLiteral("state"), QStringLiteral("setting_mode"));
    const QString flightId = _sessions.beginSession(_missionVehicle, _missionExecution, _requestedReadiness,
                                                   _preflight.report(), _missionSnapshot);
    if (flightId.isEmpty()) {
        _setMissionState(QStringLiteral("failed"), tr("A flight session could not be created. No flight command was sent."));
        return;
    }
    _missionExecution.insert(QStringLiteral("flightId"), flightId);
    _setMissionState(QStringLiteral("setting_mode"), tr("Requesting mission mode; waiting for flight-controller telemetry."));
    _preflight._invalidate(tr("Mission start was requested. Run a new check before another attempt."));
    if (!_missionStartInProgress() || !_missionVehicle) return;
    _missionVehicle->setFlightMode(_missionVehicle->missionFlightMode());
}

QStringList FlightTaskService::_startProblems(bool evaluatePreflight) const
{
    QStringList reasons = _localControlProblems();
    if (!_missionVehicle || _missionVehicle != _activeVehicle) {
        return {tr("The active aircraft changed or disconnected.")};
    }
    const auto link = _missionVehicle->vehicleLinkManager()->primaryLink().lock();
    if (!link || !link->isConnected() || _missionVehicle->vehicleLinkManager()->communicationLost()) {
        reasons.append(tr("Aircraft communication was lost during mission start."));
    }
    if (_preflight.busy() || _preflight._sessionId != _requestedReadiness.value(QStringLiteral("vehicleSessionId")).toString()
        || _preflight._checkId != _requestedReadiness.value(QStringLiteral("checkId")).toString()) {
        reasons.append(tr("The aircraft, route, or preflight check changed. Request a new confirmation."));
    }
    const QJsonObject snapshot = AIDiagnosticContextBuilder::buildPreflightSnapshot(_missionVehicle);
    QJsonObject mission = snapshot.value(QStringLiteral("mission")).toObject();
    QJsonObject requestedMission = _missionSnapshot.value(QStringLiteral("mission")).toObject();
    // Once arming has been requested, normal mission execution can advance the
    // current item before the next flight-state message. Keep the route bound.
    if (_armCommandSent && mission.value(QStringLiteral("currentIndex")).toInt(-1) >= 0
        && mission.value(QStringLiteral("currentIndex")).toInt(-1) < mission.value(QStringLiteral("itemCount")).toInt()) {
        mission.remove(QStringLiteral("currentIndex"));
        requestedMission.remove(QStringLiteral("currentIndex"));
    }
    if (mission != requestedMission) {
        reasons.append(tr("The mission route or current item changed during mission start."));
    }
    const auto homeCoordinate = [](const QJsonObject &value) {
        return value.value(QStringLiteral("home")).toObject().value(QStringLiteral("coordinate")).toObject().value(QStringLiteral("rawValue"));
    };
    if (!_armCommandSent && homeCoordinate(snapshot) != homeCoordinate(_missionSnapshot)) {
        reasons.append(tr("The Home point changed during mission start."));
    }
    if (evaluatePreflight) {
        // Expected mode changes expire the saved report. Before arming, independently
        // evaluate all live rules using the current profile and original route binding.
        const QJsonObject live = PreflightCheckEngine::evaluate(snapshot, _preflight._profile);
        if (live.value(QStringLiteral("profile")).toObject().toVariantMap() != _missionExecution.value(QStringLiteral("profile")).toMap()) {
            reasons.append(tr("The preflight profile changed during mission start."));
        }
        if (live.value(QStringLiteral("summary")).toObject().value(QStringLiteral("status")).toString() != QStringLiteral("passed")) {
            for (const QJsonValue &value : live.value(QStringLiteral("items")).toArray()) {
                const QJsonObject check = value.toObject();
                if (check.value(QStringLiteral("status")).toString() != QStringLiteral("passed")) reasons.append(check.value(QStringLiteral("reason")).toString());
            }
        }
    }
    reasons.removeDuplicates();
    return reasons;
}

void FlightTaskService::_interruptMissionStart(const QString &reason)
{
    if (!_missionStartInProgress()) return;
    _setMissionState(_armCommandSent ? QStringLiteral("unverified") : QStringLiteral("failed"),
        _armCommandSent ? tr("Mission-start outcome is unconfirmed. Check the aircraft in QGC; commands will not be retried.")
                        : tr("Mission start stopped before arming."), {reason});
}

void FlightTaskService::_advanceMissionStart()
{
    if (!_missionStartInProgress() || _advancing) return;
    _advancing = true;
    const auto advance = [this] {
        const QString state = _missionExecution.value(QStringLiteral("state")).toString();
        const QStringList problems = _startProblems(!_armCommandSent);
        if (!problems.isEmpty()) {
            _interruptMissionStart(problems.join(QStringLiteral("\n")));
            return;
        }
        if (state == QStringLiteral("setting_mode")) {
            const QString mode = _missionVehicle->flightMode();
            if (mode != _missionSnapshot.value(QStringLiteral("core")).toObject().value(QStringLiteral("flightMode")).toString()
                && mode != _missionVehicle->missionFlightMode()) {
                _interruptMissionStart(tr("An unexpected flight-mode change interrupted mission start."));
            } else if (_heartbeatAge.isValid() && _heartbeatAge.elapsed() < 2000 && _heartbeatMissionMode) {
                if (_heartbeatArmed || _missionVehicle->armed() || _missionVehicle->flying()) {
                    _interruptMissionStart(tr("The aircraft was already armed by another action."));
                    return;
                }
                _armCommandSent = true;
                _missionExecution.insert(QStringLiteral("armCommandSent"), true);
                _stepAge.restart();
                _setMissionState(QStringLiteral("arming"), tr("Mission mode confirmed. Requesting arming once; waiting for telemetry."));
                if (_missionStartInProgress() && _missionVehicle) _missionVehicle->setArmed(true, false);
            } else if (_stepAge.elapsed() >= _modeTimeoutMs) {
                _interruptMissionStart(tr("Mission-mode confirmation timed out; no arming command was sent."));
            }
        } else {
            if (!_heartbeatAge.isValid() || _heartbeatAge.elapsed() >= 2000 || !_heartbeatMissionMode) {
                _interruptMissionStart(tr("Mission-mode telemetry was lost or the flight mode changed."));
                return;
            }
            if (_heartbeatArmed && _missionVehicle->armed()) {
                if (_missionVehicle->flying() && _inAirReported && _flightStateAge.isValid() && _flightStateAge.elapsed() < 3000) {
                    _missionExecution.insert(QStringLiteral("startedAtUtc"), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
                    _setMissionState(QStringLiteral("started"), tr("Flight telemetry confirms that the aircraft is armed, in mission mode, and flying."));
                } else if (state == QStringLiteral("arming")) {
                    _stepAge.restart();
                    _setMissionState(QStringLiteral("waiting_takeoff"), tr("Armed in mission mode; waiting for takeoff telemetry."));
                } else if (_stepAge.elapsed() >= _takeoffTimeoutMs) {
                    _interruptMissionStart(tr("Takeoff telemetry was not confirmed before the timeout."));
                }
            } else if (state == QStringLiteral("waiting_takeoff")) {
                _interruptMissionStart(tr("The aircraft disarmed before takeoff was confirmed."));
            } else if (_stepAge.elapsed() >= _armTimeoutMs) {
                _interruptMissionStart(tr("Arming telemetry was not confirmed before the timeout."));
            }
        }
    };
    advance();
    _advancing = false;
}
