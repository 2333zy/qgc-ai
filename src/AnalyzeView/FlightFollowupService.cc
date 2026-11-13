/**
 * @file FlightFollowupService.cc
 * @brief Follow real flight events without sharing chat state or control authority.
 * @author Codex
 * @date 2026-11-13
 * @ingroup AnalyzeView
 */
#include "FlightFollowupService.h"

#include <QtCore/QDateTime>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonObject>

#include "AIDiagnosticController.h"
#include "FlightSessionService.h"
#include "QGCApplication.h"

FlightFollowupService::FlightFollowupService(FlightSessionService *sessions, QObject *parent)
    : QObject(parent), sessions_(sessions), ai_(new AIDiagnosticController(this))
{
    // Tests opt in explicitly so unrelated mission tests cannot call a configured external model.
    is_ai_enabled_ = !qgcApp()->runningUnitTests();
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, &FlightFollowupService::drain);
    connect(ai_, &AIDiagnosticController::answerReady, this, &FlightFollowupService::finishAnswer);
    connect(ai_, &AIDiagnosticController::answerFinalized, this, &FlightFollowupService::finishAnswer);
    connect(ai_, &AIDiagnosticController::requestFailed, this, &FlightFollowupService::failAnswer);
    connect(ai_, &AIDiagnosticController::configuredChanged, this, &FlightFollowupService::drain);
    if (sessions_)
    {
        connect(sessions_, &FlightSessionService::sessionStarted, this, &FlightFollowupService::begin);
        connect(sessions_, &FlightSessionService::eventObserved, this, &FlightFollowupService::observe);
    }
}

void FlightFollowupService::setAIEnabled(bool is_enabled)
{
    if (is_ai_enabled_ == is_enabled)
    {
        return;
    }
    is_ai_enabled_ = is_enabled;
    if (!is_enabled)
    {
        timer_.stop();
        current_.insert("omittedAIEvents", current_.value("omittedAIEvents").toInt() + inflight_events_.size());
        inflight_events_.clear();
        ai_->cancel();
    }
    if (current_.value("observing").toBool())
    {
        current_.insert("aiState", is_enabled ? "waiting_events" : "paused");
    }
    publish();
    if (is_enabled)
    {
        drain();
    }
}

void FlightFollowupService::begin(Vehicle *vehicle, const QVariantMap &session)
{
    if (!vehicle || session.value("flightId").toString().isEmpty())
    {
        return;
    }
    timer_.stop();
    current_.insert("observing", false);
    pending_.clear();
    inflight_events_.clear();
    ai_->cancel();
    request_count_ = 0;
    last_request_ms_ = -REQUEST_INTERVAL_MS;
    clock_.start();
    current_ = {{"format", "qgc-flight-followup"},
                {"flightId", session.value("flightId")},
                {"vehicleId", session.value("vehicleId")},
                {"monitoringTopics", session.value("monitoringTopics")},
                {"observing", true},
                {"aiState", "waiting_events"},
                {"events", QVariantList{}},
                {"explanations", QVariantList{}},
                {"omittedLocalEvents", 0},
                {"omittedAIEvents", 0},
                {"requestCount", 0},
                {"requestLimit", MAX_REQUESTS},
                {"requestIntervalMs", REQUEST_INTERVAL_MS},
                {"timeSemantics", "atUtc/offsetMs are QGC reception times, not ULog timestamps."},
                {"limitations", tr("实时跟进仅解释已收到的状态和告警；精确航线偏离、航向和姿态误差请看飞后 ULog。")}};
    if (!is_ai_enabled_)
    {
        current_.insert("aiState", "paused");
    }
    publish();
}

bool FlightFollowupService::isCurrentFlight() const
{
    return sessions_ && !current_.value("flightId").toString().isEmpty() &&
           current_.value("flightId") == sessions_->currentSession().value("flightId");
}

