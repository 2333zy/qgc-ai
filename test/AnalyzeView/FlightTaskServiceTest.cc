#include "FlightTaskServiceTest.h"

#include "FlightTaskService.h"
#include "PreflightTestHelpers.h"
#include "VehicleLinkManager.h"
#include "AIDiagnosticController.h"
#include "QGCApplication.h"
#include "QGCPalette.h"
#include "AppSettings.h"
#include "SettingsManager.h"
#include <QtCore/QScopeGuard>

#include <QtCore/QDir>
#include <QtCore/QJsonDocument>
#include <QtGui/QImage>
#include <QtQml/QQmlComponent>
#include <QtQml/QQmlEngine>
#include <QtQuick/QQuickItem>
#include <QtQuick/QQuickWindow>
#include <QtTest/QTest>

using namespace PreflightTestHelpers;

bool FlightTaskServiceTest::_prepareReady(FlightTaskService &service)
{
    if (!_vehicle || !_mockLink) return false;
    _mockLink->setBattery2VoltageAvailable(true);
    if (!provideMissionRoute(_vehicle)) return false;
    // An upload can start asynchronous automatic collection. These cases test
    // explicit checks, so finish setup before collecting a fresh report.
    service._automaticCheckTimer.stop();
    service.preflight()->cancel();
    mavlink_message_t message{};
    mavlink_mission_current_t current{};
    current.seq = 0;
    mavlink_msg_mission_current_encode(_vehicle->id(), MAV_COMP_ID_AUTOPILOT1, &message, &current);
    if (!receiveTelemetry(_vehicle, _mockLink, message)) return false;
    provideCompleteBatteryTelemetry(_vehicle);
    if (!providePositionTelemetry(_vehicle, _mockLink)) return false;
    // MockLink offsets each aircraft's Home by its system ID. Match its real
    // repeated reports so a subsequent heartbeat cannot hide a Home mismatch.
    const double offset = (_vehicle->id() - 128) * 0.0001;
    if (!provideHomeTelemetry(_vehicle, _mockLink, static_cast<int>((47.397 + offset) * 1e7),
        static_cast<int>((8.5455 + offset) * 1e7), static_cast<int>(488.056 * 1000))) return false;
    _vehicle->healthAndArmingCheckReport()->setModeGroups(1, 2);
    _vehicle->healthAndArmingCheckReport()->update(MAV_COMP_ID_AUTOPILOT1, permissionResults(true), 0);
    service.preflight()->startCheck();
    _mockLink->clearReceivedMavCommandCounts();
    return service.canConfirmMission();
}

void FlightTaskServiceTest::_proposalRequiresReadiness()
{
    FlightTaskService service;
    QCOMPARE(service.prepareMissionExecution(nullptr).value("state").toString(), QStringLiteral("rejected"));
    QVERIFY(service.missionExecution().isEmpty());
    _connectMockLink();
    const QVariantMap request = service.prepareMissionExecution(_vehicle);
    QCOMPARE(request.value("state").toString(), QStringLiteral("blocked"));
    QVERIFY(!request.value("reasons").toStringList().isEmpty());
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
}

