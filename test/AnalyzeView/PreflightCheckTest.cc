#include "PreflightCheckTest.h"

#include "AIDiagnosticContextBuilder.h"
#include "PreflightCheckEngine.h"
#include "HealthAndArmingCheckReport.h"
#include "VehicleLinkManager.h"
#include "Vehicle.h"
#include "VehicleBatteryFactGroup.h"

#include <QtCore/QDateTime>
#include <QtCore/QJsonArray>
#include <QtTest/QTest>

#include <algorithm>
#include <iterator>

namespace {

QJsonObject fact(double value, const QString &units = QString(), qint64 age = 0)
{
    return QJsonObject{{QStringLiteral("available"), true}, {QStringLiteral("valueValid"), true},
        {QStringLiteral("rawValue"), value}, {QStringLiteral("rawUnits"), units},
        {QStringLiteral("freshness"), QJsonObject{{QStringLiteral("state"), QStringLiteral("fresh")},
            {QStringLiteral("ageMs"), age}, {QStringLiteral("receivedAtUtc"), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}}}};
}

QJsonObject battery(int id = 7)
{
    return QJsonObject{{QStringLiteral("available"), true}, {QStringLiteral("telemetryAvailable"), true},
        {QStringLiteral("facts"), QJsonObject{{QStringLiteral("id"), fact(id)},
            {QStringLiteral("percentRemaining"), fact(80, QStringLiteral("%"))},
            {QStringLiteral("voltage"), fact(22.2, QStringLiteral("V"))},
            {QStringLiteral("chargeState"), fact(MAV_BATTERY_CHARGE_STATE_OK)}}}};
}

QJsonObject snapshot()
{
    return QJsonObject{{QStringLiteral("activeVehicle"), true},
        {QStringLiteral("firmware"), QJsonObject{{QStringLiteral("supported"), true}}},
        {QStringLiteral("core"), QJsonObject{{QStringLiteral("vehicleId"), 42}, {QStringLiteral("armed"), false},
            {QStringLiteral("flying"), false}, {QStringLiteral("communicationLost"), false}, {QStringLiteral("flightMode"), QStringLiteral("Position")}}},
        {QStringLiteral("linkStatus"), QJsonObject{{QStringLiteral("available"), true}, {QStringLiteral("primaryLinkConnected"), true}}},
        {QStringLiteral("batteries"), QJsonArray{battery()}},
        {QStringLiteral("healthAndArmingCheckReport"), QJsonObject{
            {QStringLiteral("available"), true}, {QStringLiteral("supported"), true}, {QStringLiteral("cacheValid"), true},
            {QStringLiteral("modeGroup"), 0}, {QStringLiteral("flightMode"), QStringLiteral("Position")},
            {QStringLiteral("canArm"), true}, {QStringLiteral("canTakeoffAvailable"), true}, {QStringLiteral("canTakeoff"), true},
            {QStringLiteral("hasWarningsOrErrors"), false}, {QStringLiteral("problemsForCurrentMode"), QJsonArray()},
            {QStringLiteral("freshness"), QJsonObject{{QStringLiteral("state"), QStringLiteral("event_state")}}}}}};
}

QJsonObject evaluateBattery(const QString &field, const QJsonObject &value)
{
    QJsonObject input = snapshot();
    QJsonObject group = battery();
    QJsonObject facts = group.value(QStringLiteral("facts")).toObject();
    facts.insert(field, value);
    group.insert(QStringLiteral("facts"), facts);
    input.insert(QStringLiteral("batteries"), QJsonArray{group});
    return PreflightCheckEngine::evaluate(input, PreflightCheckEngine::Profile());
}

QString firstStatus(const QJsonObject &report)
{
    return report.value(QStringLiteral("items")).toArray().first().toObject().value(QStringLiteral("status")).toString();
}

} // namespace

void PreflightCheckTest::_batteryThreshold_data()
{
    QTest::addColumn<double>("percent");
    QTest::addColumn<QString>("expected");
    QTest::newRow("normal") << 80.0 << QStringLiteral("passed");
    QTest::newRow("exactly-at-threshold") << 40.0 << QStringLiteral("passed");
    QTest::newRow("below-threshold") << 39.0 << QStringLiteral("blocked");
    QTest::newRow("empty-battery-is-not-missing") << 0.0 << QStringLiteral("blocked");
    QTest::newRow("unknown-sentinel") << -1.0 << QStringLiteral("incomplete");
    QTest::newRow("out-of-range") << 101.0 << QStringLiteral("incomplete");
}

