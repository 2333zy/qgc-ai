#pragma once

#include <QtCore/QObject>
#include <QtCore/QList>
#include <QtCore/QPointer>
#include <QtCore/QTimer>
#include <QtCore/QElapsedTimer>
#include <QtCore/QJsonObject>

#include "PreflightCheckController.h"

/// Application-owned task preparation. QML pages only observe this service.
class FlightTaskService : public QObject
{
    Q_OBJECT
    Q_PROPERTY(PreflightCheckController *preflight READ preflight CONSTANT)
    Q_PROPERTY(QVariantMap missionReadiness READ missionReadiness NOTIFY missionReadinessChanged)
    Q_PROPERTY(bool canConfirmMission READ canConfirmMission NOTIFY missionReadinessChanged)
    Q_PROPERTY(QVariantMap missionExecution READ missionExecution NOTIFY missionExecutionChanged)

public:
    explicit FlightTaskService(QObject *parent = nullptr);
    PreflightCheckController *preflight() { return &_preflight; }
    QVariantMap missionReadiness() const { return _preflight.missionReadiness(); }
    bool canConfirmMission() const { return _preflight.canConfirmMission(); }
    QVariantMap missionExecution() const { return _missionExecution; }

    // Creates a proposal only. Aircraft commands require a separate local UI confirmation.
    QVariantMap prepareMissionExecution(Vehicle *expectedVehicle);
    Q_INVOKABLE void cancelMissionExecution(const QString &requestId);

signals:
    void missionReadinessChanged();
    void missionExecutionChanged();

private:
    friend class FlightTaskServiceTest;
    void _activeVehicleChanged(Vehicle *vehicle);
    void _scheduleAutomaticCheck();
    void _runAutomaticCheck();
    void _refreshMissionExecution();
    QStringList _confirmationProblems() const;
    void _setMissionState(const QString &state, const QString &text, const QStringList &reasons = {});

    PreflightCheckController _preflight;
    QPointer<Vehicle> _activeVehicle;
    QList<QMetaObject::Connection> _vehicleConnections;
    QTimer _automaticCheckTimer;
    QTimer _missionTimer;
    QElapsedTimer _confirmationAge;
    QPointer<Vehicle> _missionVehicle;
    QVariantMap _missionExecution;
    QVariantMap _requestedReadiness;
    QJsonObject _missionSnapshot;
    int _confirmationTimeoutMs = 30000;
};