void FlightTaskServiceTest::_proposalBindingAndCancellation()
{
    _connectMockLink();
    FlightTaskService service;
    QVERIFY2(_prepareReady(service), qPrintable(QJsonDocument(QJsonObject::fromVariantMap(service.missionReadiness())).toJson()));
    const QVariantMap request = service.prepareMissionExecution(_vehicle);
    QCOMPARE(request.value("state").toString(), QStringLiteral("awaiting_confirmation"));
    QVERIFY(!request.value("requestId").toString().isEmpty());
    QCOMPARE(request.value("vehicleId").toInt(), _vehicle->id());
    QCOMPARE(request.value("mission").toMap().value("itemCount").toInt(), 3);
    QVERIFY(!request.value("completePreflight").toBool());
    QCOMPARE(service.prepareMissionExecution(_vehicle), request);
    Vehicle other(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    QCOMPARE(service.prepareMissionExecution(&other).value("state").toString(), QStringLiteral("rejected"));
    QCOMPARE(service.missionExecution(), request);
    service.cancelMissionExecution("wrong-request");
    QCOMPARE(service.missionExecution(), request);
    service.cancelMissionExecution(request.value("requestId").toString());
    QCOMPARE(service.missionExecution().value("state").toString(), QStringLiteral("cancelled"));
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
    QVERIFY(!_vehicle->armed());
}

void FlightTaskServiceTest::_proposalInvalidation_data()
{
    QTest::addColumn<QString>("change");
    for (const QString &change : {QStringLiteral("expiry"), QStringLiteral("recheck"), QStringLiteral("mission"),
        QStringLiteral("home"), QStringLiteral("battery"), QStringLiteral("vehicle"), QStringLiteral("disconnect")}) {
        QTest::newRow(qPrintable(change)) << change;
    }
}

void FlightTaskServiceTest::_proposalInvalidation()
{
    QFETCH(QString, change);
    _connectMockLink();
    FlightTaskService service;
    QVERIFY2(_prepareReady(service), qPrintable(QJsonDocument(QJsonObject::fromVariantMap(service.missionReadiness())).toJson()));
    const QVariantMap original = service.prepareMissionExecution(_vehicle);
    QCOMPARE(original.value("state").toString(), QStringLiteral("awaiting_confirmation"));
    if (change == "expiry") service._confirmationTimeoutMs = 0;
    else if (change == "recheck") service.preflight()->startCheck();
    else if (change == "mission") _vehicle->missionManager()->missionItems().at(1)->setParam7(30);
    else if (change == "home") QVERIFY(provideHomeTelemetry(_vehicle, _mockLink, 374220500));
    else if (change == "battery") service.preflight()->setMinimumBatteryPercent(95);
    else if (change == "vehicle") service._activeVehicleChanged(nullptr);
    else _disconnectMockLink();
    service._refreshMissionExecution();
    QCOMPARE(service.missionExecution().value("state").toString(), change == "expiry" ? QStringLiteral("expired") : QStringLiteral("invalidated"));
    QCOMPARE(service.missionExecution().value("requestId"), original.value("requestId"));
    QCOMPARE(service.missionExecution().value("mission"), original.value("mission"));
    if (_mockLink) QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
}

void FlightTaskServiceTest::_proposalRequiresMissionStart_data()
{
    QTest::addColumn<int>("index");
    QTest::newRow("unknown") << -1;
    QTest::newRow("resume") << 1;
    QTest::newRow("end") << 2;
}

void FlightTaskServiceTest::_proposalRequiresMissionStart()
{
    QFETCH(int, index);
    _connectMockLink();
    FlightTaskService service;
    QVERIFY2(_prepareReady(service), qPrintable(QJsonDocument(QJsonObject::fromVariantMap(service.missionReadiness())).toJson()));
    if (index == -1) {
        QVERIFY(provideMissionRoute(_vehicle)); // Reupload resets the current index to unknown.
    } else {
        mavlink_message_t message{};
        mavlink_mission_current_t current{};
        current.seq = index;
        mavlink_msg_mission_current_encode(_vehicle->id(), MAV_COMP_ID_AUTOPILOT1, &message, &current);
        QVERIFY(receiveTelemetry(_vehicle, _mockLink, message));
    }
    service.preflight()->startCheck();
    QVERIFY(service.canConfirmMission());
    const QVariantMap request = service.prepareMissionExecution(_vehicle);
    QCOMPARE(request.value("state").toString(), QStringLiteral("blocked"));
    QVERIFY(!request.value("reasons").toStringList().isEmpty());
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
}

void FlightTaskServiceTest::_confirmationRevalidates_data()
{
    QTest::addColumn<QString>("change");
    for (const QString &change : {QStringLiteral("expiry"), QStringLiteral("route"), QStringLiteral("wrong-id"), QStringLiteral("cancel")}) {
        QTest::newRow(qPrintable(change)) << change;
    }
}

void FlightTaskServiceTest::_confirmationRevalidates()
{
    QFETCH(QString, change);
    _connectMockLink();
    FlightTaskService service;
    QVERIFY2(_prepareReady(service), qPrintable(QJsonDocument(QJsonObject::fromVariantMap(service.missionReadiness())).toJson()));
    const QString id = service.prepareMissionExecution(_vehicle).value("requestId").toString();
    if (change == "expiry") service._confirmationTimeoutMs = 0;
    else if (change == "route") _vehicle->missionManager()->missionItems().at(1)->setParam7(80); // No queued UI refresh.
    else if (change == "cancel") service.cancelMissionExecution(id);
    const QString oldMode = _vehicle->flightMode();
    service.confirmMissionExecution(change == "wrong-id" ? QStringLiteral("stale-card") : id);
    QTest::qWait(150);
    QVERIFY(!service._missionStartInProgress());
    QCOMPARE(_vehicle->flightMode(), oldMode);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
}

void FlightTaskServiceTest::_missionStartIsConfirmedByTelemetry_data()
{
    QTest::addColumn<int>("currentIndex");
    QTest::newRow("takeoff-item") << 0;
    QTest::newRow("normal-mission-progress") << 1;
}

void FlightTaskServiceTest::_missionStartIsConfirmedByTelemetry()
{
    QFETCH(int, currentIndex);
    _connectMockLink();
    FlightTaskService service;
    QVERIFY2(_prepareReady(service), qPrintable(QJsonDocument(QJsonObject::fromVariantMap(service.missionReadiness())).toJson()));
    const QString id = service.prepareMissionExecution(_vehicle).value("requestId").toString();
    service.confirmMissionExecution(id);
    service.confirmMissionExecution(id);
    QTRY_COMPARE_WITH_TIMEOUT(service.missionExecution().value("state").toString(), QStringLiteral("waiting_takeoff"), 5000);
    QVERIFY(_vehicle->armed());
    QCOMPARE(_vehicle->flightMode(), _vehicle->missionFlightMode());
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 1);
    service.confirmMissionExecution(id);
    QCOMPARE(service.prepareMissionExecution(_vehicle).value("requestId").toString(), id);
    service.cancelMissionExecution(id); // Once dispatched, this is not a flight abort command.
    QCOMPARE(service.missionExecution().value("state").toString(), QStringLiteral("waiting_takeoff"));
    mavlink_message_t message{};
    mavlink_mission_current_t current{};
    current.seq = currentIndex;
    mavlink_msg_mission_current_encode(_vehicle->id(), MAV_COMP_ID_AUTOPILOT1, &message, &current);
    QVERIFY(receiveTelemetry(_vehicle, _mockLink, message));
    service._advanceMissionStart();
    QCOMPARE(service.missionExecution().value("state").toString(), QStringLiteral("waiting_takeoff"));
    mavlink_extended_sys_state_t state{};
    state.landed_state = MAV_LANDED_STATE_IN_AIR;
    // Flight state from another component cannot establish mission takeoff.
    mavlink_msg_extended_sys_state_encode(_vehicle->id(), MAV_COMP_ID_CAMERA, &message, &state);
    QVERIFY(receiveTelemetry(_vehicle, _mockLink, message));
    service._advanceMissionStart();
    QCOMPARE(service.missionExecution().value("state").toString(), QStringLiteral("waiting_takeoff"));
    mavlink_msg_extended_sys_state_encode(_vehicle->id(), MAV_COMP_ID_AUTOPILOT1, &message, &state);
    QVERIFY(receiveTelemetry(_vehicle, _mockLink, message));
    QTRY_COMPARE_WITH_TIMEOUT(service.missionExecution().value("state").toString(), QStringLiteral("started"), 1000);
    QVERIFY(!service.missionExecution().value("startedAtUtc").toString().isEmpty());
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 1);
    QCOMPARE(service.prepareMissionExecution(_vehicle).value("requestId").toString(), id);
    QCOMPARE(service.missionExecution().value("state").toString(), QStringLiteral("started"));
    QVERIFY(!service.preflight()->resultCurrent());
}

