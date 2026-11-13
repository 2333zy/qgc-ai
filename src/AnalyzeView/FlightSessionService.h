/**
 * @file FlightSessionService.h
 * @brief Passive mission observations, bounded telemetry and persistent flight evidence.
 * @author Original contributors: see Git history; Codex (M6 event subscription)
 * @date 2026-11-13 (M6 event subscription)
 * @ingroup AnalyzeView
 */
#pragma once

#include <QtCore/QElapsedTimer>
#include <QtCore/QJsonObject>
#include <QtCore/QMap>
#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtCore/QThreadPool>
#include <QtCore/QTimer>
#include <QtCore/QVariantMap>

#include "FlightTelemetryRecorder.h"
#include "MAVLinkLib.h"

class Vehicle;

/// Passive, application-owned observations of a confirmed mission attempt.
/// Session metadata stays in memory; telemetry is bounded and tied to one flight.
class FlightSessionService : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QVariantMap currentSession READ currentSession NOTIFY sessionChanged)
    Q_PROPERTY(QVariantList history READ history NOTIFY sessionChanged)
    Q_PROPERTY(bool observing READ observing NOTIFY sessionChanged)
    Q_PROPERTY(QVariantMap latestReportSession READ latestReportSession NOTIFY reportChanged)

public:
    explicit FlightSessionService(QObject *parent = nullptr);
    ~FlightSessionService() override;

    QVariantMap currentSession() const { return _session; }
    QVariantList history() const { return _history; }
    bool observing() const { return _observing; }
    QVariantMap latestReportSession() const;

    QString beginSession(Vehicle *vehicle, const QVariantMap &request, const QVariantMap &readiness,
                         const QVariantMap &preflightReport, const QJsonObject &snapshot);
    void updateStartup(const QString &requestId, const QString &state, const QString &text, bool armCommandSent = false);
    static QString routeContentHash(const QJsonObject &mission);
    Q_INVOKABLE void endObservation(const QString &flightId);
    Q_INVOKABLE void retrySave(const QString &flightId);

signals:
    void sessionChanged();
    void sessionStarted(Vehicle *vehicle, const QVariantMap &session);
    void flightLanded(Vehicle *vehicle, const QVariantMap &session);
    void recordingSaved(const QString &flightId, const QString &path);
    void reportChanged();
    /** @brief Emit a passive event with its owning flight ID, even after the recording event cap is reached. */
    void eventObserved(const QString &flightId, const QVariantMap &event);

   private:
    friend class FlightTaskServiceTest;
    friend class FlightSessionServiceTest;
    friend class FlightFollowupService;
    friend class FlightFollowupServiceTest;
    void setFollowup(const QString &flightId, const QVariantMap &followup);
    void _bindVehicle(Vehicle *vehicle);
    void _detachVehicle();
    void _observeTelemetry(const mavlink_message_t &message);
    bool observeMonitoringTelemetry(const mavlink_message_t &message);
    void _evaluate();
    void _checkRoute();
    void _interrupt(const QString &reason, bool resetTelemetry = false);
    void _finishUnknown(const QString &reason);
    void _setState(const QString &state, const QString &text);
    void _event(const QString &type, const QString &text, const QVariantMap &data = {});
    void _publish();
    void _saveRecording();
    void _updateStorage(const QString &flightId, const QVariantMap &result);

    QVariantMap _session;
    QVariantMap _lastPublished;
    QVariantList _history;
    FlightTelemetryRecorder _telemetry;
    QThreadPool _saveThreadPool;
    QString _storageDirectory;
    QPointer<Vehicle> _vehicle;
    QList<QMetaObject::Connection> _connections;
    QTimer _timer;
    QElapsedTimer _clock;
    qint64 _heartbeatMs = -1;
    qint64 _landedMs = -1;
    qint64 _takeoffMs = -1;
    qint64 _onGroundMs = -1;
    qint64 _endCandidateMs = -1;
    int _landedState = MAV_LANDED_STATE_UNDEFINED;
    bool _armed = false;
    bool _everArmed = false;
    bool _observing = false;
    bool _linkLost = false;
    bool _routeChanged = false;
    bool _missionActiveObserved = false;
    quint32 _missionId = 0;
    quint64 _vehicleUid = 0;
    int _freshnessMs = 3000;
    int _landedStableMs = 3000;
    QMap<int, int> battery_states_;
    int gps_fix_ = -1;
};