void PreflightCheckTest::_batteryThreshold()
{
    QFETCH(double, percent);
    QFETCH(QString, expected);
    QCOMPARE(firstStatus(evaluateBattery(QStringLiteral("percentRemaining"), fact(percent))), expected);
}

void PreflightCheckTest::_missingAndStaleBattery_data()
{
    QTest::addColumn<QString>("field");
    QTest::addColumn<QJsonObject>("value");
    QTest::newRow("missing-percent") << QStringLiteral("percentRemaining") << QJsonObject();
    QTest::newRow("stale-percent") << QStringLiteral("percentRemaining") << fact(80, QStringLiteral("%"), 5001);
    QTest::newRow("zero-voltage") << QStringLiteral("voltage") << fact(0, QStringLiteral("V"));
    QTest::newRow("negative-voltage") << QStringLiteral("voltage") << fact(-1, QStringLiteral("V"));
    QJsonObject invalid = fact(80);
    invalid.insert(QStringLiteral("rawValue"), QJsonValue(QJsonValue::Null));
    QTest::newRow("null-value") << QStringLiteral("percentRemaining") << invalid;
    invalid = fact(80);
    invalid.insert(QStringLiteral("freshness"), QJsonObject{{QStringLiteral("state"), QStringLiteral("unknown")}});
    QTest::newRow("unknown-age") << QStringLiteral("percentRemaining") << invalid;
}

void PreflightCheckTest::_missingAndStaleBattery()
{
    QFETCH(QString, field);
    QFETCH(QJsonObject, value);
    const QJsonObject report = evaluateBattery(field, value);
    QCOMPARE(firstStatus(report), QStringLiteral("incomplete"));
    QVERIFY(report.value(QStringLiteral("summary")).toObject().value(QStringLiteral("missingEvidenceCount")).toInt() > 0);
}

void PreflightCheckTest::_reportedBatteryFaults_data()
{
    QTest::addColumn<int>("state");
    QTest::addColumn<QString>("expected");
    QTest::newRow("low") << int(MAV_BATTERY_CHARGE_STATE_LOW) << QStringLiteral("blocked");
    QTest::newRow("critical") << int(MAV_BATTERY_CHARGE_STATE_CRITICAL) << QStringLiteral("blocked");
    QTest::newRow("emergency") << int(MAV_BATTERY_CHARGE_STATE_EMERGENCY) << QStringLiteral("blocked");
    QTest::newRow("failed") << int(MAV_BATTERY_CHARGE_STATE_FAILED) << QStringLiteral("blocked");
    QTest::newRow("unhealthy") << int(MAV_BATTERY_CHARGE_STATE_UNHEALTHY) << QStringLiteral("blocked");
    QTest::newRow("charging") << int(MAV_BATTERY_CHARGE_STATE_CHARGING) << QStringLiteral("warning");
    QTest::newRow("undefined") << int(MAV_BATTERY_CHARGE_STATE_UNDEFINED) << QStringLiteral("warning");
}

void PreflightCheckTest::_reportedBatteryFaults()
{
    QFETCH(int, state);
    QFETCH(QString, expected);
    QCOMPARE(firstStatus(evaluateBattery(QStringLiteral("chargeState"), fact(state))), expected);
}

void PreflightCheckTest::_prerequisites()
{
    const auto check = [](const QJsonObject &input) {
        QCOMPARE(firstStatus(PreflightCheckEngine::evaluate(input, PreflightCheckEngine::Profile())), QStringLiteral("incomplete"));
    };
    check(QJsonObject());
    QJsonObject input = snapshot();
    input.insert(QStringLiteral("firmware"), QJsonObject{{QStringLiteral("supported"), false}});
    check(input);
    input = snapshot();
    input.insert(QStringLiteral("linkStatus"), QJsonObject());
    check(input);
    for (const QString &key : {QStringLiteral("armed"), QStringLiteral("flying"), QStringLiteral("communicationLost")}) {
        input = snapshot();
        QJsonObject core = input.value(QStringLiteral("core")).toObject();
        core.insert(key, true);
        input.insert(QStringLiteral("core"), core);
        check(input);
    }
    PreflightCheckEngine::Profile profile;
    profile.minimumBatteryPercent = 0;
    QCOMPARE(firstStatus(PreflightCheckEngine::evaluate(snapshot(), profile)), QStringLiteral("incomplete"));
}