void FlightTaskServiceTest::_enforcedQGCChecklist()
{
    _connectMockLink();
    FlightTaskService service;
    QVERIFY2(_prepareReady(service), qPrintable(QJsonDocument(QJsonObject::fromVariantMap(service.missionReadiness())).toJson()));
    AppSettings *settings = SettingsManager::instance()->appSettings();
    const QVariant oldUse = settings->useChecklist()->rawValue();
    const QVariant oldEnforce = settings->enforceChecklist()->rawValue();
    const auto restore = qScopeGuard([&] {
        settings->useChecklist()->setRawValue(oldUse);
        settings->enforceChecklist()->setRawValue(oldEnforce);
    });
    settings->useChecklist()->setRawValue(true);
    settings->enforceChecklist()->setRawValue(true);
    _vehicle->setCheckListState(Vehicle::CheckListNotSetup);
    QCOMPARE(service.prepareMissionExecution(_vehicle).value("state").toString(), QStringLiteral("blocked"));
    _vehicle->setCheckListState(Vehicle::CheckListPassed);
    const QString id = service.prepareMissionExecution(_vehicle).value("requestId").toString();
    QCOMPARE(service.missionExecution().value("state").toString(), QStringLiteral("awaiting_confirmation"));
    _vehicle->setCheckListState(Vehicle::CheckListFailed);
    service.confirmMissionExecution(id);
    QCOMPARE(service.missionExecution().value("state").toString(), QStringLiteral("invalidated"));
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
}

