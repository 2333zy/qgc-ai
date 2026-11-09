#pragma once

#include <QtCore/QObject>
#include <QtCore/QList>
#include <QtCore/QPointer>
#include <QtCore/QTimer>

#include "PreflightCheckController.h"

/// Application-owned task preparation. QML pages only observe this service.
class FlightTaskService : public QObject
{
    Q_OBJECT
    Q_PROPERTY(PreflightCheckController *preflight READ preflight CONSTANT)
    Q_PROPERTY(QVariantMap missionReadiness READ missionReadiness NOTIFY missionReadinessChanged)
    Q_PROPERTY(bool canConfirmMission READ canConfirmMission NOTIFY missionReadinessChanged)

public:
    explicit FlightTaskService(QObject *parent = nullptr);
    PreflightCheckController *preflight() { return &_preflight; }
    QVariantMap missionReadiness() const { return _preflight.missionReadiness(); }
    bool canConfirmMission() const { return _preflight.canConfirmMission(); }

signals:
    void missionReadinessChanged();

private:
    void _activeVehicleChanged(Vehicle *vehicle);
    void _scheduleAutomaticCheck();
    void _runAutomaticCheck();

    PreflightCheckController _preflight;
    QPointer<Vehicle> _activeVehicle;
    QList<QMetaObject::Connection> _vehicleConnections;
    QTimer _automaticCheckTimer;
};
