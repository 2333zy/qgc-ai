/**
 * @file FlightTaskService.h
 * @brief Application-owned mission proposals and human-authorized flight startup.
 * @author Codex
 * @date 2026-11-11
 * @ingroup AnalyzeView
 */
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
#include "FlightFollowupService.h"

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
    Q_PROPERTY(QStringList monitoringTopics READ monitoringTopics NOTIFY monitoringTopicsChanged)
    Q_PROPERTY(FlightFollowupService *followup READ followup CONSTANT)

   public:
    explicit FlightTaskService(QObject *parent = nullptr);
    PreflightCheckController *preflight() { return &_preflight; }
    QVariantMap missionReadiness() const;
    bool canConfirmMission() const { return missionReadiness().value(QStringLiteral("canConfirm")).toBool(); }
    QVariantMap missionExecution() const { return _missionExecution; }
    FlightSessionService *sessions() { return &_sessions; }
    FlightLogAnalysisService *logAnalysis() { return &_logAnalysis; }

    /** @brief Return the visible monitoring preferences for a pending or future flight. */
    QStringList monitoringTopics() const
    {
        return monitoring_topics_;
    }
    /** @brief Return the passive follow-up service for the observed flight. */
    FlightFollowupService *followup()
    {
        return &followup_;
    }
    /**
     * @brief Set observation topics without granting any aircraft control permission.
     * @param topics Unique entries from battery, gps, route and attitude; an empty list disables topic focus.
     * @return Validation result and whether the pending proposal was updated. Active sessions stay frozen.
     */
    Q_INVOKABLE QVariantMap setFlightMonitoring(const QStringList &topics);

    /**
     * @brief Bind uploaded mission facts to a proposal without sending flight commands.
     * @param expectedVehicle Aircraft that must still be the active vehicle.
     * @param should_wait_for_explanation Keep confirmation unavailable until the explanation finishes.
     * @return Proposal state, route facts and native permission; repeated proposals keep their deadline.
     */
    QVariantMap prepareMissionExecution(Vehicle *expectedVehicle, bool should_wait_for_explanation = false);
    /**
     * @brief Publish a reviewed proposal only after its explanation and current local checks succeed.
     * @param requestId Identifier of the proposal whose explanation has finished.
     * @return Current proposal state; a cancelled or invalidated proposal cannot become confirmable again.
     */
    QVariantMap completeMissionExplanation(const QString &requestId);
    /**
     * @brief Cancel an explanation or awaiting proposal without affecting commands already sent.
     * @param requestId Exact identifier of the current proposal.
     */
    Q_INVOKABLE void cancelMissionExecution(const QString &requestId);
    /**
     * @brief Consume a human button authorization and revalidate before requesting mission startup.
     * @param requestId Exact identifier of the current awaiting proposal; never supplied by a model tool.
     */
    Q_INVOKABLE void confirmMissionExecution(const QString &requestId);

signals:
    void missionReadinessChanged();
    void missionExecutionChanged();
    void monitoringTopicsChanged();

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
    FlightFollowupService followup_;
    QPointer<Vehicle> _activeVehicle;
    QList<QMetaObject::Connection> _vehicleConnections;
    QString _vehicleSessionId;
    QTimer _missionTimer;
    QElapsedTimer _confirmationAge;
    QPointer<Vehicle> _missionVehicle;
    QVariantMap _missionExecution;
    QStringList monitoring_topics_{"battery", "gps", "route", "attitude"};
    QVariantMap _requestedReadiness;
    QJsonObject _missionSnapshot;
    // Human review starts after the explanation; repeated proposals never renew its deadline.
    static constexpr int DEFAULT_CONFIRMATION_TIMEOUT_MS = 120000;
    int _confirmationTimeoutMs = DEFAULT_CONFIRMATION_TIMEOUT_MS;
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
