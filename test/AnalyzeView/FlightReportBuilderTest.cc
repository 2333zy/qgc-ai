#include "FlightReportBuilderTest.h"
#include "FlightReportBuilder.h"
#include "FlightTelemetryRecorder.h"

#include <QtCore/QJsonArray>
#include <QtTest/QTest>

#include <algorithm>

namespace {
QJsonObject recording(const QJsonArray &samples = {}, qint64 endMs = 10000)
{
    return {{"schemaVersion", 1}, {"format", "qgc-flight-record"}, {"flightId", "test-flight"}, {"samples", samples},
        {"session", QJsonObject{{"flightId", "test-flight"}, {"observing", false}, {"outcome", "landed_completion_unknown"},
            {"vehicleIdentity", QJsonObject{{"systemId", 1}, {"componentId", 1}}},
            {"createdAtUtc", "2026-11-10T01:00:00.000Z"}, {"observationEndedAtUtc", "2026-11-10T01:00:10.000Z"},
            {"observationDurationMs", endMs}, {"flightDurationMs", 8000}, {"observedFlightSpanMs", 8000}, {"takeoffConfirmed", true},
            {"events", QJsonArray{QJsonObject{{"type", "observation_ended"}, {"offsetMs", endMs}}}}}}};
}

void battery(FlightTelemetryRecorder &recorder, qint64 at, int id, int remaining, int voltageMv, int current = 1200)
{
    mavlink_battery_status_t value{};
    value.id = id;
    value.battery_remaining = remaining;
    value.temperature = INT16_MAX;
    value.current_battery = current;
    value.current_consumed = -1;
    std::fill(std::begin(value.voltages), std::end(value.voltages), UINT16_MAX);
    value.voltages[0] = voltageMv;
    mavlink_message_t message{};
    mavlink_msg_battery_status_encode(1, 1, &message, &value);
    recorder.record(message, QStringLiteral("2026-11-10T01:00:00.000Z"), at);
}

QJsonObject coverage(const QJsonObject &report, const QString &key)
{
    for (const QJsonValue &value : report.value("dataQuality").toObject().value("sources").toArray()) {
        if (value.toObject().value("key") == key) return value.toObject();
    }
    return {};
}

void telemetry(FlightTelemetryRecorder &recorder, qint64 at)
{
    mavlink_message_t message{};
    const auto record = [&] { recorder.record(message, {}, at); };
    mavlink_heartbeat_t heartbeat{};
    mavlink_msg_heartbeat_encode(1, 1, &message, &heartbeat);
    record();
    mavlink_extended_sys_state_t state{};
    state.landed_state = MAV_LANDED_STATE_IN_AIR;
    mavlink_msg_extended_sys_state_encode(1, 1, &message, &state);
    record();
    mavlink_global_position_int_t position{};
    position.lat = 473970000;
    position.lon = 85455000;
    position.alt = 488000;
    mavlink_msg_global_position_int_encode(1, 1, &message, &position);
    record();
    mavlink_attitude_t attitude{};
    mavlink_msg_attitude_encode(1, 1, &message, &attitude);
    record();
    mavlink_gps_raw_int_t gps{};
    gps.fix_type = GPS_FIX_TYPE_3D_FIX;
    mavlink_msg_gps_raw_int_encode(1, 1, &message, &gps);
    record();
    battery(recorder, at, 0, 90, 16000, -1); // Optional current and temperature remain unknown.
}

QJsonObject completeRecording(qint64 initialWaitMs = 190, qint64 takeoffMs = 1000)
{
    FlightTelemetryRecorder recorder;
    recorder.start("test-flight");
    for (qint64 at = initialWaitMs; at <= 10000; at += 500) telemetry(recorder, at);
    QJsonObject input = recording(recorder.samples());
    if (takeoffMs >= 0) {
        QJsonObject session = input.value("session").toObject();
        QJsonArray events = session.value("events").toArray();
        events.prepend(QJsonObject{{"type", "takeoff"}, {"offsetMs", takeoffMs}});
        session.insert("events", events);
        input.insert("session", session);
    }
    return input;
}
} // namespace

