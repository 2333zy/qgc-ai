#include "PreflightCheckController.h"

#include "AIDiagnosticContextBuilder.h"
#include "MissionManager.h"
#include "MultiVehicleManager.h"
#include "Vehicle.h"
#include "VehicleLinkManager.h"

#include <QtCore/QDateTime>
#include <QtCore/QUuid>

#include <cmath>
#include <utility>

PreflightCheckController::PreflightCheckController(QObject *parent)
    : QObject(parent)
{
    _timer.setInterval(250);
    connect(&_timer, &QTimer::timeout, this, &PreflightCheckController::_sample);
    connect(MultiVehicleManager::instance(), &MultiVehicleManager::activeVehicleChanged,
            this, &PreflightCheckController::_bindVehicle);
    _bindVehicle(MultiVehicleManager::instance()->activeVehicle());
}

bool PreflightCheckController::canCheck() const
{
    if (!_vehicle || !_vehicle->px4Firmware() || _vehicle->armed() || _vehicle->flying()) return false;
    const auto link = _vehicle->vehicleLinkManager()->primaryLink().lock();
    return link && link->isConnected() && !_vehicle->vehicleLinkManager()->communicationLost();
}

void PreflightCheckController::setMinimumBatteryPercent(double percent)
{
    if (_busy || !std::isfinite(percent) || percent < 1 || percent > 100 || percent == _profile.minimumBatteryPercent) return;
    _profile.minimumBatteryPercent = percent;
    _invalidate(tr("The trial threshold changed. Run the check again."));
    emit profileChanged();
}

void PreflightCheckController::_bindVehicle(Vehicle *vehicle)
{
    cancel();
    for (const auto &connection : std::as_const(_vehicleConnections)) disconnect(connection);
    _vehicleConnections.clear();
    _vehicle = vehicle;
    ++_connectionGeneration;
    _sessionId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    _invalidate(tr("The aircraft changed or disconnected. The previous result is a historical record."));
    if (vehicle) {
        _vehicleConnections.append(connect(vehicle->vehicleLinkManager(), &VehicleLinkManager::primaryLinkChanged, this, [this] {
            if (!canCheck()) _connectionChanged();
            emit canCheckChanged();
        }));
        _vehicleConnections.append(connect(vehicle->vehicleLinkManager(), &VehicleLinkManager::linkStatusesChanged,
                                            this, &PreflightCheckController::canCheckChanged));
        _vehicleConnections.append(connect(vehicle->vehicleLinkManager(), &VehicleLinkManager::communicationLostChanged,
                                            this, [this](bool lost) {
            if (lost) _connectionChanged();
            emit canCheckChanged();
        }));
        _vehicleConnections.append(connect(vehicle->vehicleLinkManager(), &VehicleLinkManager::allLinksRemoved,
                                            this, &PreflightCheckController::_connectionChanged));
        const auto stateChanged = [this] {
            if (_busy && !canCheck()) cancel();
            _invalidate(tr("The aircraft's flight state or mode changed. Run the check again."));
            emit canCheckChanged();
        };
        _vehicleConnections.append(connect(vehicle, &Vehicle::armedChanged, this, stateChanged));
        _vehicleConnections.append(connect(vehicle, &Vehicle::flyingChanged, this, stateChanged));
        _vehicleConnections.append(connect(vehicle, &Vehicle::flightModeChanged, this, stateChanged));
        _vehicleConnections.append(connect(vehicle, &Vehicle::homePositionChanged, this, [this] {
            _invalidate(tr("The Home point changed. Run the check again."));
        }));
        _vehicleConnections.append(connect(vehicle->missionManager(), &MissionManager::inProgressChanged, this, [this](bool inProgress) {
            if (inProgress) _invalidate(tr("The mission route changed or started synchronizing. Run the check again."));
        }));
        _vehicleConnections.append(connect(vehicle, &QObject::destroyed, this, [this] { _bindVehicle(nullptr); }));
    }
    if (_report.isEmpty()) _setStatus(canCheck() ? tr("Ready for local preflight checks.") : tr("Connect a disarmed PX4 aircraft to run local checks."));
    emit canCheckChanged();
}

