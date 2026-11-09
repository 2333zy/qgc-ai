#include "PreflightCheckTest.h"

#include "AIDiagnosticContextBuilder.h"
#include "PreflightCheckEngine.h"
#include "PreflightCheckController.h"
#include "HealthAndArmingCheckReport.h"
#include "VehicleLinkManager.h"
#include "Vehicle.h"
#include "VehicleBatteryFactGroup.h"
#include "MissionItem.h"
#include "MissionManager.h"
#include "QmlObjectListModel.h"
#include "QGCPalette.h"
#include "FlightTaskService.h"
#include "QGCApplication.h"
#include "px4_custom_mode.h"

#include <QtCore/QDateTime>
#include <QtCore/QJsonArray>
#include <QtCore/QDir>
#include <QtCore/QJsonDocument>
#include <QtCore/QtMath>
#include <QtGui/QImage>
#include <QtQml/QQmlComponent>
#include <QtQml/QQmlEngine>
#include <QtQuick/QQuickItem>
#include <QtQuick/QQuickWindow>
#include <QtTest/QSignalSpy>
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
    QJsonObject coordinate = fact(0);
    coordinate.insert(QStringLiteral("rawValue"), QJsonObject{{QStringLiteral("valid"), true},
        {QStringLiteral("latitude"), 37.4219999}, {QStringLiteral("longitude"), -122.0840575}, {QStringLiteral("altitude"), 100.0}});
    return QJsonObject{{QStringLiteral("activeVehicle"), true},
        {QStringLiteral("firmware"), QJsonObject{{QStringLiteral("supported"), true}}},
        {QStringLiteral("core"), QJsonObject{{QStringLiteral("vehicleId"), 42}, {QStringLiteral("armed"), false},
            {QStringLiteral("flying"), false}, {QStringLiteral("communicationLost"), false}, {QStringLiteral("flightMode"), QStringLiteral("Position")}}},
        {QStringLiteral("linkStatus"), QJsonObject{{QStringLiteral("available"), true}, {QStringLiteral("primaryLinkConnected"), true}}},
        {QStringLiteral("mission"), QJsonObject{{QStringLiteral("available"), true}, {QStringLiteral("source"), QStringLiteral("QGC MissionManager")},
            {QStringLiteral("vehicleId"), 42}, {QStringLiteral("syncComplete"), true}, {QStringLiteral("syncState"), QStringLiteral("complete")},
            {QStringLiteral("inProgress"), false}, {QStringLiteral("itemCount"), 3}, {QStringLiteral("currentIndex"), 0},
            {QStringLiteral("hasNavigationItem"), true}, {QStringLiteral("hasTakeoff"), true}, {QStringLiteral("hasLand"), true},
            {QStringLiteral("items"), QJsonArray()}}},
        {QStringLiteral("batteries"), QJsonArray{battery()}},
        {QStringLiteral("home"), QJsonObject{{QStringLiteral("vehicleId"), 42},
            {QStringLiteral("source"), QStringLiteral("MAVLink HOME_POSITION")}, {QStringLiteral("matchesVehicleHome"), true},
            {QStringLiteral("coordinate"), QJsonObject{{QStringLiteral("available"), true}, {QStringLiteral("valueValid"), true},
                {QStringLiteral("rawValue"), coordinate.value(QStringLiteral("rawValue"))},
                {QStringLiteral("freshness"), QJsonObject{{QStringLiteral("state"), QStringLiteral("connection_state")}}}}}}},
        {QStringLiteral("position"), QJsonObject{{QStringLiteral("coordinate"), coordinate},
            {QStringLiteral("source"), QStringLiteral("MAVLink GLOBAL_POSITION_INT")},
            {QStringLiteral("gps"), QJsonObject{{QStringLiteral("telemetryAvailable"), true},
                {QStringLiteral("facts"), QJsonObject{{QStringLiteral("lock"), fact(GPS_FIX_TYPE_3D_FIX)},
                    {QStringLiteral("count"), fact(12)}, {QStringLiteral("hdop"), fact(0.8)}}}}}}},
        {QStringLiteral("healthAndArmingCheckReport"), QJsonObject{
            {QStringLiteral("available"), true}, {QStringLiteral("supported"), true}, {QStringLiteral("cacheValid"), true},
            {QStringLiteral("modeGroup"), 0}, {QStringLiteral("flightMode"), QStringLiteral("Position")},
            {QStringLiteral("canArm"), true}, {QStringLiteral("canTakeoffAvailable"), true}, {QStringLiteral("canTakeoff"), true},
            {QStringLiteral("canStartMissionAvailable"), true}, {QStringLiteral("canStartMission"), true},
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

QJsonObject reportItem(const QJsonObject &report, const QString &id)
{
    for (const QJsonValue &value : report.value(QStringLiteral("items")).toArray()) {
        if (value.toObject().value(QStringLiteral("id")).toString() == id) return value.toObject();
    }
    return QJsonObject();
}

bool receiveTelemetry(Vehicle *vehicle, MockLink *link, mavlink_message_t message)
{
    return QMetaObject::invokeMethod(vehicle, "_mavlinkMessageReceived", Qt::DirectConnection,
        Q_ARG(LinkInterface*, link), Q_ARG(mavlink_message_t, message));
}

bool providePositionTelemetry(Vehicle *vehicle, MockLink *link)
{
    mavlink_message_t message{};
    mavlink_gps_raw_int_t gps{};
    gps.fix_type = GPS_FIX_TYPE_3D_FIX;
    gps.lat = 374219999;
    gps.lon = -1220840575;
    gps.alt = 100000;
    gps.satellites_visible = 12;
    gps.eph = 80;
    mavlink_msg_gps_raw_int_encode(vehicle->id(), MAV_COMP_ID_AUTOPILOT1, &message, &gps);
    if (!receiveTelemetry(vehicle, link, message)) return false;
    mavlink_global_position_int_t position{};
    position.lat = gps.lat;
    position.lon = gps.lon;
    position.alt = gps.alt;
    mavlink_msg_global_position_int_encode(vehicle->id(), MAV_COMP_ID_AUTOPILOT1, &message, &position);
    return receiveTelemetry(vehicle, link, message);
}

bool provideHomeTelemetry(Vehicle *vehicle, MockLink *link, int latitude = 374219999)
{
    mavlink_message_t message{};
    mavlink_home_position_t home{};
    home.latitude = latitude;
    home.longitude = -1220840575;
    home.altitude = 100000;
    mavlink_msg_home_position_encode(vehicle->id(), MAV_COMP_ID_AUTOPILOT1, &message, &home);
    return receiveTelemetry(vehicle, link, message);
}

events::HealthAndArmingChecks::Results permissionResults(bool allowMission)
{
    // Decode a complete event batch with separate current, takeoff, and mission groups.
    using namespace events::parser;
    EnumDefinition healthEnum{};
    healthEnum.entries.emplace(1, EnumEntryDefinition{"gps", "GPS"});
    EnumDefinition modeEnum{};
    modeEnum.entries.emplace(1, EnumEntryDefinition{"current", "Current"});
    modeEnum.entries.emplace(2, EnumEntryDefinition{"takeoff", "Takeoff"});
    modeEnum.entries.emplace(4, EnumEntryDefinition{"mission", "Mission"});
    Config config;
    EventDefinition arming{};
    arming.group_name = "arming_check";
    arming.type = "summary";
    arming.arguments = {{"chunk", BaseType::uint8_t}, {"error", BaseType::uint8_t, &healthEnum},
        {"warning", BaseType::uint8_t, &healthEnum}, {"can_arm", BaseType::uint8_t, &modeEnum}, {"can_run", BaseType::uint8_t, &modeEnum}};
    events::EventType armingEvent{};
    armingEvent.arguments[3] = allowMission ? 7 : 3;
    armingEvent.arguments[4] = 7;
    events::HealthAndArmingChecks checks;
    checks.handleEvent(ParsedEvent(armingEvent, config, arming));
    EventDefinition health{};
    health.group_name = "health";
    health.type = "summary";
    health.arguments = {{"chunk", BaseType::uint8_t}, {"present", BaseType::uint8_t, &healthEnum},
        {"error", BaseType::uint8_t, &healthEnum}, {"warning", BaseType::uint8_t, &healthEnum}};
    events::EventType healthEvent{};
    healthEvent.arguments[1] = 1;
    checks.handleEvent(ParsedEvent(healthEvent, config, health));
    return checks.results();
}

void provideCompleteBatteryTelemetry(Vehicle *vehicle)
{
    // MockLink deliberately publishes a second battery with unknown voltage.
    // Supply valid BATTERY_STATUS samples explicitly for tests that require a
    // complete collection; the timeout test keeps MockLink's missing evidence.
    for (int i = 0; i < vehicle->batteries()->count(); ++i) {
        FactGroup *group = qobject_cast<FactGroup*>(vehicle->batteries()->get(i));
        mavlink_battery_status_t status{};
        status.id = group->getFact(QStringLiteral("id"))->rawValue().toInt();
        status.battery_remaining = 80;
        status.charge_state = MAV_BATTERY_CHARGE_STATE_OK;
        std::fill(std::begin(status.voltages), std::end(status.voltages), UINT16_MAX);
        status.voltages[0] = 22200;
        mavlink_message_t message{};
        mavlink_msg_battery_status_encode(vehicle->id(), MAV_COMP_ID_AUTOPILOT1, &message, &status);
        group->handleMessage(vehicle, message);
    }
}

bool provideMissionRoute(Vehicle *vehicle)
{
    MissionManager *manager = vehicle->missionManager();
    // Use the normal upload protocol, including QGC's planned-home item.
    QList<MissionItem*> missionItems;
    missionItems.append(new MissionItem(0, MAV_CMD_NAV_WAYPOINT, MAV_FRAME_GLOBAL_RELATIVE_ALT,
        0, 0, 0, 0, 37.4219999, -122.0840575, 0, true, false, manager));
    missionItems.append(new MissionItem(1, MAV_CMD_NAV_TAKEOFF, MAV_FRAME_GLOBAL_RELATIVE_ALT,
        0, 0, 0, 0, 37.4219999, -122.0840575, 10, true, true, manager));
    missionItems.append(new MissionItem(2, MAV_CMD_NAV_WAYPOINT, MAV_FRAME_GLOBAL_RELATIVE_ALT,
        0, 0, 0, 0, 37.4221, -122.0842, 20, true, false, manager));
    missionItems.append(new MissionItem(3, MAV_CMD_NAV_RETURN_TO_LAUNCH, MAV_FRAME_GLOBAL_RELATIVE_ALT,
        0, 0, 0, 0, 0, 0, 0, true, false, manager));
    QSignalSpy completed(manager, &MissionManager::sendComplete);
    manager->writeMissionItems(missionItems);
    return (completed.count() > 0 || completed.wait(5000)) && !completed.first().first().toBool();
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

void PreflightCheckTest::_positionChecks_data()
{
    QTest::addColumn<QJsonObject>("position");
    QTest::addColumn<QString>("expected");
    const QJsonObject original = snapshot().value(QStringLiteral("position")).toObject();
    QTest::newRow("valid") << original << QStringLiteral("passed");
    QTest::newRow("missing") << QJsonObject() << QStringLiteral("incomplete");
    for (int code : {0, 1, 2, 3, 4, 5, 6, 7, 8, 9}) {
        QJsonObject position = original;
        QJsonObject gps = position.value(QStringLiteral("gps")).toObject();
        QJsonObject facts = gps.value(QStringLiteral("facts")).toObject();
        facts.insert(QStringLiteral("lock"), fact(code));
        gps.insert(QStringLiteral("facts"), facts);
        position.insert(QStringLiteral("gps"), gps);
        QTest::newRow(qPrintable(QStringLiteral("fix-%1").arg(code))) << position
            << (code < 3 ? QStringLiteral("blocked") : code == 7 || code == 9 ? QStringLiteral("incomplete") : QStringLiteral("passed"));
    }
    for (const QString &field : {QStringLiteral("coordinate"), QStringLiteral("lock")}) {
        QJsonObject position = original;
        QJsonObject gps = position.value(QStringLiteral("gps")).toObject();
        QJsonObject facts = gps.value(QStringLiteral("facts")).toObject();
        QJsonObject value = field == QStringLiteral("coordinate") ? position.value(field).toObject() : facts.value(field).toObject();
        value.insert(QStringLiteral("freshness"), QJsonObject{{QStringLiteral("state"), QStringLiteral("stale")}, {QStringLiteral("ageMs"), 5001}});
        if (field == QStringLiteral("coordinate")) position.insert(field, value);
        else {
            facts.insert(field, value);
            gps.insert(QStringLiteral("facts"), facts);
            position.insert(QStringLiteral("gps"), gps);
        }
        QTest::newRow(qPrintable(QStringLiteral("stale-%1").arg(field))) << position << QStringLiteral("incomplete");
    }
    QJsonObject position = original;
    QJsonObject coordinate = position.value(QStringLiteral("coordinate")).toObject();
    QJsonObject value = coordinate.value(QStringLiteral("rawValue")).toObject();
    value.insert(QStringLiteral("latitude"), 91);
    coordinate.insert(QStringLiteral("rawValue"), value);
    position.insert(QStringLiteral("coordinate"), coordinate);
    QTest::newRow("invalid-coordinate") << position << QStringLiteral("incomplete");
}

void PreflightCheckTest::_positionChecks()
{
    QFETCH(QJsonObject, position);
    QFETCH(QString, expected);
    QJsonObject input = snapshot();
    input.insert(QStringLiteral("position"), position);
    const QJsonObject check = reportItem(PreflightCheckEngine::evaluate(input, PreflightCheckEngine::Profile()), QStringLiteral("position"));
    QCOMPARE(check.value(QStringLiteral("status")).toString(), expected);
    QVERIFY(!check.value(QStringLiteral("evidence")).toArray().isEmpty());
}

void PreflightCheckTest::_positionSnapshotAdapter()
{
    _connectMockLink();
    QVERIFY(providePositionTelemetry(_vehicle, _mockLink));
    const auto position = [this] { return AIDiagnosticContextBuilder::buildPreflightSnapshot(_vehicle).value(QStringLiteral("position")).toObject(); };
    QCOMPARE(position().value(QStringLiteral("source")).toString(), QStringLiteral("MAVLink GLOBAL_POSITION_INT"));
    const QJsonObject first = position().value(QStringLiteral("coordinate")).toObject();
    QVERIFY(first.value(QStringLiteral("available")).toBool());
    QSignalSpy changed(_vehicle, &Vehicle::coordinateChanged);
    QTest::qSleep(20);
    QVERIFY(providePositionTelemetry(_vehicle, _mockLink));
    QCOMPARE(changed.count(), 0); // Stationary telemetry must still refresh the receipt.
    QVERIFY(position().value(QStringLiteral("coordinate")).toObject().value(QStringLiteral("freshness")).toObject().value(QStringLiteral("receivedAtUtc"))
        != first.value(QStringLiteral("freshness")).toObject().value(QStringLiteral("receivedAtUtc")));
    mavlink_message_t message{};
    mavlink_global_position_int_t invalid{};
    mavlink_msg_global_position_int_encode(_vehicle->id(), MAV_COMP_ID_AUTOPILOT1, &message, &invalid);
    QVERIFY(receiveTelemetry(_vehicle, _mockLink, message));
    QVERIFY(!position().value(QStringLiteral("coordinate")).toObject().value(QStringLiteral("available")).toBool());
}

void PreflightCheckTest::_homeChecks_data()
{
    QTest::addColumn<QJsonObject>("home");
    QTest::addColumn<QString>("expected");
    const QJsonObject original = snapshot().value(QStringLiteral("home")).toObject();
    QTest::newRow("valid") << original << QStringLiteral("passed");
    QTest::newRow("missing") << QJsonObject() << QStringLiteral("incomplete");
    for (const QString &field : {QStringLiteral("vehicleId"), QStringLiteral("source"), QStringLiteral("matchesVehicleHome")}) {
        QJsonObject home = original;
        home.remove(field);
        QTest::newRow(qPrintable(QStringLiteral("missing-%1").arg(field))) << home << QStringLiteral("incomplete");
    }
    QJsonObject home = original;
    home.insert(QStringLiteral("source"), QStringLiteral("Plan home"));
    QTest::newRow("planned-home") << home << QStringLiteral("incomplete");
    home = original;
    home.insert(QStringLiteral("vehicleId"), 99);
    QTest::newRow("different-aircraft") << home << QStringLiteral("incomplete");
    for (const QString &field : {QStringLiteral("available"), QStringLiteral("valueValid"), QStringLiteral("freshness"), QStringLiteral("rawValue")}) {
        home = original;
        QJsonObject coordinate = home.value(QStringLiteral("coordinate")).toObject();
        coordinate.remove(field);
        home.insert(QStringLiteral("coordinate"), coordinate);
        QTest::newRow(qPrintable(QStringLiteral("coordinate-%1").arg(field))) << home << QStringLiteral("incomplete");
    }
}

void PreflightCheckTest::_homeChecks()
{
    QFETCH(QJsonObject, home);
    QFETCH(QString, expected);
    QJsonObject input = snapshot();
    input.insert(QStringLiteral("home"), home);
    QCOMPARE(reportItem(PreflightCheckEngine::evaluate(input, PreflightCheckEngine::Profile()), QStringLiteral("home"))
        .value(QStringLiteral("status")).toString(), expected);
}

void PreflightCheckTest::_homeSnapshotAdapter()
{
    _connectMockLink();
    QVERIFY(provideHomeTelemetry(_vehicle, _mockLink));
    const auto captureHome = [this] { return AIDiagnosticContextBuilder::buildPreflightSnapshot(_vehicle).value(QStringLiteral("home")).toObject(); };
    const QJsonObject home = captureHome();
    QVERIFY(home.value(QStringLiteral("matchesVehicleHome")).toBool());
    QCOMPARE(home.value(QStringLiteral("coordinate")).toObject().value(QStringLiteral("rawValue")).toObject().value(QStringLiteral("altitude")).toDouble(), 100.0);
    QSignalSpy changed(_vehicle, &Vehicle::homePositionChanged);
    QVERIFY(provideHomeTelemetry(_vehicle, _mockLink));
    QCOMPARE(changed.count(), 0);
    PreflightCheckController controller;
    controller._resultCurrent = true;
    QVERIFY(provideHomeTelemetry(_vehicle, _mockLink, 374229999));
    QVERIFY(!controller.resultCurrent());

    mavlink_home_position_t otherComponentHome{};
    otherComponentHome.latitude = 374239999;
    otherComponentHome.longitude = -1220840575;
    mavlink_message_t message{};
    mavlink_msg_home_position_encode(_vehicle->id(), MAV_COMP_ID_CAMERA, &message, &otherComponentHome);
    QVERIFY(receiveTelemetry(_vehicle, _mockLink, message));
    QVERIFY(!captureHome().value(QStringLiteral("matchesVehicleHome")).toBool());
    QCOMPARE(_vehicle->reportedHomePosition().latitude(), 37.4229999);
}

void PreflightCheckTest::_missionRoute()
{
    const auto missionStatus = [](const QJsonObject &mission) {
        QJsonObject input = snapshot();
        input.insert(QStringLiteral("mission"), mission);
        return PreflightCheckEngine::evaluate(input, PreflightCheckEngine::Profile());
    };
    QJsonObject mission = snapshot().value(QStringLiteral("mission")).toObject();
    QCOMPARE(reportItem(missionStatus(mission), QStringLiteral("mission")).value(QStringLiteral("status")).toString(), QStringLiteral("passed"));

    mission.insert(QStringLiteral("vehicleId"), 99);
    QCOMPARE(reportItem(missionStatus(mission), QStringLiteral("mission")).value(QStringLiteral("status")).toString(), QStringLiteral("incomplete"));
    mission = snapshot().value(QStringLiteral("mission")).toObject();
    mission.remove(QStringLiteral("inProgress"));
    QCOMPARE(reportItem(missionStatus(mission), QStringLiteral("mission")).value(QStringLiteral("status")).toString(), QStringLiteral("incomplete"));

    mission = snapshot().value(QStringLiteral("mission")).toObject();
    mission.insert(QStringLiteral("syncComplete"), false);
    mission.insert(QStringLiteral("syncState"), QStringLiteral("in_progress"));
    mission.insert(QStringLiteral("inProgress"), true);
    QCOMPARE(reportItem(missionStatus(mission), QStringLiteral("mission")).value(QStringLiteral("status")).toString(), QStringLiteral("incomplete"));

    mission.insert(QStringLiteral("syncState"), QStringLiteral("failed"));
    mission.insert(QStringLiteral("inProgress"), false);
    QCOMPARE(reportItem(missionStatus(mission), QStringLiteral("mission")).value(QStringLiteral("status")).toString(), QStringLiteral("incomplete"));

    mission = snapshot().value(QStringLiteral("mission")).toObject();
    mission.insert(QStringLiteral("itemCount"), 0);
    QCOMPARE(reportItem(missionStatus(mission), QStringLiteral("mission")).value(QStringLiteral("status")).toString(), QStringLiteral("incomplete"));

    mission = snapshot().value(QStringLiteral("mission")).toObject();
    mission.insert(QStringLiteral("hasNavigationItem"), false);
    QCOMPARE(reportItem(missionStatus(mission), QStringLiteral("mission")).value(QStringLiteral("status")).toString(), QStringLiteral("incomplete"));

    mission = snapshot().value(QStringLiteral("mission")).toObject();
    mission.insert(QStringLiteral("hasTakeoff"), false);
    mission.insert(QStringLiteral("hasLand"), false);
    const QJsonObject warningReport = missionStatus(mission);
    QCOMPARE(reportItem(warningReport, QStringLiteral("mission")).value(QStringLiteral("status")).toString(), QStringLiteral("warning"));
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
    QCOMPARE(summary.value(QStringLiteral("passedCount")).toInt(), 6);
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
    input.insert(QStringLiteral("batteries"), AIDiagnosticContextBuilder::buildPreflightSnapshot(&vehicle).value(QStringLiteral("batteries")));
    const QJsonObject report = PreflightCheckEngine::evaluate(input, PreflightCheckEngine::Profile());
    QCOMPARE(firstStatus(report), QStringLiteral("passed"));
    const QJsonArray values = report.value(QStringLiteral("items")).toArray().first().toObject().value(QStringLiteral("evidence")).toArray();
    QCOMPARE(values.at(1).toObject().value(QStringLiteral("value")).toDouble(), 22.2);
    QVERIFY(!values.at(0).toObject().value(QStringLiteral("freshness")).toObject().value(QStringLiteral("receivedAtUtc")).toString().isEmpty());
}

void PreflightCheckTest::_missionSnapshotAdapter()
{
    _connectMockLink();
    const QJsonObject emptyMission = AIDiagnosticContextBuilder::buildPreflightSnapshot(_vehicle).value(QStringLiteral("mission")).toObject();
    QVERIFY(emptyMission.value(QStringLiteral("syncComplete")).toBool());
    QVERIFY(!emptyMission.value(QStringLiteral("available")).toBool());
    QCOMPARE(emptyMission.value(QStringLiteral("itemCount")).toInt(), 0);
    QVERIFY(provideMissionRoute(_vehicle));
    const QJsonObject mission = AIDiagnosticContextBuilder::buildPreflightSnapshot(_vehicle).value(QStringLiteral("mission")).toObject();
    QVERIFY(mission.value(QStringLiteral("available")).toBool());
    QVERIFY(mission.value(QStringLiteral("syncComplete")).toBool());
    QCOMPARE(mission.value(QStringLiteral("itemCount")).toInt(), 3);
    QVERIFY(mission.value(QStringLiteral("hasNavigationItem")).toBool());
    QVERIFY(mission.value(QStringLiteral("hasTakeoff")).toBool());
    QVERIFY(mission.value(QStringLiteral("hasLand")).toBool());
    const QJsonArray items = mission.value(QStringLiteral("items")).toArray();
    QCOMPARE(items.size(), 3);
    QCOMPARE(items.first().toObject().value(QStringLiteral("command")).toInt(), int(MAV_CMD_NAV_TAKEOFF));
    QCOMPARE(items.at(1).toObject().value(QStringLiteral("coordinate")).toObject().value(QStringLiteral("altitude")).toDouble(), 20.0);
}

void PreflightCheckTest::_missionSyncStatus()
{
    _connectMockLink();
    MissionManager *manager = _vehicle->missionManager();
    QVERIFY(provideMissionRoute(_vehicle));
    QVERIFY(manager->missionSyncComplete());

    // A failed upload can retain the previous local list. It must not pass checks.
    _mockLink->setMissionItemFailureMode(MockLinkMissionItemHandler::FailWriteRequest0ErrorAck, MAV_MISSION_ERROR);
    QSignalSpy uploaded(manager, &MissionManager::sendComplete);
    QVERIFY(!provideMissionRoute(_vehicle));
    QCOMPARE(uploaded.count(), 1);
    QVERIFY(uploaded.first().first().toBool());
    QCOMPARE(manager->missionItems().size(), 3);
    QVERIFY(manager->missionSyncFailed());
    QVERIFY(!manager->missionSyncComplete());
    QJsonObject mission = AIDiagnosticContextBuilder::buildPreflightSnapshot(_vehicle).value(QStringLiteral("mission")).toObject();
    QCOMPARE(mission.value(QStringLiteral("syncState")).toString(), QStringLiteral("failed"));
    QVERIFY(!mission.value(QStringLiteral("available")).toBool());

    _mockLink->setMissionItemFailureMode(MockLinkMissionItemHandler::FailNone, MAV_MISSION_ERROR);
    QVERIFY(provideMissionRoute(_vehicle));

    // Read failure still emits newMissionItemsAvailable; verify it stays invalid.
    _mockLink->setMissionItemFailureMode(MockLinkMissionItemHandler::FailReadRequest0ErrorAck, MAV_MISSION_ERROR);
    QSignalSpy loaded(manager, &MissionManager::newMissionItemsAvailable);
    manager->loadFromVehicle();
    QVERIFY(manager->inProgress());
    QVERIFY(!manager->missionSyncComplete());
    QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 5000);
    QVERIFY(manager->missionSyncFailed());
    QVERIFY(!manager->missionSyncComplete());
    QCOMPARE(manager->missionItems().size(), 0);

    _mockLink->setMissionItemFailureMode(MockLinkMissionItemHandler::FailNone, MAV_MISSION_ERROR);
    manager->loadFromVehicle();
    QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 2, 5000);
    QVERIFY(!manager->missionSyncFailed());
    QVERIFY(manager->missionSyncComplete());
    mission = AIDiagnosticContextBuilder::buildPreflightSnapshot(_vehicle).value(QStringLiteral("mission")).toObject();
    QVERIFY(mission.value(QStringLiteral("available")).toBool());
    QCOMPARE(mission.value(QStringLiteral("itemCount")).toInt(), 3);
}

void PreflightCheckTest::_missionUploadInvalidatesResult()
{
    _connectMockLink();
    QVERIFY(provideMissionRoute(_vehicle));
    events::HealthAndArmingChecks::Results checks;
    _vehicle->healthAndArmingCheckReport()->setModeGroups(0, 0);
    _vehicle->healthAndArmingCheckReport()->update(MAV_COMP_ID_AUTOPILOT1, checks, 0);
    provideCompleteBatteryTelemetry(_vehicle);
    QVERIFY(providePositionTelemetry(_vehicle, _mockLink));
    QVERIFY(provideHomeTelemetry(_vehicle, _mockLink));
    PreflightCheckController controller;
    controller.startCheck();
    QVERIFY(!controller.busy());
    QVERIFY(controller.resultCurrent());
    const QVariantMap original = controller.report();

    // Even an identical replacement route requires a new preflight check.
    QVERIFY(provideMissionRoute(_vehicle));
    QVERIFY(!controller.resultCurrent());
    QCOMPARE(controller.report(), original);
    QCOMPARE(controller.reportHistory().first().toMap(), original);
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

void PreflightCheckTest::_missionPermission_data()
{
    QTest::addColumn<QString>("field");
    QTest::addColumn<QJsonValue>("value");
    QTest::addColumn<QString>("expected");
    QTest::newRow("allowed") << QStringLiteral("canStartMission") << QJsonValue(true) << QStringLiteral("passed");
    QTest::newRow("refused") << QStringLiteral("canStartMission") << QJsonValue(false) << QStringLiteral("blocked");
    QTest::newRow("unknown") << QStringLiteral("canStartMission") << QJsonValue(QJsonValue::Null) << QStringLiteral("incomplete");
    QTest::newRow("invalid-type") << QStringLiteral("canStartMission") << QJsonValue(1) << QStringLiteral("incomplete");
    QTest::newRow("unknown-group") << QStringLiteral("canStartMissionAvailable") << QJsonValue(false) << QStringLiteral("incomplete");
    QTest::newRow("unknown-mode") << QStringLiteral("modeGroup") << QJsonValue(QJsonValue::Null) << QStringLiteral("incomplete");
    QTest::newRow("wrong-mode") << QStringLiteral("flightMode") << QJsonValue(QStringLiteral("Stabilized")) << QStringLiteral("incomplete");
    QTest::newRow("invalid-cache") << QStringLiteral("cacheValid") << QJsonValue(false) << QStringLiteral("incomplete");
    QTest::newRow("unsupported") << QStringLiteral("supported") << QJsonValue(false) << QStringLiteral("incomplete");
    QTest::newRow("missing-report") << QStringLiteral("available") << QJsonValue(false) << QStringLiteral("incomplete");
}

void PreflightCheckTest::_missionPermission()
{
    QFETCH(QString, field);
    QFETCH(QJsonValue, value);
    QFETCH(QString, expected);
    QJsonObject input = snapshot();
    QJsonObject health = input.value(QStringLiteral("healthAndArmingCheckReport")).toObject();
    health.insert(field, value);
    input.insert(QStringLiteral("healthAndArmingCheckReport"), health);
    QCOMPARE(reportItem(PreflightCheckEngine::evaluate(input, PreflightCheckEngine::Profile()), QStringLiteral("missionPermission"))
        .value(QStringLiteral("status")).toString(), expected);
}

void PreflightCheckTest::_missionPermissionAdapter()
{
    _connectMockLink();
    HealthAndArmingCheckReport *report = _vehicle->healthAndArmingCheckReport();
    report->setModeGroups(1, 2);
    for (bool allowed : {true, false}) {
        report->update(MAV_COMP_ID_AUTOPILOT1, permissionResults(allowed), 0);
        const QJsonObject json = AIDiagnosticContextBuilder::buildHealthAndArmingCheckReport(_vehicle);
        QVERIFY(json.value(QStringLiteral("canArm")).toBool());
        QVERIFY(json.value(QStringLiteral("canTakeoff")).toBool());
        QVERIFY(json.value(QStringLiteral("canStartMissionAvailable")).toBool());
        QCOMPARE(json.value(QStringLiteral("canStartMission")).toBool(), allowed);
        QJsonObject input = snapshot();
        QJsonObject core = input.value(QStringLiteral("core")).toObject();
        core.insert(QStringLiteral("flightMode"), _vehicle->flightMode());
        input.insert(QStringLiteral("core"), core);
        input.insert(QStringLiteral("healthAndArmingCheckReport"), json);
        QCOMPARE(reportItem(PreflightCheckEngine::evaluate(input, PreflightCheckEngine::Profile()), QStringLiteral("missionPermission"))
            .value(QStringLiteral("status")).toString(), allowed ? QStringLiteral("passed") : QStringLiteral("blocked"));
    }
    report->setModeGroups(1, 3);
    const QJsonObject unknown = AIDiagnosticContextBuilder::buildHealthAndArmingCheckReport(_vehicle);
    QVERIFY(!unknown.value(QStringLiteral("canStartMissionAvailable")).toBool());
    QVERIFY(unknown.value(QStringLiteral("canStartMission")).isNull());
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
    QVERIFY(report->missionCheckAvailable());
    QJsonObject missionJson = AIDiagnosticContextBuilder::buildHealthAndArmingCheckReport(&vehicle);
    QVERIFY(missionJson.value(QStringLiteral("canStartMissionAvailable")).toBool());
    QVERIFY(missionJson.value(QStringLiteral("canStartMission")).isBool());
    const QDateTime decodedAt = report->lastReportDecodedAtUtc();
    report->update(MAV_COMP_ID_AUTOPILOT1, checks, 1, false);
    QCOMPARE(report->lastReportDecodedAtUtc(), decodedAt);
    QCOMPARE(report->currentModeGroup(), 1);
    report->setModeGroups(2, 2);
    QVERIFY(!report->takeoffCheckAvailable());
    QVERIFY(!report->missionCheckAvailable());
    report->invalidate();
    QVERIFY(!report->canArm());
    QVERIFY(!report->canTakeoff());
    QJsonObject json = AIDiagnosticContextBuilder::buildHealthAndArmingCheckReport(&vehicle);
    QVERIFY(json.value(QStringLiteral("supported")).toBool());
    QVERIFY(!json.value(QStringLiteral("available")).toBool());
    QVERIFY(json.value(QStringLiteral("canArm")).isNull());
    QVERIFY(json.value(QStringLiteral("canTakeoff")).isNull());
    QVERIFY(!json.value(QStringLiteral("canStartMissionAvailable")).toBool());
    QVERIFY(json.value(QStringLiteral("canStartMission")).isNull());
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
    QVERIFY(_vehicle->missionManager()->missionSyncComplete());
    QVERIFY(providePositionTelemetry(_vehicle, _mockLink));
    QVERIFY(provideHomeTelemetry(_vehicle, _mockLink));
    _mockLink->setCommLost(true);
    QTRY_VERIFY_WITH_TIMEOUT(_vehicle->vehicleLinkManager()->communicationLost(), 7000);
    QVERIFY(!report->valid());
    QVERIFY(!_vehicle->missionManager()->missionSyncComplete());
    QVERIFY(_vehicle->coordinateAgeMsecs() < 0);
    QVERIFY(!_vehicle->homePositionReceivedAt().isValid());
    QVERIFY(!AIDiagnosticContextBuilder::buildPreflightSnapshot(_vehicle).value(QStringLiteral("home")).toObject()
        .value(QStringLiteral("coordinate")).toObject().value(QStringLiteral("available")).toBool());
}

void PreflightCheckTest::_manualCheckWithoutVehicle()
{
    PreflightCheckController controller;
    controller._bindVehicle(nullptr);
    controller.startCheck();
    QVERIFY(!controller.busy());
    QVERIFY(!controller.canCheck());
    QVERIFY(!controller.resultCurrent());
    const QVariantMap report = controller.report();
    QVERIFY(!report.value(QStringLiteral("checkId")).toString().isEmpty());
    QCOMPARE(report.value(QStringLiteral("summary")).toMap().value(QStringLiteral("incompleteCount")).toInt(), 6);
    QCOMPARE(controller.reportHistory().size(), 1);
    QCOMPARE(report.value(QStringLiteral("profile")).toMap().value(QStringLiteral("minimumBatteryPercent")).toDouble(), 40.0);
}

void PreflightCheckTest::_manualCheckTimeoutAndHistory()
{
    _connectMockLink();
    PreflightCheckController controller;
    controller._dataWaitTimeoutMs = 30;
    QSignalSpy reports(&controller, &PreflightCheckController::reportChanged);
    controller.startCheck();
    QVERIFY(controller.busy());
    QElapsedTimer captureDuration;
    captureDuration.start();
    const QJsonObject captured = controller._capture();
    QVERIFY(captureDuration.elapsed() < 500);
    QVERIFY(!captured.contains(QStringLiteral("factGroups")));
    QTRY_COMPARE_WITH_TIMEOUT(reports.count(), 1, 1500);
    QVERIFY(!controller.busy());
    const QVariantMap first = controller.report();
    QVERIFY(first.value(QStringLiteral("collectionTimedOut")).toBool());
    QCOMPARE(first.value(QStringLiteral("summary")).toMap().value(QStringLiteral("status")).toString(), QStringLiteral("incomplete"));
    controller.setMinimumBatteryPercent(60);
    QVERIFY(!controller.resultCurrent());
    controller.startCheck();
    QTRY_COMPARE_WITH_TIMEOUT(reports.count(), 2, 1500);
    QVERIFY(first.value(QStringLiteral("checkId")) != controller.report().value(QStringLiteral("checkId")));
    QCOMPARE(controller.reportHistory().size(), 2);
    QCOMPARE(controller.reportHistory().first().toMap(), first);
    QCOMPARE(controller.report().value(QStringLiteral("profile")).toMap().value(QStringLiteral("minimumBatteryPercent")).toDouble(), 60.0);
    controller.setMinimumBatteryPercent(-1);
    QCOMPARE(controller.minimumBatteryPercent(), 60.0);
}

void PreflightCheckTest::_manualCheckCancelAndVehicleSwitch()
{
    _connectMockLink();
    PreflightCheckController controller;
    QSignalSpy reports(&controller, &PreflightCheckController::reportChanged);
    controller.startCheck();
    QVERIFY(controller.busy());
    controller.cancel();
    QVERIFY(!controller.busy());
    controller.startCheck();
    QVERIFY(controller.busy());
    controller._bindVehicle(nullptr);
    QVERIFY(!controller.busy());
    QTest::qWait(300);
    QCOMPARE(reports.count(), 0);
    QVERIFY(controller.report().isEmpty());
}

void PreflightCheckTest::_manualCheckAcceptsArrivingHealthReport()
{
    _connectMockLink();
    QVERIFY(provideMissionRoute(_vehicle));
    PreflightCheckController controller;
    controller.startCheck();
    QVERIFY(controller.busy());
    events::HealthAndArmingChecks::Results checks;
    _vehicle->healthAndArmingCheckReport()->setModeGroups(0, 0);
    _vehicle->healthAndArmingCheckReport()->update(MAV_COMP_ID_AUTOPILOT1, checks, 0);
    provideCompleteBatteryTelemetry(_vehicle);
    QVERIFY(providePositionTelemetry(_vehicle, _mockLink));
    QVERIFY(provideHomeTelemetry(_vehicle, _mockLink));
    controller._sample();
    QVERIFY(!controller.busy());
    const QVariantMap result = controller.report();
    QVERIFY(!result.value(QStringLiteral("collectionTimedOut")).toBool());
    QCOMPARE(result.value(QStringLiteral("summary")).toMap().value(QStringLiteral("status")).toString(), QStringLiteral("blocked"));
    QCOMPARE(result.value(QStringLiteral("items")).toList().last().toMap().value(QStringLiteral("id")).toString(), QStringLiteral("health"));
    QVERIFY(controller.resultCurrent());
}

void PreflightCheckTest::_manualResultInvalidationPreservesEvidence()
{
    _connectMockLink();
    QVERIFY(provideMissionRoute(_vehicle));
    events::HealthAndArmingChecks::Results checks;
    _vehicle->healthAndArmingCheckReport()->setModeGroups(0, 0);
    _vehicle->healthAndArmingCheckReport()->update(MAV_COMP_ID_AUTOPILOT1, checks, 0);
    provideCompleteBatteryTelemetry(_vehicle);
    QVERIFY(providePositionTelemetry(_vehicle, _mockLink));
    QVERIFY(provideHomeTelemetry(_vehicle, _mockLink));
    PreflightCheckController controller;
    controller.startCheck();
    QVERIFY(!controller.busy());
    QVERIFY(controller.resultCurrent());
    const QVariantMap original = controller.report();
    _vehicle->healthAndArmingCheckReport()->invalidate();
    controller._sample();
    QVERIFY(!controller.resultCurrent());
    QCOMPARE(controller.report(), original);
    QCOMPARE(controller.reportHistory().first().toMap(), original);
}

void PreflightCheckTest::_missionReadinessStates()
{
    _connectMockLink();
    QVERIFY(provideMissionRoute(_vehicle));
    provideCompleteBatteryTelemetry(_vehicle);
    QVERIFY(providePositionTelemetry(_vehicle, _mockLink));
    QVERIFY(provideHomeTelemetry(_vehicle, _mockLink));
    _vehicle->healthAndArmingCheckReport()->setModeGroups(1, 2);
    _vehicle->healthAndArmingCheckReport()->update(MAV_COMP_ID_AUTOPILOT1, permissionResults(true), 0);
    FlightTaskService service;
    PreflightCheckController *controller = service.preflight();
    QSignalSpy changes(&service, &FlightTaskService::missionReadinessChanged);
    QCOMPARE(service.missionReadiness().value(QStringLiteral("state")).toString(), QStringLiteral("unchecked"));
    QVERIFY(!service.canConfirmMission());
    controller->startCheck();
    QVERIFY(!controller->busy());
    QCOMPARE(service.missionReadiness().value(QStringLiteral("state")).toString(), QStringLiteral("ready"));
    QVERIFY(service.canConfirmMission());
    QVERIFY(changes.count() > 0);
    QVERIFY(service.missionReadiness().value(QStringLiteral("reasons")).toStringList().isEmpty());
    QVERIFY(!service.missionReadiness().value(QStringLiteral("completePreflight")).toBool());

    // The report remains historical evidence when a critical state changes.
    const QVariantMap passedReport = controller->report();
    _vehicle->healthAndArmingCheckReport()->update(MAV_COMP_ID_AUTOPILOT1, permissionResults(false), 0);
    QVERIFY(!service.canConfirmMission());
    QVERIFY(!controller->resultCurrent());
    QCOMPARE(controller->report(), passedReport);
    controller->startCheck();
    QCOMPARE(service.missionReadiness().value(QStringLiteral("state")).toString(), QStringLiteral("blocked"));
    QVERIFY(!service.missionReadiness().value(QStringLiteral("reasons")).toStringList().isEmpty());

    // A collection timeout is incomplete, and a cancelled recheck cannot revive it.
    _vehicle->healthAndArmingCheckReport()->invalidate();
    controller->_dataWaitTimeoutMs = 0;
    controller->startCheck();
    QCOMPARE(service.missionReadiness().value(QStringLiteral("state")).toString(), QStringLiteral("incomplete"));
    controller->_dataWaitTimeoutMs = 10000;
    controller->startCheck();
    QCOMPARE(service.missionReadiness().value(QStringLiteral("state")).toString(), QStringLiteral("checking"));
    QVERIFY(!service.canConfirmMission());
    controller->cancel();
    QVERIFY(!service.canConfirmMission());
    QCOMPARE(service.missionReadiness().value(QStringLiteral("state")).toString(), QStringLiteral("expired"));
    // A route without an end action remains a warning, even when its other checks pass.
    _vehicle->healthAndArmingCheckReport()->update(MAV_COMP_ID_AUTOPILOT1, permissionResults(true), 0);
    controller->_dataWaitTimeoutMs = 0;
    _vehicle->missionManager()->missionItems().last()->setCommand(MAV_CMD_NAV_WAYPOINT);
    controller->startCheck();
    QCOMPARE(service.missionReadiness().value(QStringLiteral("state")).toString(), QStringLiteral("warning"));
    QVERIFY(!service.canConfirmMission());
}

void PreflightCheckTest::_missionReadinessInvalidation_data()
{
    QTest::addColumn<QString>("change");
    for (const QString &change : {QStringLiteral("battery"), QStringLiteral("gps"), QStringLiteral("position"), QStringLiteral("home"),
        QStringLiteral("health"), QStringLiteral("permission"), QStringLiteral("mode"), QStringLiteral("mission"),
        QStringLiteral("mission-parameters"), QStringLiteral("threshold"), QStringLiteral("armed"), QStringLiteral("vehicle"), QStringLiteral("disconnect"), QStringLiteral("stale")}) {
        QTest::newRow(qPrintable(change)) << change;
    }
}

void PreflightCheckTest::_missionReadinessInvalidation()
{
    QFETCH(QString, change);
    _connectMockLink();
    QVERIFY(provideMissionRoute(_vehicle));
    provideCompleteBatteryTelemetry(_vehicle);
    QVERIFY(providePositionTelemetry(_vehicle, _mockLink));
    QVERIFY(provideHomeTelemetry(_vehicle, _mockLink));
    _vehicle->healthAndArmingCheckReport()->setModeGroups(1, 2);
    _vehicle->healthAndArmingCheckReport()->update(MAV_COMP_ID_AUTOPILOT1, permissionResults(true), 0);
    PreflightCheckController controller;
    if (change == QStringLiteral("stale")) controller._profile.maximumTelemetryAgeMs = 100;
    controller.startCheck();
    QVERIFY(!controller.busy());
    QVERIFY(controller.canConfirmMission());
    const QVariantMap original = controller.report();
    QSignalSpy changed(&controller, &PreflightCheckController::missionReadinessChanged);
    if (change == QStringLiteral("battery")) {
        mavlink_battery_status_t battery{};
        battery.id = qobject_cast<FactGroup*>(_vehicle->batteries()->get(0))->getFact(QStringLiteral("id"))->rawValue().toInt();
        battery.battery_remaining = 20;
        battery.charge_state = MAV_BATTERY_CHARGE_STATE_OK;
        std::fill(std::begin(battery.voltages), std::end(battery.voltages), UINT16_MAX);
        battery.voltages[0] = 22200;
        mavlink_message_t message{};
        mavlink_msg_battery_status_encode(_vehicle->id(), MAV_COMP_ID_AUTOPILOT1, &message, &battery);
        QVERIFY(receiveTelemetry(_vehicle, _mockLink, message));
    } else if (change == QStringLiteral("gps")) {
        mavlink_gps_raw_int_t gps{};
        gps.fix_type = GPS_FIX_TYPE_2D_FIX;
        mavlink_message_t message{};
        mavlink_msg_gps_raw_int_encode(_vehicle->id(), MAV_COMP_ID_AUTOPILOT1, &message, &gps);
        QVERIFY(receiveTelemetry(_vehicle, _mockLink, message));
    } else if (change == QStringLiteral("position")) {
        mavlink_global_position_int_t position{};
        mavlink_message_t message{};
        mavlink_msg_global_position_int_encode(_vehicle->id(), MAV_COMP_ID_AUTOPILOT1, &message, &position);
        QVERIFY(receiveTelemetry(_vehicle, _mockLink, message));
    } else if (change == QStringLiteral("home")) {
        QVERIFY(provideHomeTelemetry(_vehicle, _mockLink, 374229999));
    } else if (change == QStringLiteral("health")) {
        _vehicle->healthAndArmingCheckReport()->invalidate();
    } else if (change == QStringLiteral("permission")) {
        _vehicle->healthAndArmingCheckReport()->update(MAV_COMP_ID_AUTOPILOT1, permissionResults(false), 0);
    } else if (change == QStringLiteral("mode")) {
        mavlink_heartbeat_t heartbeat{};
        heartbeat.base_mode = MAV_MODE_FLAG_CUSTOM_MODE_ENABLED;
        heartbeat.custom_mode = static_cast<uint32_t>(PX4_CUSTOM_MAIN_MODE_ALTCTL) << 16;
        mavlink_message_t message{};
        mavlink_msg_heartbeat_encode(_vehicle->id(), MAV_COMP_ID_AUTOPILOT1, &message, &heartbeat);
        QVERIFY(receiveTelemetry(_vehicle, _mockLink, message));
    } else if (change == QStringLiteral("mission")) {
        QVERIFY(provideMissionRoute(_vehicle)); // An identical re-upload also invalidates readiness.
    } else if (change == QStringLiteral("mission-parameters")) {
        // A changed command parameter must be caught even with unchanged coordinates and count.
        _vehicle->missionManager()->missionItems().at(1)->setParam2(8);
    } else if (change == QStringLiteral("threshold")) {
        controller.setMinimumBatteryPercent(90);
    } else if (change == QStringLiteral("armed")) {
        mavlink_heartbeat_t heartbeat{};
        heartbeat.base_mode = MAV_MODE_FLAG_SAFETY_ARMED;
        mavlink_message_t message{};
        mavlink_msg_heartbeat_encode(_vehicle->id(), MAV_COMP_ID_AUTOPILOT1, &message, &heartbeat);
        QVERIFY(receiveTelemetry(_vehicle, _mockLink, message));
        QVERIFY(_vehicle->armed());
    } else if (change == QStringLiteral("vehicle")) {
        controller._bindVehicle(nullptr);
    } else if (change == QStringLiteral("disconnect")) {
        _disconnectMockLink();
    } else if (change == QStringLiteral("stale")) {
        QTest::qSleep(120); // No timer/event processing: the getter must revalidate by itself.
        QVERIFY(controller.resultCurrent());
    }
    QVERIFY(!controller.canConfirmMission());
    QVERIFY(!controller.missionReadiness().value(QStringLiteral("reasons")).toStringList().isEmpty());
    controller._sample();
    QVERIFY(!controller.resultCurrent());
    QVERIFY(changed.count() > 0);
    QCOMPARE(controller.report(), original);
    QCOMPARE(controller.reportHistory().first().toMap(), original);
}

void PreflightCheckTest::_missionReadinessRequiresRecheck()
{
    _connectMockLink();
    QVERIFY(provideMissionRoute(_vehicle));
    _vehicle->healthAndArmingCheckReport()->setModeGroups(1, 2);
    _vehicle->healthAndArmingCheckReport()->update(MAV_COMP_ID_AUTOPILOT1, permissionResults(true), 0);
    provideCompleteBatteryTelemetry(_vehicle);
    QVERIFY(providePositionTelemetry(_vehicle, _mockLink));
    QVERIFY(provideHomeTelemetry(_vehicle, _mockLink));
    PreflightCheckController controller;
    controller.startCheck();
    QVERIFY(controller.canConfirmMission());
    const QVariantMap original = controller.report();
    _vehicle->healthAndArmingCheckReport()->invalidate();
    QVERIFY(!controller.canConfirmMission());
    _vehicle->healthAndArmingCheckReport()->update(MAV_COMP_ID_AUTOPILOT1, permissionResults(true), 0);
    QVERIFY(!controller.canConfirmMission()); // Recovering telemetry alone does not revive the saved report.
    controller.startCheck();
    QVERIFY(controller.canConfirmMission());
    QVERIFY(controller.report().value(QStringLiteral("checkId")) != original.value(QStringLiteral("checkId")));
    QCOMPARE(controller.reportHistory().size(), 2);
}

void PreflightCheckTest::_applicationOwnedServiceAutoChecks()
{
    _connectMockLink();
    FlightTaskService service;
    service.preflight()->_dataWaitTimeoutMs = 30;
    QSignalSpy reports(service.preflight(), &PreflightCheckController::reportChanged);
    QTRY_COMPARE_WITH_TIMEOUT(reports.count(), 1, 1500);
    QVERIFY(!service.preflight()->busy());
    QVERIFY(!service.preflight()->report().isEmpty());
    QVERIFY(!service.canConfirmMission());
    QCOMPARE(service.preflight()->reportHistory().size(), 1);
}

void PreflightCheckTest::_panelLoadsAndDisplaysEvidence()
{
    QQmlEngine engine;
    engine.addImportPath(QStringLiteral("qrc:/qml"));
    QSignalSpy warnings(&engine, &QQmlEngine::warnings);
    QQmlComponent component(&engine, QUrl(QStringLiteral("qrc:/qml/QGroundControl/AnalyzeView/AIPreflightPanel.qml")));
    QVERIFY2(component.isReady(), qPrintable(component.errorString()));
    QQuickWindow window;
    QGCPalette palette;
    window.setColor(palette.window());
    QScopedPointer<QObject> panel(component.create());
    QVERIFY2(panel, qPrintable(component.errorString()));
    QQuickItem *visual = qobject_cast<QQuickItem*>(panel.data());
    QVERIFY(visual);
    PreflightCheckController *controller = qgcApp()->flightTaskService()->preflight();
    QVERIFY(controller);
    QCOMPARE(qvariant_cast<QObject*>(panel->property("localController")), controller);
    controller->_bindVehicle(nullptr);
    QObject *button = panel->findChild<QObject*>(QStringLiteral("runLocalPreflightButton"));
    QVERIFY(button);
    QVERIFY(!button->property("enabled").toBool());
    QObject *readinessStatus = panel->findChild<QObject*>(QStringLiteral("missionReadinessStatus"));
    QVERIFY(readinessStatus);
    QVERIFY(!readinessStatus->property("text").toString().isEmpty());
    QJsonObject input = snapshot();
    QJsonObject health = input.value(QStringLiteral("healthAndArmingCheckReport")).toObject();
    health.insert(QStringLiteral("canArm"), false);
    input.insert(QStringLiteral("healthAndArmingCheckReport"), health);
    controller->_checkId = QStringLiteral("layout-test");
    controller->_wait.start();
    controller->_finish(PreflightCheckEngine::evaluate(input, PreflightCheckEngine::Profile()), false);
    QVERIFY(panel->property("hasReport").toBool());
    panel->setProperty("detailsExpanded", true);
    visual->setParentItem(window.contentItem());
    visual->setWidth(720);
    visual->setHeight(visual->implicitHeight());
    window.resize(720, qCeil(visual->implicitHeight()));
    window.show();
    QTest::qWait(150);
    // Recreating a page must reuse the same report and profile.
    {
        QScopedPointer<QObject> anotherPanel(component.create());
        QVERIFY2(anotherPanel, qPrintable(component.errorString()));
        QCOMPARE(qvariant_cast<QObject*>(anotherPanel->property("localController")), controller);
        QVERIFY(anotherPanel->property("hasReport").toBool());
    }
    QVERIFY(panel->property("hasReport").toBool());
    const auto findItems = [](QQuickItem *parent, const auto &self) -> QList<QObject*> {
        QList<QObject*> matches;
        for (QQuickItem *child : parent->childItems()) {
            if (child->objectName() == QStringLiteral("preflightCheckItem")) matches.append(child);
            matches.append(self(child, self));
        }
        return matches;
    };
    const auto items = findItems(visual, findItems);
    QCOMPARE(items.size(), 6);
    for (QObject *check : items) check->setProperty("evidenceExpanded", true);
    QTest::qWait(150);
    for (int width : {720, 420}) {
        visual->setWidth(width);
        visual->setHeight(visual->implicitHeight());
        window.resize(width, qCeil(visual->implicitHeight()));
        QTest::qWait(100);
        for (QObject *check : items) {
            const QQuickItem *item = qobject_cast<QQuickItem*>(check);
            QVERIFY(item && item->width() > 0 && item->width() <= width);
        }
        const QImage screenshot = window.grabWindow();
        const QString outputDirectory = qEnvironmentVariable("QGC_UNITTEST_OUTPUT");
        if (!screenshot.isNull() && !outputDirectory.isEmpty()) {
            QVERIFY(screenshot.save(QDir(outputDirectory).filePath(QStringLiteral("preflight-panel-%1.png").arg(width))));
        }
    }
    QObject *scroll = panel->findChild<QObject*>(QStringLiteral("preflightResultsScroll"));
    QVERIFY(scroll);
    scroll->setProperty("contentY", qMax(0.0, scroll->property("contentHeight").toDouble() - scroll->property("height").toDouble()));
    QTest::qWait(100);
    const QImage healthScreenshot = window.grabWindow();
    if (!healthScreenshot.isNull() && !qEnvironmentVariable("QGC_UNITTEST_OUTPUT").isEmpty()) {
        QVERIFY(healthScreenshot.save(QDir(qEnvironmentVariable("QGC_UNITTEST_OUTPUT")).filePath(QStringLiteral("preflight-panel-health.png"))));
    }
    for (const QList<QVariant> &notification : warnings) {
        const auto errors = notification.first().value<QList<QQmlError>>();
        for (const QQmlError &error : errors) {
            QVERIFY2(!error.url().fileName().startsWith(QStringLiteral("AIPreflightPanel")), qPrintable(error.toString()));
        }
    }
}