void FlightReportBuilderTest::_batteryStatisticsAndEvidence()
{
    FlightTelemetryRecorder recorder;
    recorder.start("test-flight");
    battery(recorder, 1000, 0, 90, 16000);
    battery(recorder, 2000, 7, 50, 22000);
    battery(recorder, 4000, 0, 85, 14500);
    battery(recorder, 6000, 7, 45, 21000);
    battery(recorder, 9000, 0, 0, 15000, 0); // Valid zero must remain zero.
    const QJsonObject input = recording(recorder.samples());
    const QJsonObject report = FlightReportBuilder::build(input);
    QCOMPARE(FlightReportBuilder::build(input), report); // No generation-time randomness or external state.
    const QJsonArray batteries = report.value("batteries").toArray();
    QCOMPARE(batteries.size(), 2);
    const QJsonObject first = batteries[0].toObject();
    QCOMPARE(first.value("batteryId").toInt(), 0);
    const QJsonObject percent = first.value("remaining").toObject();
    QCOMPARE(percent.value("first").toInt(), 90);
    QCOMPARE(percent.value("last").toInt(), 0);
    QCOMPARE(percent.value("validSampleCount").toInt(), 3);
    QCOMPARE(percent.value("firstEvidence").toObject().value("sampleIndex").toInt(), 0);
    QCOMPARE(percent.value("lastEvidence").toObject().value("sampleIndex").toInt(), 4);
    QCOMPARE(first.value("voltage").toObject().value("minimum").toDouble(), 14.5);
    QCOMPARE(first.value("voltage").toObject().value("minimumEvidence").toObject().value("sampleIndex").toInt(), 2);
    QCOMPARE(first.value("observedRemainingDrop").toObject().value("value").toInt(), 90);
    QCOMPARE(first.value("current").toObject().value("minimum").toDouble(), 0.0);
    QCOMPARE(batteries[1].toObject().value("remaining").toObject().value("last").toInt(), 45);
    QCOMPARE(coverage(report, "battery:0").value("coveredMs").toInteger(), 9000);
    QCOMPARE(coverage(report, "battery:7").value("coveredMs").toInteger(), 8000);
}

void FlightReportBuilderTest::_unknownValuesAndSingleSample()
{
    FlightTelemetryRecorder recorder;
    recorder.start("test-flight");
    battery(recorder, 0, 0, 80, 16000);
    battery(recorder, 1000, 0, -1, UINT16_MAX, -1);
    battery(recorder, 2000, 0, 110, 0);
    battery(recorder, 3000, 9, 60, 24000);
    const QJsonObject report = FlightReportBuilder::build(recording(recorder.samples()));
    const QJsonObject first = report.value("batteries").toArray()[0].toObject();
    QCOMPARE(first.value("remaining").toObject().value("validSampleCount").toInt(), 1);
    QCOMPARE(first.value("remaining").toObject().value("missingCount").toInt(), 1);
    QCOMPARE(first.value("remaining").toObject().value("invalidCount").toInt(), 1);
    QVERIFY(first.value("observedRemainingDrop").toObject().value("value").isNull());
    QVERIFY(first.value("temperature").toObject().value("maximum").isNull());
    QCOMPARE(coverage(report, "battery:0").value("coveredMs").toInteger(), 1000); // Invalid updates end coverage.
    QVERIFY(report.value("batteries").toArray()[1].toObject().value("observedRemainingDrop").toObject().value("value").isNull());
    const QJsonObject empty = FlightReportBuilder::build(recording());
    QVERIFY(empty.value("batteries").toArray().isEmpty());
    QCOMPARE(coverage(empty, "position").value("state").toString(), QStringLiteral("missing"));
    QCOMPARE(empty.value("dataQuality").toObject().value("state").toString(), QStringLiteral("partial"));
}