void PreflightCheckController::_connectionChanged()
{
    ++_connectionGeneration;
    _sessionId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    cancel();
    _invalidate(tr("The connection was interrupted. Run a new check after reconnecting."));
    emit canCheckChanged();
}

void PreflightCheckController::startCheck()
{
    if (_busy) return;
    _invalidate(QString());
    _runProfile = _profile;
    _runGeneration = _connectionGeneration;
    _checkId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    _startedAtUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    _wait.start();
    _setBusy(true);
    _setStatus(tr("Collecting preflight evidence (up to 10 seconds)..."));
    _timer.start();
    _sample();
}

void PreflightCheckController::cancel()
{
    if (!_busy) return;
    _timer.stop();
    _setBusy(false);
    _setStatus(tr("The local check was cancelled. No new report was created."));
}

QJsonObject PreflightCheckController::_capture() const
{
    return AIDiagnosticContextBuilder::buildPreflightSnapshot(_vehicle);
}

QJsonArray PreflightCheckController::_verdicts(const QJsonObject &report)
{
    QJsonArray verdicts;
    for (const QJsonValue &value : report.value(QStringLiteral("items")).toArray()) {
        const QJsonObject check = value.toObject();
        verdicts.append(QJsonObject{{QStringLiteral("id"), check.value(QStringLiteral("id"))},
            {QStringLiteral("status"), check.value(QStringLiteral("status"))},
            {QStringLiteral("blockingReasons"), check.value(QStringLiteral("blockingReasons"))},
            {QStringLiteral("missingEvidence"), check.value(QStringLiteral("missingEvidence"))},
            {QStringLiteral("warnings"), check.value(QStringLiteral("warnings"))}});
    }
    return verdicts;
}

void PreflightCheckController::_sample()
{
    if (_busy) {
        if (_runGeneration != _connectionGeneration) {
            cancel();
            return;
        }
        QJsonObject result = PreflightCheckEngine::evaluate(_capture(), _runProfile);
        const QJsonObject summary = result.value(QStringLiteral("summary")).toObject();
        const bool complete = summary.value(QStringLiteral("incompleteCount")).toInt() == 0
            && summary.value(QStringLiteral("missingEvidenceCount")).toInt() == 0;
        const bool timedOut = !complete && _wait.elapsed() >= _dataWaitTimeoutMs;
        if (complete || timedOut || !canCheck()) _finish(result, timedOut);
    } else if (_resultCurrent) {
        const QJsonObject now = PreflightCheckEngine::evaluate(_capture(), _profile);
        if (!canCheck() || _verdicts(now) != _verdicts(_report)) {
            _invalidate(tr("The aircraft state or evidence validity changed. The saved values are historical; run the check again."));
        }
    }
}

void PreflightCheckController::_finish(QJsonObject result, bool timedOut)
{
    result.insert(QStringLiteral("checkId"), _checkId);
    result.insert(QStringLiteral("vehicleSessionId"), _sessionId);
    result.insert(QStringLiteral("startedAtUtc"), _startedAtUtc);
    result.insert(QStringLiteral("collectionTimedOut"), timedOut);
    result.insert(QStringLiteral("collectionWaitMs"), _wait.elapsed());
    _report = result;
    _history.append(result);
    if (_history.size() > 20) _history.removeAt(0);
    _resultCurrent = canCheck();
    _setBusy(false);
    if (_resultCurrent) _timer.start();
    else _timer.stop();
    _setStatus(timedOut ? tr("Collection timed out. Missing evidence is listed as incomplete.")
                       : tr("Local checks finished. The report contains values observed at the check time."));
    emit reportChanged();
    emit resultCurrentChanged();
}

void PreflightCheckController::_invalidate(const QString &reason)
{
    if (_resultCurrent) {
        _resultCurrent = false;
        emit resultCurrentChanged();
    }
    if (!_busy) _timer.stop();
    if (!reason.isEmpty() && !_report.isEmpty()) _setStatus(reason);
}

void PreflightCheckController::_setBusy(bool busy)
{
    if (_busy == busy) return;
    _busy = busy;
    emit busyChanged();
}

void PreflightCheckController::_setStatus(const QString &status)
{
    if (_statusText == status) return;
    _statusText = status;
    emit statusTextChanged();
}
