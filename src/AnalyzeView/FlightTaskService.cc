#include "FlightTaskService.h"

#include "MissionManager.h"
#include "MultiVehicleManager.h"
#include "ParameterManager.h"
#include "Vehicle.h"

#include <utility>

FlightTaskService::FlightTaskService(QObject *parent)
    : QObject(parent)
    , _preflight(this)
{
    connect(&_preflight, &PreflightCheckController::missionReadinessChanged, this, &FlightTaskService::missionReadinessChanged);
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