void FlightReportBuilderTest::_coverageAndGaps()
{
    FlightTelemetryRecorder recorder;
    recorder.start("test-flight");
    battery(recorder, 2000, 0, 90, 16000);
    battery(recorder, 9000, 0, 85, 15000);
    QJsonObject record = recording(recorder.samples());
    QJsonObject session = record.value("session").toObject();
    session.insert("hadObservationGap", true);
    record.insert("session", session);
    const QJsonObject report = FlightReportBuilder::build(record);
    const QJsonObject quality = coverage(report, "battery:0");
    QCOMPARE(quality.value("coveredMs").toInteger(), 6000);
    QCOMPARE(quality.value("coverageFraction").toDouble(), 0.6);
    QCOMPARE(quality.value("maximumReceiveGapMs").toInteger(), 7000);
    QVERIFY(report.value("metrics").toObject().value("flightDuration").toObject().value("value").isNull());
    QCOMPARE(report.value("metrics").toObject().value("observedFlightSpan").toObject().value("value").toInt(), 8);
    QCOMPARE(report.value("metrics").toObject().value("observationDuration").toObject().value("value").toInt(), 10);
    // Old S2 files can use the final monotonic event; UTC changes do not affect the duration.
    session.remove("observationDurationMs");
    session.insert("observationEndedAtUtc", "2026-11-09T01:00:00.000Z");
    record.insert("session", session);
    QCOMPARE(FlightReportBuilder::build(record).value("metrics").toObject().value("observationDuration").toObject().value("value").toInt(), 10);
    QVERIFY(coverage(FlightReportBuilder::build(recording({}, 0)), "heartbeat").value("coverageFraction").isNull());
}

void FlightReportBuilderTest::_initialTelemetryWait_data()
{
    QTest::addColumn<qint64>("initialWaitMs");
    QTest::addColumn<qint64>("takeoffMs");
    QTest::addColumn<QString>("expected");
    QTest::newRow("no-wait") << qint64(0) << qint64(1000) << QString("available");
    QTest::newRow("normal-first-packet-delay") << qint64(190) << qint64(1000) << QString("available");
    QTest::newRow("at-budget-and-takeoff") << qint64(1000) << qint64(1000) << QString("available");
    QTest::newRow("over-attitude-budget") << qint64(1001) << qint64(2000) << QString("partial");
    QTest::newRow("after-takeoff") << qint64(190) << qint64(189) << QString("partial");
    QTest::newRow("unknown-takeoff-time") << qint64(190) << qint64(-1) << QString("partial");
    QTest::newRow("unknown-takeoff-with-no-wait") << qint64(0) << qint64(-1) << QString("available");
}

void FlightReportBuilderTest::_initialTelemetryWait()
{
    QFETCH(qint64, initialWaitMs);
    QFETCH(qint64, takeoffMs);
    QFETCH(QString, expected);
    const QJsonObject report = FlightReportBuilder::build(completeRecording(initialWaitMs, takeoffMs));
    const QJsonObject quality = report.value("dataQuality").toObject();
    QCOMPARE(quality.value("state").toString(), expected);
    const QJsonObject attitude = coverage(report, "attitude");
    QCOMPARE(attitude.value("initialWaitMs").toInteger(), initialWaitMs);
    QCOMPARE(attitude.value("initialWaitBudgetMs").toInteger(), qMin<qint64>(1000, qMax<qint64>(0, takeoffMs)));
    QCOMPARE(attitude.value("uncoveredAfterFirstSampleMs").toInteger(), 0);
    QCOMPARE(attitude.value("coveredMs").toInteger(), 10000 - initialWaitMs);
    QCOMPARE(attitude.value("coverageFraction").toDouble(), (10000 - initialWaitMs) / 10000.0);
    QVERIFY(!quality.value("availabilitySemantics").toString().isEmpty());
    const QJsonObject battery = report.value("batteries").toArray().first().toObject();
    QVERIFY(battery.value("current").toObject().value("maximum").isNull());
    QVERIFY(battery.value("temperature").toObject().value("maximum").isNull());
}

