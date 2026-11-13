/**
 * @file FlightReportBuilder.cc
 * @brief Build flight reports with observation limits and verified mission provenance.
 * @author Original contributors: see Git history; Codex (M4 provenance)
 * @date 2026-11-12 (M4 provenance)
 * @ingroup AnalyzeView
 */
#include "FlightReportBuilder.h"

#include <QtCore/QJsonArray>
#include <QtCore/QMap>
#include <QtCore/QStringList>

#include <algorithm>
#include <cmath>

namespace {
bool numeric(const QJsonObject &field, const QString &unit)
{
    return field.value("state") == "valid" && field.value("unit") == unit
        && field.value("value").isDouble() && std::isfinite(field.value("value").toDouble());
}

QJsonObject evidence(const QJsonObject &sample)
{
    return {{"sampleIndex", sample.value("sampleIndex")}, {"offsetMs", sample.value("offsetMs")},
            {"receivedAtUtc", sample.value("receivedAtUtc")}};
}

struct Coverage {
    QString key;
    QString label;
    int budgetMs = 0;
    int count = 0;
    int validCount = 0;
    qint64 coveredMs = 0;
    qint64 lastMs = 0;
    qint64 firstMs = -1;
    qint64 maximumGapMs = 0;
    QMap<QString, qint64> expires;

    void advance(qint64 at)
    {
        qint64 expiry = 0;
        for (qint64 value : expires) expiry = qMax(expiry, value);
        coveredMs += qMax<qint64>(0, qMin(at, expiry) - lastMs);
        maximumGapMs = qMax(maximumGapMs, at - lastMs);
        lastMs = at;
    }

    void add(qint64 at, bool valid, const QString &stream)
    {
        advance(at);
        if (firstMs < 0) firstMs = at;
        ++count;
        if (valid) ++validCount;
        expires[stream] = valid ? at + budgetMs : at;
    }

    QJsonObject finish(qint64 end) const
    {
        Coverage final = *this;
        final.advance(end);
        return {{"key", key}, {"label", label}, {"sampleCount", count}, {"validSampleCount", validCount},
                {"state", !count ? "missing" : !validCount ? "invalid" : "available"},
                {"freshnessBudgetMs", budgetMs}, {"coveredMs", final.coveredMs},
                {"coverageFraction", end > 0 ? QJsonValue(final.coveredMs / double(end)) : QJsonValue(QJsonValue::Null)},
                {"initialWaitMs", count ? QJsonValue(firstMs) : QJsonValue(QJsonValue::Null)},
                {"uncoveredAfterFirstSampleMs", count ? QJsonValue(qMax<qint64>(0, end - firstMs - final.coveredMs)) : QJsonValue(QJsonValue::Null)},
                {"maximumReceiveGapMs", count ? QJsonValue(final.maximumGapMs) : QJsonValue(QJsonValue::Null)},
                {"firstOffsetMs", count ? QJsonValue(firstMs) : QJsonValue(QJsonValue::Null)},
                {"lastOffsetMs", count ? QJsonValue(lastMs) : QJsonValue(QJsonValue::Null)}};
    }
};

struct Statistic {
    QString unit;
    Coverage coverage;
    int missing = 0;
    int invalid = 0;
    double first = 0;
    double last = 0;
    double minimum = 0;
    double maximum = 0;
    QJsonObject firstEvidence;
    QJsonObject lastEvidence;
    QJsonObject minimumEvidence;
    QJsonObject maximumEvidence;

    void add(const QJsonObject &field, const QJsonObject &sample)
    {
        const bool valid = numeric(field, unit);
        const bool firstValue = coverage.validCount == 0;
        coverage.add(sample.value("offsetMs").toInteger(), valid, QStringLiteral("BATTERY_STATUS"));
        if (!valid) {
            if (field.value("state") == "missing") ++missing;
            else ++invalid;
            return;
        }
        const double value = field.value("value").toDouble();
        const QJsonObject ref = evidence(sample);
        if (firstValue) { first = value; firstEvidence = ref; }
        if (firstValue || value < minimum) { minimum = value; minimumEvidence = ref; }
        if (firstValue || value > maximum) { maximum = value; maximumEvidence = ref; }
        last = value;
        lastEvidence = ref;
    }