void PreflightCheckTest::_multipleBatteriesAndIncompleteEvidence()
{
    QJsonObject input = snapshot();
    QJsonObject low = battery(23);
    QJsonObject facts = low.value(QStringLiteral("facts")).toObject();
    facts.insert(QStringLiteral("percentRemaining"), fact(15));
    facts.insert(QStringLiteral("voltage"), QJsonObject());
    low.insert(QStringLiteral("facts"), facts);
    input.insert(QStringLiteral("batteries"), QJsonArray{battery(7), low});
    const QJsonObject report = PreflightCheckEngine::evaluate(input, PreflightCheckEngine::Profile());
    const QJsonObject summary = report.value(QStringLiteral("summary")).toObject();
    QCOMPARE(summary.value(QStringLiteral("status")).toString(), QStringLiteral("blocked"));
    QCOMPARE(summary.value(QStringLiteral("passedCount")).toInt(), 2);
    QCOMPARE(summary.value(QStringLiteral("missingEvidenceCount")).toInt(), 1);
    QCOMPARE(report.value(QStringLiteral("items")).toArray().at(1).toObject().value(QStringLiteral("id")).toString(), QStringLiteral("battery.23"));
    QVERIFY(!report.value(QStringLiteral("scope")).toObject().value(QStringLiteral("completePreflight")).toBool());
}

void PreflightCheckTest::_batteryTelemetryAdapter()
{
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    mavlink_battery_status_t status{};
    status.id = 7;
    status.battery_remaining = 75;
    status.charge_state = MAV_BATTERY_CHARGE_STATE_OK;
    std::fill(std::begin(status.voltages), std::end(status.voltages), UINT16_MAX);
    status.voltages[0] = 22200;
    mavlink_message_t message{};
    mavlink_msg_battery_status_encode(42, MAV_COMP_ID_AUTOPILOT1, &message, &status);
    VehicleBatteryFactGroup::handleMessageForFactGroupCreation(&vehicle, message);
    vehicle.getFactGroup(QStringLiteral("battery7"))->handleMessage(&vehicle, message);
    QJsonObject input = snapshot();
    input.insert(QStringLiteral("batteries"), AIDiagnosticContextBuilder::buildVehicleSnapshot(&vehicle, QJsonObject()).value(QStringLiteral("batteries")));
    const QJsonObject report = PreflightCheckEngine::evaluate(input, PreflightCheckEngine::Profile());
    QCOMPARE(firstStatus(report), QStringLiteral("passed"));
    const QJsonArray values = report.value(QStringLiteral("items")).toArray().first().toObject().value(QStringLiteral("evidence")).toArray();
    QCOMPARE(values.at(1).toObject().value(QStringLiteral("value")).toDouble(), 22.2);
    QVERIFY(!values.at(0).toObject().value(QStringLiteral("freshness")).toObject().value(QStringLiteral("receivedAtUtc")).toString().isEmpty());
}

void PreflightCheckTest::_healthPermissions_data()
{
    QTest::addColumn<QString>("field");
    QTest::addColumn<QJsonValue>("value");
    QTest::addColumn<QString>("expected");
    QTest::newRow("arming-blocked") << QStringLiteral("canArm") << QJsonValue(false) << QStringLiteral("blocked");
    QTest::newRow("takeoff-blocked") << QStringLiteral("canTakeoff") << QJsonValue(false) << QStringLiteral("blocked");
    QTest::newRow("unknown-arming") << QStringLiteral("canArm") << QJsonValue(QJsonValue::Null) << QStringLiteral("incomplete");
    QTest::newRow("unknown-takeoff") << QStringLiteral("canTakeoff") << QJsonValue(QJsonValue::Null) << QStringLiteral("incomplete");
    QTest::newRow("unknown-mode-group") << QStringLiteral("canTakeoffAvailable") << QJsonValue(false) << QStringLiteral("incomplete");
    QTest::newRow("unsupported") << QStringLiteral("supported") << QJsonValue(false) << QStringLiteral("incomplete");
    QTest::newRow("invalid-cache") << QStringLiteral("cacheValid") << QJsonValue(false) << QStringLiteral("incomplete");
}

void PreflightCheckTest::_healthPermissions()
{
    QFETCH(QString, field);
    QFETCH(QJsonValue, value);
    QFETCH(QString, expected);
    QJsonObject input = snapshot();
    QJsonObject health = input.value(QStringLiteral("healthAndArmingCheckReport")).toObject();
    health.insert(field, value);
    input.insert(QStringLiteral("healthAndArmingCheckReport"), health);
    const QJsonObject report = PreflightCheckEngine::evaluate(input, PreflightCheckEngine::Profile());
    QCOMPARE(report.value(QStringLiteral("items")).toArray().last().toObject().value(QStringLiteral("status")).toString(), expected);
    QCOMPARE(report.value(QStringLiteral("summary")).toObject().value(QStringLiteral("status")).toString(), expected);
}

