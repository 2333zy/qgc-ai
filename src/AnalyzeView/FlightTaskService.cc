/**
 * @file FlightTaskService.cc
 * @brief Bind mission facts and native permission to a single human takeoff authorization.
 * @author Codex
 * @date 2026-11-11
 * @ingroup AnalyzeView
 */
#include "FlightTaskService.h"

#include <QtCore/QCryptographicHash>
#include <QtCore/QDateTime>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QUuid>
#include <cmath>
#include <utility>

#include "AIDiagnosticContextBuilder.h"
#include "AppSettings.h"
#include "FirmwarePlugin.h"
#include "HealthAndArmingCheckReport.h"
#include "MissionManager.h"
#include "MissionPlanSummary.h"
#include "MissionPlanningService.h"
#include "MultiVehicleManager.h"
#include "ParameterManager.h"
#include "QGCApplication.h"
#include "QGCCorePlugin.h"
#include "QGCOptions.h"
#include "SettingsManager.h"
#include "Vehicle.h"
#include "VehicleLinkManager.h"

namespace {

QString missionSignature(const QJsonObject &snapshot)
{
    return QString::fromLatin1(QCryptographicHash::hash(
        QJsonDocument(snapshot.value(QStringLiteral("mission")).toObject()).toJson(QJsonDocument::Compact),
        QCryptographicHash::Sha256).toHex());
}

} // namespace

FlightTaskService::FlightTaskService(QObject *parent)
    : QObject(parent), _preflight(this), _sessions(this), _logAnalysis(&_sessions, this), followup_(&_sessions, this)
{
    _missionTimer.setInterval(100);
    connect(&_missionTimer, &QTimer::timeout, this, &FlightTaskService::_refreshMissionExecution);
    connect(MultiVehicleManager::instance(), &MultiVehicleManager::activeVehicleChanged,
            this, &FlightTaskService::_activeVehicleChanged);
    _activeVehicleChanged(MultiVehicleManager::instance()->activeVehicle());
    connect(qgcApp()->missionPlanningService(), &MissionPlanningService::uploadStateChanged, this,
            &FlightTaskService::_notifyReadiness);
    connect(qgcApp()->missionPlanningService(), &MissionPlanningService::returnSettingsChanged, this,
            &FlightTaskService::_notifyReadiness);
}