    QJsonObject finish(qint64 end) const
    {
        const auto value = [this](double number) -> QJsonValue {
            return coverage.validCount ? QJsonValue(number) : QJsonValue(QJsonValue::Null);
        };
        QJsonObject result = coverage.finish(end);
        result.insert("unit", unit);
        result.insert("missingCount", missing);
        result.insert("invalidCount", invalid);
        result.insert("first", value(first));
        result.insert("last", value(last));
        result.insert("minimum", value(minimum));
        result.insert("maximum", value(maximum));
        result.insert("firstEvidence", firstEvidence);
        result.insert("lastEvidence", lastEvidence);
        result.insert("minimumEvidence", minimumEvidence);
        result.insert("maximumEvidence", maximumEvidence);
        result.insert("source", "BATTERY_STATUS");
        return result;
    }
};

struct Battery {
    int id = 0;
    int count = 0;
    Statistic remaining{"%", {"remaining", {}, 5000}};
    Statistic voltage{"V", {"voltage", {}, 5000}};
    Statistic current{"A", {"current", {}, 5000}};
    Statistic temperature{"degC", {"temperature", {}, 5000}};
};

QJsonObject duration(const QJsonObject &session, const QString &key)
{
    const QJsonValue value = session.value(key);
    const bool valid = value.isDouble() && std::isfinite(value.toDouble()) && value.toDouble() >= 0;
    return {{"value", valid ? QJsonValue(value.toDouble() / 1000.0) : QJsonValue(QJsonValue::Null)},
            {"unit", "s"}, {"state", valid ? "valid" : "missing"}, {"source", "session." + key}};
}
} // namespace

