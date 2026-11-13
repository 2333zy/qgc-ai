/**
 * @file FlightFollowupService.h
 * @brief Bounded, evidence-only explanations of events from one observed flight.
 * @author Codex
 * @date 2026-11-13
 * @ingroup AnalyzeView
 */
#pragma once

#include <QtCore/QElapsedTimer>
#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtCore/QTimer>
#include <QtCore/QVariantMap>

class AIDiagnosticController;
class FlightSessionService;
class Vehicle;

class FlightFollowupService : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QVariantMap current READ current NOTIFY changed)
    Q_PROPERTY(bool aiEnabled READ aiEnabled WRITE setAIEnabled NOTIFY changed)

   public:
    /**
     * @brief Subscribe to passive session events; no aircraft commands are sent.
     * @param sessions Application-owned session recorder, or nullptr for an inactive service.
     * @param parent Qt owner of this service.
     */
    explicit FlightFollowupService(FlightSessionService *sessions, QObject *parent = nullptr);
    /** @brief Return local events and completed model explanations, all bound to a flight ID. */
    QVariantMap current() const
    {
        return current_;
    }
    /** @brief Return whether automatic model explanations are enabled; local events are always retained. */
    bool aiEnabled() const
    {
        return is_ai_enabled_;
    }
    /**
     * @brief Pause/resume model explanations without affecting flight observation or aircraft state.
     * @param is_enabled Whether future event batches may be sent to the configured model.
     */
    void setAIEnabled(bool is_enabled);

   signals:
    void changed();

   private:
    friend class FlightFollowupServiceTest;
    void begin(Vehicle *vehicle, const QVariantMap &session);
    void observe(const QString &flight_id, const QVariantMap &event);
    void drain();
    void finishAnswer(const QString &answer);
    void failAnswer(const QString &error);
    void publish();
    bool isCurrentFlight() const;

    QPointer<FlightSessionService> sessions_;
    AIDiagnosticController *ai_ = nullptr;
    QVariantMap current_;
    QVariantList pending_;
    QVariantList inflight_events_;
    QTimer timer_;
    QElapsedTimer clock_;
    qint64 last_request_ms_ = -REQUEST_INTERVAL_MS;
    int request_count_ = 0;
    bool is_ai_enabled_ = true;
    // Limits apply to batches, not telemetry rate or aircraft safety thresholds.
    static constexpr int REQUEST_INTERVAL_MS = 15000;
    static constexpr int MAX_REQUESTS = 12;
    static constexpr int MAX_LOCAL_EVENTS = 160;
    static constexpr int MAX_PENDING_EVENTS = 24;
    static constexpr int MAX_BATCH_EVENTS = 8;
    static constexpr int MAX_ANSWER_CHARS = 4000;
};