void FlightTaskService::_activeVehicleChanged(Vehicle *vehicle)
{
    for (const auto &connection : std::as_const(_vehicleConnections)) disconnect(connection);
    _vehicleConnections.clear();
    _activeVehicle = vehicle;
    _vehicleSessionId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    _notifyReadiness();

    if (!vehicle) return;

    _vehicleConnections.append(connect(vehicle, &Vehicle::initialConnectComplete, this, &FlightTaskService::_notifyReadiness));
    _vehicleConnections.append(connect(vehicle->parameterManager(), &ParameterManager::parametersReadyChanged,
                                      this, &FlightTaskService::_notifyReadiness));
    _vehicleConnections.append(connect(vehicle->missionManager(), &MissionManager::newMissionItemsAvailable,
                                      this, &FlightTaskService::_notifyReadiness));
    _vehicleConnections.append(connect(vehicle->missionManager(), &MissionManager::currentIndexChanged, this,
                                       &FlightTaskService::_notifyReadiness));
    _vehicleConnections.append(connect(vehicle->missionManager(), &MissionManager::inProgressChanged, this, [this](bool inProgress) {
        if (inProgress) _interruptMissionStart(tr("Mission synchronization interrupted mission start."));
        _notifyReadiness();
    }));
    _vehicleConnections.append(connect(vehicle->healthAndArmingCheckReport(), &HealthAndArmingCheckReport::updated,
                                      this, &FlightTaskService::_notifyReadiness));
    _vehicleConnections.append(connect(vehicle, &Vehicle::armedChanged, this, &FlightTaskService::_notifyReadiness));
    _vehicleConnections.append(connect(vehicle, &Vehicle::flyingChanged, this, &FlightTaskService::_notifyReadiness));
    _vehicleConnections.append(connect(vehicle, &Vehicle::flightModeChanged, this, &FlightTaskService::_notifyReadiness));
    _vehicleConnections.append(connect(vehicle, &Vehicle::checkListStateChanged, this, &FlightTaskService::_refreshMissionExecution));
    _vehicleConnections.append(connect(vehicle->vehicleLinkManager(), &VehicleLinkManager::communicationLostChanged, this, [this](bool lost) {
        if (lost) {
            _vehicleSessionId = QUuid::createUuid().toString(QUuid::WithoutBraces);
            _interruptMissionStart(tr("Aircraft communication was lost during mission start."));
        }
        _notifyReadiness();
    }));
    _vehicleConnections.append(connect(vehicle->vehicleLinkManager(), &VehicleLinkManager::allLinksRemoved, this, [this] {
        _interruptMissionStart(tr("The aircraft disconnected during mission start."));
        _vehicleSessionId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        _notifyReadiness();
    }));
    _vehicleConnections.append(connect(vehicle->vehicleLinkManager(), &VehicleLinkManager::primaryLinkChanged, this, [this] {
        _vehicleSessionId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        _interruptMissionStart(tr("The aircraft link changed during mission start."));
        _notifyReadiness();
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

}

void FlightTaskService::_notifyReadiness()
{
    emit missionReadinessChanged();
    _refreshMissionExecution();
}

QStringList FlightTaskService::_nativePermissionProblems() const
{
    if (!_activeVehicle) return {tr("Connect a PX4 aircraft to read its mission-start permission.")};
    const auto *report = _activeVehicle->healthAndArmingCheckReport();
    if (!report->valid() || !report->missionCheckAvailable()) {
        return {tr("Waiting for the flight controller's health report and mission-start permission.")};
    }
    if (report->canStartMission()) return {};
    QStringList reasons{tr("The flight controller does not currently permit mission start. Check QGC's vehicle status.")};
    const QJsonArray problems = AIDiagnosticContextBuilder::buildHealthAndArmingCheckReport(_activeVehicle)
        .value(QStringLiteral("problemsForCurrentMode")).toArray();
    for (const QJsonValue &problem : problems) {
        const QString message = problem.toObject().value(QStringLiteral("message")).toString();
        if (!message.isEmpty()) reasons.append(message);
    }
    return reasons;
}

QVariantMap FlightTaskService::missionReadiness() const
{
    QStringList reasons;
    const QJsonObject snapshot = AIDiagnosticContextBuilder::buildPreflightSnapshot(_activeVehicle);
    if (!_activeVehicle) {
        reasons.append(tr("Connect a PX4 aircraft to read its mission-start permission."));
    } else {
        if (!_activeVehicle->px4Firmware()) reasons.append(tr("AI mission execution currently supports PX4 aircraft only."));
        const auto link = _activeVehicle->vehicleLinkManager()->primaryLink().lock();
        if (!link || !link->isConnected() || _activeVehicle->vehicleLinkManager()->communicationLost()) {
            reasons.append(tr("Aircraft communication is unavailable."));
        }
        if (_activeVehicle->armed() || _activeVehicle->flying()) {
            reasons.append(tr("A new mission requires a disarmed aircraft on the ground."));
        }
        if (!snapshot.value(QStringLiteral("mission")).toObject().value(QStringLiteral("available")).toBool()) {
            reasons.append(tr("Upload a mission and wait for synchronization with the aircraft to finish."));
        }
        reasons.append(_nativePermissionProblems());
        reasons.append(qgcApp()->missionPlanningService()->uploads()->executionProblems(_activeVehicle));
        reasons.append(qgcApp()->missionPlanningService()->returnService()->executionProblems(_activeVehicle));
    }
    const bool ready = reasons.isEmpty();
    return {{QStringLiteral("state"), ready ? QStringLiteral("ready") : QStringLiteral("blocked")},
            {QStringLiteral("statusText"),
             ready ? tr("The flight controller permits mission start. Review and confirm the route.")
                   : tr("Mission start is unavailable. Check the flight-controller status and uploaded route.")},
            {QStringLiteral("canConfirm"), ready},
            {QStringLiteral("reasons"), reasons},
            {QStringLiteral("source"), QStringLiteral("flight_controller")},
            {QStringLiteral("healthAndArmingCheckReport"),
             snapshot.value(QStringLiteral("healthAndArmingCheckReport")).toObject().toVariantMap()},
            {QStringLiteral("vehicleId"), _activeVehicle ? QVariant(_activeVehicle->id()) : QVariant()},
            {QStringLiteral("vehicleSessionId"), _vehicleSessionId},
            {QStringLiteral("missionSignature"), missionSignature(snapshot)},
            {QStringLiteral("currentMissionIndex"),
             snapshot.value(QStringLiteral("mission")).toObject().value(QStringLiteral("currentIndex")).toInt(-1)},
            {QStringLiteral("completePreflight"), false}};
}

QVariantMap FlightTaskService::setFlightMonitoring(const QStringList &topics)
{
    const QStringList allowed{"battery", "gps", "route", "attitude"};
    QStringList normalized;
    for (const QString &topic : topics)
    {
        if (!allowed.contains(topic) || normalized.contains(topic))
        {
            return {{"ok", false}, {"message", tr("关注点无效或重复；可选电池、GPS、航线和姿态。")}};
        }
        normalized.append(topic);
    }
    // Keep stable ordering for the proposal, tool response and saved flight record.
    QStringList ordered;
    for (const QString &topic : allowed)
    {
        if (normalized.contains(topic))
        {
            ordered.append(topic);
        }
    }
    const QString state = _missionExecution.value("state").toString();
    const bool can_update_proposal =
        !_sessions.observing() && (state == "reviewing" || state == "awaiting_confirmation");
    if (monitoring_topics_ != ordered)
    {
        monitoring_topics_ = ordered;
        emit monitoringTopicsChanged();
    }
    if (can_update_proposal)
    {
        _missionExecution.insert("monitoringTopics", ordered);
        emit missionExecutionChanged();
    }
    return {{"ok", true},
            {"topics", ordered},
            {"pendingProposalUpdated", can_update_proposal},
            {"message", tr("关注点只用于事件跟进和飞后分析；已开始飞行的关注点保持不变。")}};
}

QVariantMap FlightTaskService::prepareMissionExecution(Vehicle *expectedVehicle, bool should_wait_for_explanation)
{
    if (!expectedVehicle || expectedVehicle != _activeVehicle)
    {
        return {{QStringLiteral("state"), QStringLiteral("rejected")},
                {QStringLiteral("statusText"), tr("The request does not match the active aircraft.")}};
    }
    _refreshMissionExecution();
    // Repeated proposals never replace the aircraft/route binding or renew the deadline.
    const QString state = _missionExecution.value(QStringLiteral("state")).toString();
    if (_missionStartInProgress() || _missionExecution.value(QStringLiteral("awaitingExplanation")).toBool() ||
        state == QStringLiteral("awaiting_confirmation") ||
        (state == QStringLiteral("started") && _missionVehicle == expectedVehicle &&
         (expectedVehicle->armed() || expectedVehicle->flying())))
    {
        return _missionExecution;
    }

    _missionVehicle = expectedVehicle;
    _armCommandSent = false;
    _requestedReadiness = missionReadiness();
    _missionSnapshot = AIDiagnosticContextBuilder::buildPreflightSnapshot(expectedVehicle);
    const QDateTime now = QDateTime::currentDateTimeUtc();
    _missionExecution = {
        {QStringLiteral("requestId"), QUuid::createUuid().toString(QUuid::WithoutBraces)},
        {QStringLiteral("vehicleId"), expectedVehicle->id()},
        {QStringLiteral("readinessSource"), QStringLiteral("flight_controller")},
        {QStringLiteral("readiness"), _requestedReadiness},
        {QStringLiteral("monitoringTopics"), monitoring_topics_},
        {QStringLiteral("awaitingExplanation"), should_wait_for_explanation},
        {QStringLiteral("missionSignature"), _requestedReadiness.value(QStringLiteral("missionSignature"))},
        {QStringLiteral("mission"), _missionSnapshot.value(QStringLiteral("mission")).toObject().toVariantMap()},
        {QStringLiteral("missionPlan"),
         MissionPlanSummary::build(_missionSnapshot.value(QStringLiteral("mission")).toObject()).toVariantMap()},
        {QStringLiteral("home"), _missionSnapshot.value(QStringLiteral("home")).toObject().toVariantMap()},
        {QStringLiteral("createdAtUtc"), now.toString(Qt::ISODateWithMs)},
        {QStringLiteral("expiresAtUtc"),
         should_wait_for_explanation ? QString() : now.addMSecs(_confirmationTimeoutMs).toString(Qt::ISODateWithMs)},
        {QStringLiteral("completePreflight"), false}};
    _missionExecution.insert(QStringLiteral("missionUpload"),
                             qgcApp()->missionPlanningService()->uploads()->verifiedBinding(expectedVehicle));
    const QVariantMap return_binding = _missionExecution.value("missionUpload").toMap().value("returnSetting").toMap();
    _missionExecution.insert(QStringLiteral("returnSetting"), return_binding);
    _confirmationAge.invalidate();
    if (!should_wait_for_explanation)
    {
        _confirmationAge.start();
    }
    const QStringList problems = _confirmationProblems();
    if (!problems.isEmpty())
    {
        _setMissionState(QStringLiteral("blocked"), tr("Mission execution cannot be confirmed."), problems);
    }
    else if (should_wait_for_explanation)
    {
        _setMissionState(QStringLiteral("reviewing"), tr("Reviewing flight-controller permission and route facts."));
    }
    else
    {
        constexpr int MILLISECONDS_PER_SECOND = 1000;
        _setMissionState(QStringLiteral("awaiting_confirmation"),
                         tr("Review the route and click Take off within %1 seconds. No flight command has been sent.")
                             .arg(_confirmationTimeoutMs / MILLISECONDS_PER_SECOND));
        _missionTimer.start();
    }
    return _missionExecution;
}

QVariantMap FlightTaskService::completeMissionExplanation(const QString &requestId)
{
    if (requestId.isEmpty() || requestId != _missionExecution.value(QStringLiteral("requestId")).toString() ||
        !_missionExecution.value(QStringLiteral("awaitingExplanation")).toBool())
    {
        return _missionExecution;
    }

    // Re-read permission and the bound route after network/tool latency, before exposing a human authorization.
    _refreshMissionExecution();
    if (requestId != _missionExecution.value(QStringLiteral("requestId")).toString())
    {
        return _missionExecution;
    }
    _missionExecution.insert(QStringLiteral("awaitingExplanation"), false);
    if (_missionExecution.value(QStringLiteral("state")).toString() != QStringLiteral("reviewing"))
    {
        emit missionExecutionChanged();
        return _missionExecution;
    }

    constexpr int MILLISECONDS_PER_SECOND = 1000;
    _confirmationAge.start();
    _missionExecution.insert(
        QStringLiteral("expiresAtUtc"),
        QDateTime::currentDateTimeUtc().addMSecs(_confirmationTimeoutMs).toString(Qt::ISODateWithMs));
    _setMissionState(QStringLiteral("awaiting_confirmation"),
                     tr("Review the route and click Take off within %1 seconds. No flight command has been sent.")
                         .arg(_confirmationTimeoutMs / MILLISECONDS_PER_SECOND));
    return _missionExecution;
}

QStringList FlightTaskService::_confirmationProblems() const
{
    QStringList reasons = _localControlProblems();
    if (_sessions.observing() && _sessions.currentSession().value(QStringLiteral("requestId"))
        != _missionExecution.value(QStringLiteral("requestId"))) {
        reasons.append(tr("Finish or archive the existing flight observation before confirming another mission."));
    }
    const QVariantMap live = missionReadiness();
    reasons.append(qgcApp()->missionPlanningService()->returnService()->bindingProblems(
        _missionVehicle, _missionExecution.value("returnSetting").toMap()));
    if (!_missionVehicle || _missionVehicle != _activeVehicle) reasons.append(tr("The active aircraft changed or disconnected."));
    if (!live.value(QStringLiteral("canConfirm")).toBool()) {
        reasons.append(live.value(QStringLiteral("statusText")).toString());
        reasons.append(live.value(QStringLiteral("reasons")).toStringList());
    }
    for (const QString &key : {QStringLiteral("vehicleSessionId"), QStringLiteral("missionSignature")}) {
        if (live.value(key).toString().isEmpty() || live.value(key) != _requestedReadiness.value(key)) {
            reasons.append(tr("The aircraft connection or route changed. Request a new confirmation."));
            break;
        }
    }
    const QJsonObject mission = _missionSnapshot.value(QStringLiteral("mission")).toObject();
    const QJsonArray items = mission.value(QStringLiteral("items")).toArray();
    if (mission.value(QStringLiteral("currentIndex")).toInt(-1) != 0) {
        reasons.append(tr("A new mission must start at current item 0. Re-upload and verify the route; resuming a previous mission is not supported."));
    }
    const int takeoffIndex = !items.isEmpty()
        && MissionPlanSummary::isStandardSpeedSetting(items.first().toObject()) ? 1 : 0;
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
    const QString state = _missionExecution.value(QStringLiteral("state")).toString();
    if (state != QStringLiteral("awaiting_confirmation") && state != QStringLiteral("reviewing"))
    {
        return;
    }
    if (state == QStringLiteral("awaiting_confirmation") && _confirmationAge.elapsed() >= _confirmationTimeoutMs)
    {
        _setMissionState(QStringLiteral("expired"), tr("Mission confirmation expired. Request a new confirmation."));
        return;
    }
    const QStringList problems = _confirmationProblems();
    if (!problems.isEmpty())
    {
        _setMissionState(QStringLiteral("invalidated"), tr("Mission confirmation is no longer valid."), problems);
    }
}

void FlightTaskService::cancelMissionExecution(const QString &requestId)
{
    const bool is_awaiting_explanation = _missionExecution.value(QStringLiteral("awaitingExplanation")).toBool();
    if (requestId.isEmpty() || requestId != _missionExecution.value(QStringLiteral("requestId")).toString() ||
        (!is_awaiting_explanation &&
         _missionExecution.value(QStringLiteral("state")).toString() != QStringLiteral("awaiting_confirmation")))
    {
        return;
    }
    _missionExecution.insert(QStringLiteral("awaitingExplanation"), false);
    _setMissionState(QStringLiteral("cancelled"),
                     is_awaiting_explanation
                         ? tr("The explanation did not finish. No takeoff confirmation is available.")
                         : tr("Mission request cancelled. No flight command has been sent."));
}

void FlightTaskService::_setMissionState(const QString &state, const QString &text, const QStringList &reasons)
{
    _missionExecution.insert(QStringLiteral("state"), state);
    _missionExecution.insert(QStringLiteral("statusText"), text);
    _missionExecution.insert(QStringLiteral("reasons"), reasons);
    if (state == QStringLiteral("awaiting_confirmation") || state == QStringLiteral("reviewing") ||
        _missionStartInProgress())
    {
        _missionTimer.start();
    }
    else
    {
        _missionTimer.stop();
    }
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
    // Record the native permission at confirmation time, without manufacturing a
    // six-item preflight report. Existing saved reports remain readable.
    const QVariantMap confirmedReadiness = missionReadiness();
    const QString flightId = _sessions.beginSession(_missionVehicle, _missionExecution, confirmedReadiness,
                                                   {}, _missionSnapshot);
    if (flightId.isEmpty()) {
        _setMissionState(QStringLiteral("failed"), tr("A flight session could not be created. No flight command was sent."));
        return;
    }
    _missionExecution.insert(QStringLiteral("flightId"), flightId);
    _setMissionState(QStringLiteral("setting_mode"), tr("Requesting mission mode; waiting for flight-controller telemetry."));
    if (!_missionStartInProgress() || !_missionVehicle) return;
    _missionVehicle->setFlightMode(_missionVehicle->missionFlightMode());
}

QStringList FlightTaskService::_startProblems(bool checkPermissions) const
{
    QStringList reasons = _localControlProblems();
    if (!_missionVehicle || _missionVehicle != _activeVehicle) {
        return {tr("The active aircraft changed or disconnected.")};
    }
    const auto link = _missionVehicle->vehicleLinkManager()->primaryLink().lock();
    if (!link || !link->isConnected() || _missionVehicle->vehicleLinkManager()->communicationLost()) {
        reasons.append(tr("Aircraft communication was lost during mission start."));
    }
    if (_vehicleSessionId != _requestedReadiness.value(QStringLiteral("vehicleSessionId")).toString()) {
        reasons.append(tr("The aircraft connection or route changed. Request a new confirmation."));
    }
    const QJsonObject snapshot = AIDiagnosticContextBuilder::buildPreflightSnapshot(_missionVehicle);
    QJsonObject mission = snapshot.value(QStringLiteral("mission")).toObject();
    QJsonObject requestedMission = _missionSnapshot.value(QStringLiteral("mission")).toObject();
    // Once arming has been requested, normal mission execution can advance the
    // current item before the next flight-state message. Keep the route bound.
    if (_armCommandSent && mission.value(QStringLiteral("currentIndex")).toInt(-1) >= 0 &&
        mission.value(QStringLiteral("currentIndex")).toInt(-1) < mission.value(QStringLiteral("itemCount")).toInt())
    {
        mission.remove(QStringLiteral("currentIndex"));
        requestedMission.remove(QStringLiteral("currentIndex"));
    }
    // Optional mission yaw uses NaN. Compare its persisted null representation, as the proposal hash does.
    if (QJsonDocument(mission).toJson(QJsonDocument::Compact) !=
        QJsonDocument(requestedMission).toJson(QJsonDocument::Compact))
    {
        reasons.append(tr("The mission route or current item changed during mission start."));
    }
    if (checkPermissions)
    {
        reasons.append(_nativePermissionProblems());
    }
    reasons.append(qgcApp()->missionPlanningService()->uploads()->executionProblems(_missionVehicle));
    MissionReturnService *return_service = qgcApp()->missionPlanningService()->returnService();
    reasons.append(return_service->executionProblems(_missionVehicle));
    reasons.append(return_service->bindingProblems(_missionVehicle, _missionExecution.value("returnSetting").toMap()));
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
                if (!_missionVehicle->healthAndArmingCheckReport()->canArm()) {
                    _interruptMissionStart(tr("The flight controller does not permit arming in mission mode."));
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