QJsonObject FlightReportBuilder::build(const QJsonObject &record)
{
    const QJsonObject session = record.value("session").toObject();
    const QString flightId = record.value("flightId").toString();
    if (record.value("format") != "qgc-flight-record" || record.value("schemaVersion").toInt() != 1
        || flightId.isEmpty() || session.value("flightId") != flightId
        || !session.value("observing").isBool() || session.value("observing").toBool()
        || session.value("observationEndedAtUtc").toString().isEmpty()) return {};

    // The span uses the monotonic session clock, never wall-clock subtraction.
    qint64 endMs = session.value("observationDurationMs").toInteger(-1);
    const QJsonArray timeline = session.value("events").toArray();
    if (endMs < 0) {
        for (const QJsonValue &entry : timeline) {
            const QJsonObject event = entry.toObject();
            if (event.value("type") == "observation_ended") endMs = event.value("offsetMs").toInteger(-1);
        }
    }
    if (endMs < 0) return {};

    QMap<QString, Coverage> groups{
        {"heartbeat", {"heartbeat", tr("Flight-controller heartbeat"), 3000}},
        {"landed_state", {"landed_state", tr("Air/ground state"), 3000}},
        {"position", {"position", tr("Position and velocity"), 2000}},
        {"attitude", {"attitude", tr("Attitude"), 1000}},
        {"gps", {"gps", tr("GPS"), 2000}},
    };
    QMap<int, Battery> batteries;
    QJsonArray messages;
    int messageCount = 0;
    int warningChunkCount = 0;
    int rejectedSamples = 0;
    qint64 previousMs = -1;
    const QJsonObject identity = session.value("vehicleIdentity").toObject();
    const QJsonArray samples = record.value("samples").toArray();
    for (qsizetype index = 0; index < samples.size(); ++index) {
        const QJsonObject sample = samples.at(index).toObject();
        const QJsonObject source = sample.value("source").toObject();
        const qint64 at = sample.value("offsetMs").toInteger(-1);
        if (sample.value("flightId") != flightId || sample.value("sampleIndex").toInteger(-1) != index
            || at < 0 || at < previousMs || at > endMs
            || (identity.value("systemId").toInt() > 0 && source.value("systemId") != identity.value("systemId"))
            || (identity.value("componentId").toInt() > 0 && source.value("componentId") != identity.value("componentId"))) {
            ++rejectedSamples;
            continue;
        }
        previousMs = at;
        const QString name = source.value("message").toString();
        const QJsonObject fields = sample.value("fields").toObject();
        const auto field = [&fields](const char *key, const char *unit) { return numeric(fields.value(key).toObject(), unit); };
        QString group;
        bool valid = false;
        if (name == "HEARTBEAT") {
            group = "heartbeat";
            valid = fields.value("armed").isBool();
        } else if (name == "EXTENDED_SYS_STATE") {
            group = "landed_state";
            valid = field("landedState", "MAV_LANDED_STATE");
        } else if (name == "GLOBAL_POSITION_INT") {
            group = "position";
            valid = field("latitude", "deg") && field("longitude", "deg")
                && field("altitudeAboveHome", "m") && field("groundSpeed", "m/s");
        } else if (name == "ATTITUDE" || name == "ATTITUDE_QUATERNION") {
            group = "attitude";
            valid = name == "ATTITUDE" ? field("roll", "deg") && field("pitch", "deg") && field("yaw", "deg")
                : field("w", "1") && field("x", "1") && field("y", "1") && field("z", "1");
        } else if (name == "GPS_RAW_INT") {
            group = "gps";
            valid = field("fixType", "GPS_FIX_TYPE");
        } else if (name == "BATTERY_STATUS" && field("batteryId", "1")) {
            const int id = fields.value("batteryId").toObject().value("value").toInt(-1);
            if (id < 0 || id > 255) { ++rejectedSamples; continue; }
            Battery &battery = batteries[id];
            battery.id = id;
            ++battery.count;
            battery.remaining.add(fields.value("remaining").toObject(), sample);
            battery.voltage.add(fields.value("voltage").toObject(), sample);
            battery.current.add(fields.value("current").toObject(), sample);
            battery.temperature.add(fields.value("temperature").toObject(), sample);
            group = "battery:" + QString::number(id);
            if (!groups.contains(group)) groups.insert(group, {group, tr("Battery %1").arg(id), 5000});
            valid = field("remaining", "%") && field("voltage", "V");
        } else if (name == "STATUSTEXT") {
            ++messageCount;
            const QJsonObject severity = fields.value("severity").toObject();
            if (numeric(severity, "MAV_SEVERITY") && severity.value("value").toInt() <= 4) ++warningChunkCount;
            QJsonObject message = evidence(sample);
            message.insert("severity", severity);
            message.insert("text", fields.value("text"));
            message.insert("chunked", fields.value("id").toObject().value("value").toInt() != 0);
            message.insert("messageId", fields.value("id"));
            message.insert("chunkSequence", fields.value("chunkSequence"));
            if (messages.size() == 200) messages.removeFirst();
            messages.append(message);
        }
        if (!group.isEmpty()) groups[group].add(at, valid, name);
    }
    if (batteries.isEmpty()) groups.insert("battery", {"battery", tr("Battery"), 5000});

    QJsonArray batteryResults;
    for (const Battery &battery : batteries) {
        const bool changeKnown = battery.remaining.coverage.validCount >= 2
            && battery.remaining.lastEvidence.value("offsetMs").toInteger() > battery.remaining.firstEvidence.value("offsetMs").toInteger();
        batteryResults.append(QJsonObject{{"batteryId", battery.id}, {"sampleCount", battery.count},
            {"remaining", battery.remaining.finish(endMs)}, {"voltage", battery.voltage.finish(endMs)},
            {"current", battery.current.finish(endMs)}, {"temperature", battery.temperature.finish(endMs)},
            {"observedRemainingDrop", QJsonObject{{"value", changeKnown ? QJsonValue(battery.remaining.first - battery.remaining.last) : QJsonValue(QJsonValue::Null)},
                {"unit", "percentage_points"}, {"state", changeKnown ? "valid" : "missing"}, {"source", "BATTERY_STATUS.remaining"},
                {"firstEvidence", battery.remaining.firstEvidence}, {"lastEvidence", battery.remaining.lastEvidence}}}});
    }

    const QJsonObject telemetry = session.value("telemetry").toObject();
    const bool gap = session.value("hadObservationGap").toBool();
    const bool truncated = telemetry.value("truncated").toBool() || session.value("eventsTruncated").toBool();
    bool partialData = endMs == 0 || gap || truncated || rejectedSamples > 0 || telemetry.value("droppedCount").toInt() > 0;
    qint64 initialWaitLimitMs = endMs;
    bool takeoffTimeKnown = false;
    for (const QJsonValue &entry : timeline) {
        const QJsonObject event = entry.toObject();
        const qint64 at = event.value("offsetMs").toInteger(-1);
        if (event.value("type") == "takeoff" && at >= 0 && at <= endMs) {
            initialWaitLimitMs = qMin(initialWaitLimitMs, at);
            takeoffTimeKnown = true;
        }
    }
    // Without monotonic takeoff evidence, do not excuse a potentially airborne gap.
    if (session.value("takeoffConfirmed").toBool() && !takeoffTimeKnown) initialWaitLimitMs = 0;
    QJsonArray coverage;
    QStringList missingGroups;
    for (const Coverage &group : groups) {
        QJsonObject quality = group.finish(endMs);
        const qint64 initialWaitBudgetMs = qMin<qint64>(group.budgetMs, initialWaitLimitMs);
        quality.insert("initialWaitBudgetMs", initialWaitBudgetMs);
        coverage.append(quality);
        if (!group.validCount) missingGroups.append(group.label);
        // Preserve actual coverage from time zero. Only the initial wait for a
        // source's first packet may be tolerated; every later gap still counts.
        if (!group.validCount || group.firstMs > initialWaitBudgetMs
            || quality.value("uncoveredAfterFirstSampleMs").toInteger() > 0) partialData = true;
    }
    const QString outcome = session.value("outcome").toString("unknown");
    const bool landed = outcome == "landed_completed" || outcome == "landed_completion_unknown";
    const bool completed = session.value("missionCompletion") == "confirmed";
    QString conclusion;
    if (landed) conclusion = completed ? tr("Landed and disarmed; mission completion was confirmed.")
                                      : tr("Landed and disarmed; mission completion remains unconfirmed.");
    else if (outcome == "not_flown") conclusion = tr("The start attempt ended on the ground; takeoff was not observed.");
    else if (outcome == "takeoff_unconfirmed") conclusion = tr("On-ground and disarmed states were observed; whether takeoff occurred remains unconfirmed.");
    else conclusion = tr("Observation ended with an unknown flight outcome; landing cannot be inferred.");

    QJsonObject frozenSession = session;
    frozenSession.insert("observationDurationMs", endMs);
    // A gap prevents a wall-clock span from being presented as measured airborne time.
    if (gap || !landed) frozenSession.remove("flightDurationMs");
    const QJsonObject quality{{"state", partialData ? "partial" : "available"}, {"hadObservationGap", gap},
        {"samplesTruncated", telemetry.value("truncated").toBool()}, {"droppedSampleCount", telemetry.value("droppedCount").toInt()},
        {"eventsTruncated", session.value("eventsTruncated").toBool()}, {"rejectedSampleCount", rejectedSamples},
        {"storedSampleCount", samples.size()}, {"sources", coverage}, {"missingGroups", QJsonArray::fromStringList(missingGroups)},
        {"availabilitySemantics", tr("Initial receipt waits are allowed only within each source's freshness budget and before confirmed takeoff. Later gaps, invalid data and missing sources remain partial.")},
        {"coverageSemantics", tr("Coverage is the portion of observation time with numerically valid received fields inside the stated freshness budget. It does not establish GPS quality or aircraft health.")}};
    return {{"schemaVersion", 1},
            {"format", "qgc-flight-report"},
            {"analysisVersion", "s3-basic-2"},
            {"revision", 1},
            {"source", "qgc_telemetry"},
            {"flightId", flightId},
            {"vehicleIdentity", identity},
            {"requestId", session.value("requestId")},
            {"checkId", session.value("checkId")},
            {"missionUpload", session.value("missionUpload")},
            {"returnSetting", session.value("returnSetting")},
            {"monitoringTopics", session.value("monitoringTopics")},
            {"followup", session.value("followup")},
            {"routeContentHash", session.value("routeContentHash")},
            {"profile", session.value("profile")},
            {"outcome", outcome},
            {"takeoffConfirmed", session.value("takeoffConfirmed").toBool()},
            {"landingConfirmed", landed},
            {"missionCompletion", completed ? "confirmed" : "unknown"},
            {"startupState", session.value("startupState")},
            {"startupStatusText", session.value("startupStatusText")},
            {"status", landed || outcome == "not_flown" ? "ended" : "partial"},
            {"conclusionText", conclusion},
            {"timeRange", QJsonObject{{"createdAtUtc", session.value("createdAtUtc")},
                                      {"takeoffConfirmedAtUtc", session.value("takeoffConfirmedAtUtc")},
                                      {"landedObservedAtUtc", session.value("landedObservedAtUtc")},
                                      {"observationEndedAtUtc", session.value("observationEndedAtUtc")},
                                      {"endOffsetMs", endMs}}},
            {"metrics", QJsonObject{{"observationDuration", duration(frozenSession, "observationDurationMs")},
                                    {"flightDuration", duration(frozenSession, "flightDurationMs")},
                                    {"observedFlightSpan", duration(frozenSession, "observedFlightSpanMs")}}},
            {"batteries", batteryResults},
            {"events", timeline},
            {"flightControllerMessages", messages},
            {"flightControllerMessageCount", messageCount},
            {"warningMessageChunkCount", warningChunkCount},
            {"messagesTruncated", messageCount > messages.size()},
            {"dataQuality", quality},
            {"scopeText",
             tr("This basic report summarizes received telemetry and flight-controller messages. Route deviation, "
                "attitude tracking and anomaly rules have not been evaluated; no messages does not mean no faults.")}};
}
