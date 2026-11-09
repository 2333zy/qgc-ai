#include "FlightTaskService.h"

#include "AIDiagnosticContextBuilder.h"
#include "MissionManager.h"
#include "MultiVehicleManager.h"
#include "ParameterManager.h"
#include "Vehicle.h"

#include <QtCore/QDateTime>
#include <QtCore/QJsonArray>
#include <QtCore/QUuid>

#include <utility>

FlightTaskService::FlightTaskService(QObject *parent)
    : QObject(parent)
    , _preflight(this)
{
    connect(&_preflight, &PreflightCheckController::missionReadinessChanged, this, &FlightTaskService::missionReadinessChanged);
    connect(&_preflight, &PreflightCheckController::missionReadinessChanged, this, &FlightTaskService::_refreshMissionExecution);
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
        || _preflight.busy() || !_preflight.canCheck()) return;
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
    if (_missionExecution.value(QStringLiteral("state")).toString() == QStringLiteral("awaiting_confirmation")) return _missionExecution;

    _missionVehicle = expectedVehicle;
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
    QStringList reasons;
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
    if (mission.value(QStringLiteral("currentIndex")).toInt(-1) != 0 || items.isEmpty()
        || items.first().toObject().value(QStringLiteral("command")).toInt(-1) != MAV_CMD_NAV_TAKEOFF) {
        reasons.append(tr("This trial requires mission item 0 to be the current item and an explicit takeoff action. Upload and verify a new ordinary mission."));
    }
    reasons.removeDuplicates();
    reasons.removeAll(QString());
    return reasons;
}

void FlightTaskService::_refreshMissionExecution()
{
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
    if (state != QStringLiteral("awaiting_confirmation")) _missionTimer.stop();
    emit missionExecutionChanged();
}