void PreflightCheckTest::_healthModeAndProblems()
{
    const auto healthStatus = [](const QJsonObject &health) {
        QJsonObject input = snapshot();
        input.insert(QStringLiteral("healthAndArmingCheckReport"), health);
        return PreflightCheckEngine::evaluate(input, PreflightCheckEngine::Profile())
            .value(QStringLiteral("items")).toArray().last().toObject().value(QStringLiteral("status")).toString();
    };
    QJsonObject health = snapshot().value(QStringLiteral("healthAndArmingCheckReport")).toObject();
    QCOMPARE(healthStatus(health), QStringLiteral("passed"));
    health.insert(QStringLiteral("flightMode"), QStringLiteral("Stabilized"));
    QCOMPARE(healthStatus(health), QStringLiteral("incomplete"));
    health = snapshot().value(QStringLiteral("healthAndArmingCheckReport")).toObject();
    health.insert(QStringLiteral("freshness"), QJsonObject{{QStringLiteral("state"), QStringLiteral("unknown")}});
    QCOMPARE(healthStatus(health), QStringLiteral("incomplete"));
    health = snapshot().value(QStringLiteral("healthAndArmingCheckReport")).toObject();
    for (const QString &severity : {QStringLiteral("warning"), QStringLiteral("error")}) {
        health.insert(QStringLiteral("hasWarningsOrErrors"), true);
        health.insert(QStringLiteral("problemsForCurrentMode"), QJsonArray{QJsonObject{
            {QStringLiteral("message"), QStringLiteral("Sensor calibration required")}, {QStringLiteral("severity"), severity}}});
        QCOMPARE(healthStatus(health), severity == QStringLiteral("error") ? QStringLiteral("blocked") : QStringLiteral("warning"));
    }
}

void PreflightCheckTest::_healthCacheLifecycle()
{
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    HealthAndArmingCheckReport *report = vehicle.healthAndArmingCheckReport();
    events::HealthAndArmingChecks::Results checks;
    report->setModeGroups(0, 0);
    report->update(MAV_COMP_ID_AUTOPILOT1, checks, 0);
    QVERIFY(report->valid());
    QVERIFY(report->takeoffCheckAvailable());
    const QDateTime decodedAt = report->lastReportDecodedAtUtc();
    report->update(MAV_COMP_ID_AUTOPILOT1, checks, 1, false);
    QCOMPARE(report->lastReportDecodedAtUtc(), decodedAt);
    QCOMPARE(report->currentModeGroup(), 1);
    report->setModeGroups(2, 2);
    QVERIFY(!report->takeoffCheckAvailable());
    report->invalidate();
    QVERIFY(!report->canArm());
    QVERIFY(!report->canTakeoff());
    QJsonObject json = AIDiagnosticContextBuilder::buildHealthAndArmingCheckReport(&vehicle);
    QVERIFY(json.value(QStringLiteral("supported")).toBool());
    QVERIFY(!json.value(QStringLiteral("available")).toBool());
    QVERIFY(json.value(QStringLiteral("canArm")).isNull());
    QVERIFY(json.value(QStringLiteral("canTakeoff")).isNull());
    report->update(MAV_COMP_ID_AUTOPILOT1, checks, 2, false);
    QVERIFY(!report->valid()); // A mode change cannot revive events from a previous connection.
    report->update(MAV_COMP_ID_AUTOPILOT1, checks, 2);
    QVERIFY(report->valid());
    json = AIDiagnosticContextBuilder::buildHealthAndArmingCheckReport(&vehicle);
    QCOMPARE(json.value(QStringLiteral("freshness")).toObject().value(QStringLiteral("state")).toString(), QStringLiteral("event_state"));
    QVERIFY(json.value(QStringLiteral("freshness")).toObject().value(QStringLiteral("receivedAtUtc")).isNull());
    report->update(MAV_COMP_ID_AUTOPILOT1, checks, -1);
    QVERIFY(!report->valid());
}

void PreflightCheckTest::_healthInvalidatedOnLinkLoss()
{
    _connectMockLink();
    QVERIFY(_vehicle);
    events::HealthAndArmingChecks::Results checks;
    HealthAndArmingCheckReport *report = _vehicle->healthAndArmingCheckReport();
    report->update(MAV_COMP_ID_AUTOPILOT1, checks, 0);
    QVERIFY(report->valid());
    _mockLink->setCommLost(true);
    QTRY_VERIFY_WITH_TIMEOUT(_vehicle->vehicleLinkManager()->communicationLost(), 7000);
    QVERIFY(!report->valid());
}