void FlightReportBuilderTest::_realGapsRemainPartial_data()
{
    QTest::addColumn<QString>("change");
    for (const QString &change : {QString("one-ms-middle-gap"), QString("invalid-initial-packet"),
        QString("late-stop"), QString("missing-gps"), QString("observation-gap"), QString("truncated"),
        QString("dropped"), QString("rejected"), QString("zero-duration")}) {
        QTest::newRow(qPrintable(change)) << change;
    }
}

void FlightReportBuilderTest::_realGapsRemainPartial()
{
    QFETCH(QString, change);
    QJsonObject input = completeRecording(0);
    if (change == "one-ms-middle-gap" || change == "zero-duration") {
        FlightTelemetryRecorder recorder;
        recorder.start("test-flight");
        telemetry(recorder, 0);
        if (change != "zero-duration") {
            telemetry(recorder, 1001);
            for (qint64 at = 1500; at <= 10000; at += 500) telemetry(recorder, at);
        }
        input.insert("samples", recorder.samples());
    }
    QJsonArray samples;
    for (const QJsonValue &entry : input.value("samples").toArray()) {
        QJsonObject sample = entry.toObject();
        const QString name = sample.value("source").toObject().value("message").toString();
        if ((change == "missing-gps" && name == "GPS_RAW_INT")
            || (change == "late-stop" && sample.value("offsetMs").toInteger() > 8500)) continue;
        if (change == "invalid-initial-packet" && name == "ATTITUDE" && sample.value("offsetMs").toInteger() == 0) {
            QJsonObject fields = sample.value("fields").toObject();
            fields.insert("roll", QJsonObject{{"state", "missing"}, {"unit", "deg"}, {"value", QJsonValue(QJsonValue::Null)}});
            sample.insert("fields", fields);
        }
        sample.insert("sampleIndex", samples.size());
        samples.append(sample);
    }
    if (change == "rejected") {
        QJsonObject bad = samples.first().toObject();
        bad.insert("sampleIndex", samples.size());
        bad.insert("offsetMs", 11000);
        samples.append(bad);
    }
    input.insert("samples", samples);
    QJsonObject session = input.value("session").toObject();
    if (change == "observation-gap") session.insert("hadObservationGap", true);
    if (change == "truncated") session.insert("telemetry", QJsonObject{{"truncated", true}});
    if (change == "dropped") session.insert("telemetry", QJsonObject{{"droppedCount", 1}});
    if (change == "zero-duration") {
        session.insert("observationDurationMs", 0);
        session.insert("events", QJsonArray{});
    }
    input.insert("session", session);
    const QJsonObject report = FlightReportBuilder::build(input);
    QCOMPARE(report.value("dataQuality").toObject().value("state").toString(), QStringLiteral("partial"));
    if (change == "one-ms-middle-gap") {
        QCOMPARE(coverage(report, "attitude").value("uncoveredAfterFirstSampleMs").toInteger(), 1);
        QVERIFY(coverage(report, "attitude").value("coverageFraction").toDouble() > 0.999);
    }
    if (change == "invalid-initial-packet") {
        QCOMPARE(coverage(report, "attitude").value("initialWaitMs").toInteger(), 0);
        QCOMPARE(coverage(report, "attitude").value("uncoveredAfterFirstSampleMs").toInteger(), 500);
    }
}

void FlightReportBuilderTest::_outcomes_data()
{
    QTest::addColumn<QString>("outcome");
    QTest::addColumn<bool>("missionCompleted");
    QTest::addColumn<bool>("landed");
    QTest::addColumn<QString>("status");
    QTest::newRow("landed-only") << QString("landed_completion_unknown") << false << true << QString("ended");
    QTest::newRow("completed") << QString("landed_completed") << true << true << QString("ended");
    QTest::newRow("not-flown") << QString("not_flown") << false << false << QString("ended");
    QTest::newRow("takeoff-unconfirmed") << QString("takeoff_unconfirmed") << false << false << QString("partial");
    QTest::newRow("lost-after-completion") << QString("unknown") << true << false << QString("partial");
}

