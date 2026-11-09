#include "PreflightCheckTest.h"

#include "AIDiagnosticContextBuilder.h"
#include "PreflightCheckEngine.h"
#include "PreflightCheckController.h"
#include "HealthAndArmingCheckReport.h"
#include "VehicleLinkManager.h"
#include "Vehicle.h"
#include "VehicleBatteryFactGroup.h"
#include "QmlObjectListModel.h"
#include "QGCPalette.h"
#include "FlightTaskService.h"
#include "QGCApplication.h"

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
    input.insert(QStringLiteral("batteries"), AIDiagnosticContextBuilder::buildPreflightSnapshot(&vehicle).value(QStringLiteral("batteries")));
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
    QCOMPARE(report.value(QStringLiteral("summary")).toMap().value(QStringLiteral("incompleteCount")).toInt(), 2);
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
    PreflightCheckController controller;
    controller.startCheck();
    QVERIFY(controller.busy());
    events::HealthAndArmingChecks::Results checks;
    _vehicle->healthAndArmingCheckReport()->setModeGroups(0, 0);
    _vehicle->healthAndArmingCheckReport()->update(MAV_COMP_ID_AUTOPILOT1, checks, 0);
    provideCompleteBatteryTelemetry(_vehicle);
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
    events::HealthAndArmingChecks::Results checks;
    _vehicle->healthAndArmingCheckReport()->setModeGroups(0, 0);
    _vehicle->healthAndArmingCheckReport()->update(MAV_COMP_ID_AUTOPILOT1, checks, 0);
    provideCompleteBatteryTelemetry(_vehicle);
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

void PreflightCheckTest::_applicationOwnedServiceAutoChecks()
{
    _connectMockLink();
    FlightTaskService service;
    service.preflight()->_dataWaitTimeoutMs = 30;
    QSignalSpy reports(service.preflight(), &PreflightCheckController::reportChanged);
    QTRY_COMPARE_WITH_TIMEOUT(reports.count(), 1, 1500);
    QVERIFY(!service.preflight()->busy());
    QVERIFY(!service.preflight()->report().isEmpty());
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
    QCOMPARE(items.size(), 2);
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