void FlightTaskServiceTest::_missionStartFailure_data()
{
    QTest::addColumn<int>("failure");
    QTest::addColumn<QString>("expected");
    QTest::addColumn<int>("arms");
    QTest::newRow("mode-timeout") << int(MockLink::MissionStartFailure::IgnoreMode) << QStringLiteral("failed") << 0;
    QTest::newRow("arm-denied") << int(MockLink::MissionStartFailure::DenyArm) << QStringLiteral("failed") << 1;
    QTest::newRow("arm-ack-is-not-telemetry") << int(MockLink::MissionStartFailure::ArmAckWithoutState) << QStringLiteral("unverified") << 1;
    QTest::newRow("arm-no-response") << int(MockLink::MissionStartFailure::IgnoreArm) << QStringLiteral("unverified") << 1;
    QTest::newRow("takeoff-timeout") << int(MockLink::MissionStartFailure::None) << QStringLiteral("unverified") << 1;
}

void FlightTaskServiceTest::_missionStartFailure()
{
    QFETCH(int, failure);
    QFETCH(QString, expected);
    QFETCH(int, arms);
    _connectMockLink();
    FlightTaskService service;
    QVERIFY2(_prepareReady(service), qPrintable(QJsonDocument(QJsonObject::fromVariantMap(service.missionReadiness())).toJson()));
    _mockLink->setMissionStartFailure(static_cast<MockLink::MissionStartFailure>(failure));
    const QString id = service.prepareMissionExecution(_vehicle).value("requestId").toString();
    service.confirmMissionExecution(id);
    // Keep mode/arming budgets long enough for a real MockLink heartbeat.
    service._modeTimeoutMs = 2500;
    service._armTimeoutMs = 2500;
    service._takeoffTimeoutMs = 200;
    QTRY_COMPARE_WITH_TIMEOUT(service.missionExecution().value("state").toString(), expected, 6000);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), arms);
    service.confirmMissionExecution(id);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), arms);
    const QVariantMap repeated = service.prepareMissionExecution(_vehicle);
    QCOMPARE(repeated.value("state").toString(), QStringLiteral("blocked")); // New checks required for any retry.
}