void FlightReportBuilderTest::_outcomes()
{
    QFETCH(QString, outcome);
    QFETCH(bool, missionCompleted);
    QFETCH(bool, landed);
    QFETCH(QString, status);
    QJsonObject record = recording();
    QJsonObject session = record.value("session").toObject();
    session.insert("outcome", outcome);
    session.insert("missionCompletion", missionCompleted ? "confirmed" : "unknown");
    session.insert("startupState", "failed");
    record.insert("session", session);
    const QJsonObject report = FlightReportBuilder::build(record);
    QCOMPARE(report.value("landingConfirmed").toBool(), landed);
    QCOMPARE(report.value("missionCompletion").toString(), missionCompleted ? QStringLiteral("confirmed") : QStringLiteral("unknown"));
    QCOMPARE(report.value("status").toString(), status);
    QCOMPARE(report.value("startupState").toString(), QStringLiteral("failed"));
    QVERIFY(!report.value("conclusionText").toString().isEmpty());
    QVERIFY(!report.value("scopeText").toString().isEmpty());
}

void FlightReportBuilderTest::_recordIdentityAndBounds()
{
    FlightTelemetryRecorder recorder;
    recorder.start("foreign-flight");
    battery(recorder, 0, 0, 70, 15000);
    const QJsonObject rejected = FlightReportBuilder::build(recording(recorder.samples()));
    QCOMPARE(rejected.value("dataQuality").toObject().value("rejectedSampleCount").toInt(), 1);
    QVERIFY(rejected.value("batteries").toArray().isEmpty());
    recorder.start("test-flight");
    battery(recorder, 0, 0, 70, 15000);
    battery(recorder, 11000, 0, 60, 14000);
    QCOMPARE(FlightReportBuilder::build(recording(recorder.samples())).value("dataQuality").toObject().value("rejectedSampleCount").toInt(), 1);
    for (const QString &key : {QString("flightId"), QString("format"), QString("schemaVersion")}) {
        QJsonObject bad = recording();
        bad.remove(key);
        QVERIFY(FlightReportBuilder::build(bad).isEmpty());
    }
    QJsonObject unfinished = recording();
    QJsonObject session = unfinished.value("session").toObject();
    session.insert("observing", true);
    unfinished.insert("session", session);
    QVERIFY(FlightReportBuilder::build(unfinished).isEmpty());
}

void FlightReportBuilderTest::_messageChunksAndLimits()
{
    FlightTelemetryRecorder recorder;
    recorder.start("test-flight");
    for (int i = 0; i < 205; ++i) {
        mavlink_statustext_t value{};
        value.id = 1;
        value.chunk_seq = i % 2;
        value.severity = 4;
        const QByteArray text = QStringLiteral("告警 <b>原文</b> %1").arg(i).toUtf8();
        std::copy(text.cbegin(), text.cend(), value.text);
        mavlink_message_t message{};
        mavlink_msg_statustext_encode(1, 1, &message, &value);
        recorder.record(message, {}, i);
    }
    const QJsonObject report = FlightReportBuilder::build(recording(recorder.samples()));
    QCOMPARE(report.value("flightControllerMessageCount").toInt(), 205);
    QCOMPARE(report.value("warningMessageChunkCount").toInt(), 205);
    QVERIFY(report.value("messagesTruncated").toBool());
    const QJsonArray messages = report.value("flightControllerMessages").toArray();
    QCOMPARE(messages.size(), 200);
    QCOMPARE(messages.first().toObject().value("sampleIndex").toInt(), 5);
    QVERIFY(messages.first().toObject().value("chunked").toBool());
    QVERIFY(messages.last().toObject().value("text").toString().contains("<b>"));
}