void FlightFollowupService::observe(const QString &flight_id, const QVariantMap &event)
{
    if (!isCurrentFlight() || flight_id != current_.value("flightId").toString() ||
        !current_.value("observing").toBool())
    {
        return;
    }
    const QString type = event.value("type").toString();
    const QStringList topics = current_.value("monitoringTopics").toStringList();
    if ((type == "gps_fix" && !topics.contains("gps")) || (type == "battery_state" && !topics.contains("battery")))
    {
        return;
    }
    const QStringList allowed{"takeoff",
                              "mode",
                              "mission_progress",
                              "mission_item_reached",
                              "mission_complete",
                              "observation_interrupted",
                              "observation_resumed",
                              "observation_ended",
                              "route_changed",
                              "route_id_changed",
                              "mission_sync",
                              "flight_alert",
                              "battery_state",
                              "gps_fix",
                              "armed",
                              "disarmed",
                              "landed_state"};
    if (!allowed.contains(type))
    {
        return;
    }
    QVariantList events = current_.value("events").toList();
    // Periodic duplicate warnings must not consume the model budget or hide new events.
    if (!events.isEmpty() && type != "observation_ended")
    {
        const QVariantMap previous = events.last().toMap();
        if (previous.value("type") == event.value("type") && previous.value("text") == event.value("text") &&
            previous.value("data") == event.value("data") &&
            event.value("offsetMs").toLongLong() - previous.value("offsetMs").toLongLong() < REQUEST_INTERVAL_MS)
        {
            return;
        }
    }
    events.append(event);
    if (events.size() > MAX_LOCAL_EVENTS)
    {
        events.removeFirst();
        current_.insert("omittedLocalEvents", current_.value("omittedLocalEvents").toInt() + 1);
    }
    current_.insert("events", events);
    if (type == "observation_ended")
    {
        // This direct signal runs before the recorder freezes its final on-disk snapshot.
        timer_.stop();
        current_.insert("omittedAIEvents",
                        current_.value("omittedAIEvents").toInt() + pending_.size() + inflight_events_.size() + 1);
        pending_.clear();
        inflight_events_.clear();
        current_.insert("observing", false);
        ai_->cancel();
        current_.insert("aiState", "ended");
        publish();
        return;
    }
    pending_.append(event);
    if (pending_.size() > MAX_PENDING_EVENTS)
    {
        pending_.removeFirst();
        current_.insert("omittedAIEvents", current_.value("omittedAIEvents").toInt() + 1);
    }
    publish();
    drain();
}

void FlightFollowupService::drain()
{
    if (!is_ai_enabled_ || !isCurrentFlight() || !current_.value("observing").toBool() || pending_.isEmpty() ||
        ai_->busy())
    {
        return;
    }
    if (request_count_ >= MAX_REQUESTS)
    {
        current_.insert("aiState", "limit_reached");
        publish();
        return;
    }
    const qint64 remaining_ms = REQUEST_INTERVAL_MS - (clock_.elapsed() - last_request_ms_);
    if (remaining_ms > 0)
    {
        timer_.start(static_cast<int>(remaining_ms));
        return;
    }
    if (!ai_->configured())
    {
        current_.insert("aiState", "unconfigured");
        publish();
        timer_.start(REQUEST_INTERVAL_MS);
        return;
    }
    while (!pending_.isEmpty() && inflight_events_.size() < MAX_BATCH_EVENTS)
    {
        inflight_events_.append(pending_.takeFirst());
    }
    const QVariantMap session = sessions_->currentSession();
    const QJsonObject evidence{
        {"format", "qgc-flight-event-evidence"},
        {"flightId", current_.value("flightId").toString()},
        {"vehicleId", current_.value("vehicleId").toInt()},
        {"monitoringTopics", QJsonArray::fromStringList(current_.value("monitoringTopics").toStringList())},
        {"events", QJsonArray::fromVariantList(inflight_events_)},
        {"timeSemantics", current_.value("timeSemantics").toString()},
        {"limitations", current_.value("limitations").toString()},
        {"routeReferenceValid", session.value("routeReferenceValid").toBool()},
        {"hadObservationGap", session.value("hadObservationGap").toBool()},
        {"telemetryAvailability", QJsonObject::fromVariantMap(session.value("telemetry").toMap())}};
    ++request_count_;
    last_request_ms_ = clock_.elapsed();
    current_.insert("requestCount", request_count_);
    current_.insert("aiState", "explaining");
    publish();
    ai_->explainFlightEvents(evidence);
}

void FlightFollowupService::finishAnswer(const QString &answer)
{
    if (!isCurrentFlight() || !current_.value("observing").toBool() || inflight_events_.isEmpty())
    {
        return;
    }
    QStringList event_ids;
    for (const QVariant &value : inflight_events_)
    {
        event_ids.append(value.toMap().value("eventId").toString());
    }
    QVariantList explanations = current_.value("explanations").toList();
    explanations.append(QVariantMap{{"flightId", current_.value("flightId")},
                                    {"eventIds", event_ids},
                                    {"atUtc", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
                                    {"text", answer.left(MAX_ANSWER_CHARS)},
                                    {"truncated", answer.size() > MAX_ANSWER_CHARS}});
    current_.insert("explanations", explanations);
    inflight_events_.clear();
    current_.insert("aiState", "waiting_events");
    current_.remove("error");
    publish();
    drain();
}

void FlightFollowupService::failAnswer(const QString &error)
{
    if (!isCurrentFlight() || !current_.value("observing").toBool() || inflight_events_.isEmpty())
    {
        return;
    }
    current_.insert("omittedAIEvents", current_.value("omittedAIEvents").toInt() + inflight_events_.size());
    inflight_events_.clear();
    current_.insert("aiState", "error");
    constexpr int MAX_ERROR_CHARS = 500;
    current_.insert("error", error.left(MAX_ERROR_CHARS));
    publish();
    drain();
}

void FlightFollowupService::publish()
{
    if (isCurrentFlight())
    {
        sessions_->setFollowup(current_.value("flightId").toString(), current_);
    }
    emit changed();
}