void FlightTaskServiceTest::_missionStartInterrupted_data()
{
    QTest::addColumn<QString>("change");
    for (const QString &change : {QStringLiteral("battery"), QStringLiteral("route"), QStringLiteral("current-item"), QStringLiteral("reupload"),
        QStringLiteral("home"), QStringLiteral("recheck"), QStringLiteral("vehicle"), QStringLiteral("disconnect")}) {
        QTest::newRow(qPrintable(change)) << change;
    }
}

void FlightTaskServiceTest::_missionStartInterrupted()
{
    QFETCH(QString, change);
    _connectMockLink();
    FlightTaskService service;
    QVERIFY2(_prepareReady(service), qPrintable(QJsonDocument(QJsonObject::fromVariantMap(service.missionReadiness())).toJson()));
    const QString id = service.prepareMissionExecution(_vehicle).value("requestId").toString();
    service.confirmMissionExecution(id);
    if (change == "battery") service.preflight()->setMinimumBatteryPercent(95);
    else if (change == "route") _vehicle->missionManager()->missionItems().at(1)->setParam7(30);
    else if (change == "current-item") {
        mavlink_message_t message{};
        mavlink_mission_current_t current{};
        current.seq = 1;
        mavlink_msg_mission_current_encode(_vehicle->id(), MAV_COMP_ID_AUTOPILOT1, &message, &current);
        QVERIFY(receiveTelemetry(_vehicle, _mockLink, message));
    } else if (change == "reupload") QVERIFY(provideMissionRoute(_vehicle));
    else if (change == "home") QVERIFY(provideHomeTelemetry(_vehicle, _mockLink, 374220500));
    else if (change == "recheck") service.preflight()->startCheck();
    else if (change == "vehicle") service._activeVehicleChanged(nullptr);
    else _disconnectMockLink();
    QTRY_COMPARE_WITH_TIMEOUT(service.missionExecution().value("state").toString(), QStringLiteral("failed"), 2000);
    if (_mockLink) QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
}

void FlightTaskServiceTest::_missionStartInterruptedAfterArming_data()
{
    QTest::addColumn<bool>("routeChanged");
    QTest::newRow("disconnect") << false;
    QTest::newRow("route-changed") << true;
}

void FlightTaskServiceTest::_missionStartInterruptedAfterArming()
{
    QFETCH(bool, routeChanged);
    _connectMockLink();
    FlightTaskService service;
    QVERIFY2(_prepareReady(service), qPrintable(QJsonDocument(QJsonObject::fromVariantMap(service.missionReadiness())).toJson()));
    const QString id = service.prepareMissionExecution(_vehicle).value("requestId").toString();
    service.confirmMissionExecution(id);
    QTRY_COMPARE_WITH_TIMEOUT(service.missionExecution().value("state").toString(), QStringLiteral("waiting_takeoff"), 5000);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 1);
    if (routeChanged) _vehicle->missionManager()->missionItems().at(1)->setParam7(30);
    else _disconnectMockLink();
    QTRY_COMPARE_WITH_TIMEOUT(service.missionExecution().value("state").toString(), QStringLiteral("unverified"), 1000);
    service.confirmMissionExecution(id);
    QCOMPARE(service.missionExecution().value("state").toString(), QStringLiteral("unverified"));
}

void FlightTaskServiceTest::_missionChatPreparesCardOnly()
{
    _connectMockLink();
    FlightTaskService *service = qgcApp()->flightTaskService();
    QVERIFY2(_prepareReady(*service), qPrintable(QJsonDocument(QJsonObject::fromVariantMap(service->missionReadiness())).toJson()));
    QVariantMap request;
    {
        AIDiagnosticController controller;
        QSignalSpy answers(&controller, &AIDiagnosticController::answerReady);
        controller.ask(QStringLiteral("执行飞行航线"));
        QCOMPARE(answers.count(), 1);
        request = service->missionExecution();
        QCOMPARE(request.value("state").toString(), QStringLiteral("awaiting_confirmation"));
        QVERIFY(!_vehicle->armed());
        QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
    }
    // Reopening the assistant does not replace its application-owned confirmation.
    AIDiagnosticController reopened;
    QCOMPARE(service->missionExecution(), request);
    service->cancelMissionExecution(request.value("requestId").toString());
}

