#pragma once

#include <QtCore/QObject>
#include <QtCore/QList>
#include <QtCore/QPointer>
#include <QtCore/QTimer>
#include <QtCore/QElapsedTimer>
#include <QtCore/QJsonObject>

#include "PreflightCheckController.h"
#include "FlightSessionService.h"
#include "FlightLogAnalysisService.h"

/// Application-owned flight-controller readiness, mission proposals, and human-confirmed startup.
class FlightTaskService : public QObject
{
    Q_OBJECT
    Q_PROPERTY(PreflightCheckController *preflight READ preflight CONSTANT)
    Q_PROPERTY(QVariantMap missionReadiness READ missionReadiness NOTIFY missionReadinessChanged)
    Q_PROPERTY(bool canConfirmMission READ canConfirmMission NOTIFY missionReadinessChanged)
    Q_PROPERTY(QVariantMap missionExecution READ missionExecution NOTIFY missionExecutionChanged)
    Q_PROPERTY(FlightSessionService *sessions READ sessions CONSTANT)
    Q_PROPERTY(FlightLogAnalysisService *logAnalysis READ logAnalysis CONSTANT)

public:
    explicit FlightTaskService(QObject *parent = nullptr);
    PreflightCheckController *preflight() { return &_preflight; }
    QVariantMap missionReadiness() const;
    bool canConfirmMission() const { return missionReadiness().value(QStringLiteral("canConfirm")).toBool(); }
    QVariantMap missionExecution() const { return _missionExecution; }
    FlightSessionService *sessions() { return &_sessions; }
    FlightLogAnalysisService *logAnalysis() { return &_logAnalysis; }

    // Creates a proposal only. Aircraft commands require a separate local UI confirmation.
    QVariantMap prepareMissionExecution(Vehicle *expectedVehicle);
    Q_INVOKABLE void cancelMissionExecution(const QString &requestId);
    Q_INVOKABLE void confirmMissionExecution(const QString &requestId);

signals:
    void missionReadinessChanged();
    void missionExecutionChanged();

private:
    friend class FlightTaskServiceTest;
    friend class FlightSessionServiceTest;
    void _activeVehicleChanged(Vehicle *vehicle);
    void _notifyReadiness();
    QStringList _nativePermissionProblems() const;
    void _refreshMissionExecution();
    QStringList _confirmationProblems() const;
    QStringList _localControlProblems() const;
    void _setMissionState(const QString &state, const QString &text, const QStringList &reasons = {});
    bool _missionStartInProgress() const;
    QStringList _startProblems(bool checkPermissions) const;
    void _advanceMissionStart();
    void _interruptMissionStart(const QString &reason);

    // Legacy manual diagnostics remain independent of mission authorization.
    PreflightCheckController _preflight;
    FlightSessionService _sessions;
    FlightLogAnalysisService _logAnalysis;
    QPointer<Vehicle> _activeVehicle;
    QList<QMetaObject::Connection> _vehicleConnections;
    QString _vehicleSessionId;
    QTimer _missionTimer;
    QElapsedTimer _confirmationAge;
    QPointer<Vehicle> _missionVehicle;
    QVariantMap _missionExecution;
    QVariantMap _requestedReadiness;
    QJsonObject _missionSnapshot;
    int _confirmationTimeoutMs = 30000;
    QElapsedTimer _stepAge;
    QElapsedTimer _heartbeatAge;
    QElapsedTimer _flightStateAge;
    quint32 _missionCustomMode = 0;
    bool _heartbeatMissionMode = false;
    bool _heartbeatArmed = false;
    bool _inAirReported = false;
    bool _armCommandSent = false;
    bool _advancing = false;
    int _modeTimeoutMs = 4000;
    int _armTimeoutMs = 4000;
    int _takeoffTimeoutMs = 15000;
};