void FlightTaskServiceTest::_missionPanelPersistenceAndLayout()
{
    _connectMockLink();
    FlightTaskService service;
    QVERIFY2(_prepareReady(service), qPrintable(QJsonDocument(QJsonObject::fromVariantMap(service.missionReadiness())).toJson()));
    const QVariantMap request = service.prepareMissionExecution(_vehicle);
    QCOMPARE(request.value("state").toString(), QStringLiteral("awaiting_confirmation"));
    QQmlEngine engine;
    engine.addImportPath(QStringLiteral("qrc:/qml"));
    QSignalSpy warnings(&engine, &QQmlEngine::warnings);
    QQmlComponent component(&engine, QUrl(QStringLiteral("qrc:/qml/QGroundControl/AnalyzeView/AIMissionPanel.qml")));
    QVERIFY2(component.isReady(), qPrintable(component.errorString()));
    const QVariantMap properties{{QStringLiteral("taskService"), QVariant::fromValue<QObject*>(&service)}};
    QScopedPointer<QObject> panel(component.createWithInitialProperties(properties));
    QVERIFY2(panel, qPrintable(component.errorString()));
    QQuickItem *visual = qobject_cast<QQuickItem*>(panel.data());
    QVERIFY(visual);
    QObject *confirm = panel->findChild<QObject*>(QStringLiteral("confirmMissionExecutionButton"));
    QVERIFY(confirm);
    QVERIFY(!confirm->property("enabled").toBool());
    panel->setProperty("reviewed", true);
    QVERIFY(confirm->property("enabled").toBool());
    {
        QScopedPointer<QObject> recreated(component.createWithInitialProperties(properties));
        QVERIFY(recreated);
        QVERIFY(!recreated->property("reviewed").toBool());
        QCOMPARE(recreated->property("execution").toMap().value("requestId"), request.value("requestId"));
    }
    QQuickWindow window;
    QGCPalette palette;
    window.setColor(palette.window());
    visual->setParentItem(window.contentItem());
    panel->setProperty("detailsExpanded", true);
    window.show();
    for (int width : {720, 420}) {
        visual->setWidth(width);
        QTest::qWait(100);
        visual->setHeight(visual->implicitHeight());
        window.resize(width, qCeil(visual->implicitHeight()));
        QTest::qWait(100);
        QVERIFY(visual->height() > 0);
        const auto checkBounds = [width](QQuickItem *parent, const auto &self) -> bool {
            for (QQuickItem *child : parent->childItems()) {
                if (child->isVisible() && child->width() > width + 1) return false;
                if (!self(child, self)) return false;
            }
            return true;
        };
        QVERIFY(checkBounds(visual, checkBounds));
        const QImage screenshot = window.grabWindow();
        const QString output = qEnvironmentVariable("QGC_UNITTEST_OUTPUT");
        if (!screenshot.isNull() && !output.isEmpty()) QVERIFY(screenshot.save(QDir(output).filePath(QStringLiteral("mission-panel-%1.png").arg(width))));
    }
    service.cancelMissionExecution(request.value("requestId").toString());
    QVERIFY(!confirm->property("enabled").toBool());
    QVERIFY(!panel->property("reviewed").toBool());
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
    for (const QList<QVariant> &notification : warnings) {
        const auto errors = notification.first().value<QList<QQmlError>>();
        for (const QQmlError &error : errors) QVERIFY2(!error.url().fileName().startsWith(QStringLiteral("AIMissionPanel")), qPrintable(error.toString()));
    }
}
