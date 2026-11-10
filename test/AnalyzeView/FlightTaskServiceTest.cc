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
#include <limits>

using namespace PreflightTestHelpers;

bool FlightTaskServiceTest::_prepareReady(FlightTaskService &service, bool withSpeedSetting)
{
    if (!_vehicle || !_mockLink) return false;
    _mockLink->setBattery2VoltageAvailable(true);
    if (!provideMissionRoute(_vehicle, withSpeedSetting)) return false;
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
    QTest::addColumn<bool>("withSpeedSetting");
    QTest::newRow("unknown") << -1 << false;
    QTest::newRow("resume") << 1 << false;
    QTest::newRow("end") << 2 << false;
    QTest::newRow("speed-prefix-resume-at-takeoff") << 1 << true;
    QTest::newRow("speed-prefix-end") << 3 << true;
}

void FlightTaskServiceTest::_proposalRequiresMissionStart()
{
    QFETCH(int, index);
    QFETCH(bool, withSpeedSetting);
    _connectMockLink();
    FlightTaskService service;
    QVERIFY2(_prepareReady(service, withSpeedSetting), qPrintable(QJsonDocument(QJsonObject::fromVariantMap(service.missionReadiness())).toJson()));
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

void FlightTaskServiceTest::_missionSpeedPrefix_data()
{
    QTest::addColumn<QString>("change");
    QTest::addColumn<bool>("accepted");
    QTest::newRow("groundspeed") << QString() << true;
    QTest::newRow("airspeed") << QStringLiteral("airspeed") << true;
    for (const QString &change : {QStringLiteral("waypoint"), QStringLiteral("servo"), QStringLiteral("jump"),
        QStringLiteral("zero"), QStringLiteral("negative"), QStringLiteral("nan"), QStringLiteral("infinite"),
        QStringLiteral("speed-type"), QStringLiteral("fractional-type"), QStringLiteral("frame"),
        QStringLiteral("pause"), QStringLiteral("throttle"), QStringLiteral("relative"),
        QStringLiteral("unused-parameter"), QStringLiteral("waypoint-before-takeoff"), QStringLiteral("two-speed-settings")}) {
        QTest::newRow(qPrintable(change)) << change << false;
    }
}

void FlightTaskServiceTest::_missionSpeedPrefix()
{
    QFETCH(QString, change);
    QFETCH(bool, accepted);
    _connectMockLink();
    FlightTaskService service;
    QVERIFY2(_prepareReady(service, true), qPrintable(QJsonDocument(QJsonObject::fromVariantMap(service.missionReadiness())).toJson()));
    const QList<MissionItem*> &items = _vehicle->missionManager()->missionItems();
    MissionItem *speed = items.first();
    if (change == "airspeed") speed->setParam1(0);
    else if (change == "waypoint") speed->setCommand(MAV_CMD_NAV_WAYPOINT);
    else if (change == "servo") speed->setCommand(MAV_CMD_DO_SET_SERVO);
    else if (change == "jump") speed->setCommand(MAV_CMD_DO_JUMP);
    else if (change == "zero") speed->setParam2(0);
    else if (change == "negative") speed->setParam2(-1);
    else if (change == "nan") speed->setParam2(std::numeric_limits<double>::quiet_NaN());
    else if (change == "infinite") speed->setParam2(std::numeric_limits<double>::infinity());
    else if (change == "speed-type") speed->setParam1(2);
    else if (change == "fractional-type") speed->setParam1(0.5);
    else if (change == "frame") speed->setFrame(MAV_FRAME_GLOBAL_RELATIVE_ALT);
    else if (change == "pause") speed->setAutoContinue(false);
    else if (change == "throttle") speed->setParam3(50);
    else if (change == "relative") speed->setParam4(1);
    else if (change == "unused-parameter") speed->setParam5(1);
    else if (change == "waypoint-before-takeoff") {
        items.at(1)->setCommand(MAV_CMD_NAV_WAYPOINT);
        items.at(2)->setCommand(MAV_CMD_NAV_TAKEOFF);
    } else if (change == "two-speed-settings") {
        items.at(1)->setCommand(MAV_CMD_DO_CHANGE_SPEED);
        items.at(1)->setFrame(MAV_FRAME_MISSION);
        items.at(1)->setParam1(1);
        items.at(1)->setParam2(5);
        items.at(1)->setParam3(-1);
        items.at(1)->setParam5(0);
        items.at(1)->setParam6(0);
        items.at(1)->setParam7(0);
        items.at(2)->setCommand(MAV_CMD_NAV_TAKEOFF);
    }
    service.preflight()->startCheck();
    QVERIFY(service.canConfirmMission());
    const QVariantMap request = service.prepareMissionExecution(_vehicle);
    QCOMPARE(request.value("state").toString(), accepted ? QStringLiteral("awaiting_confirmation") : QStringLiteral("blocked"));
    if (accepted) {
        QCOMPARE(request.value("mission").toMap().value("itemCount").toInt(), 4);
        // Speed settings remain part of the route binding after a proposal.
        speed->setParam2(6);
        service.confirmMissionExecution(request.value("requestId").toString());
        QCOMPARE(service.missionExecution().value("state").toString(), QStringLiteral("invalidated"));
    } else {
        QVERIFY(request.value("reasons").toStringList().contains(FlightTaskService::tr(
            "The mission must start with an explicit takeoff, optionally preceded by one standard QGC speed setting. Verify and re-upload the route.")));
    }
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
    QVERIFY(!_vehicle->armed());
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
    QVERIFY(service.sessions()->currentSession().isEmpty());
}

void FlightTaskServiceTest::_missionStartIsConfirmedByTelemetry_data()
{
    QTest::addColumn<int>("currentIndex");
    QTest::addColumn<bool>("withSpeedSetting");
    QTest::newRow("takeoff-item") << 0 << false;
    QTest::newRow("normal-mission-progress") << 1 << false;
    QTest::newRow("speed-prefix") << 0 << true;
    QTest::newRow("speed-prefix-takeoff") << 1 << true;
    QTest::newRow("speed-prefix-waypoint") << 2 << true;
}

void FlightTaskServiceTest::_missionStartIsConfirmedByTelemetry()
{
    QFETCH(int, currentIndex);
    QFETCH(bool, withSpeedSetting);
    _connectMockLink();
    FlightTaskService service;
    QVERIFY2(_prepareReady(service, withSpeedSetting), qPrintable(QJsonDocument(QJsonObject::fromVariantMap(service.missionReadiness())).toJson()));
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
    // Session observers remain bound to the original aircraft after a view switch.
    QCOMPARE(service.sessions()->currentSession().value("state").toString(), QStringLiteral("airborne"));
    const QVariant flightId = service.sessions()->currentSession().value("flightId");
    service._activeVehicleChanged(nullptr);
    service.sessions()->_landedStableMs = 0;
    mavlink_heartbeat_t heartbeat{};
    heartbeat.type = MAV_TYPE_QUADROTOR;
    heartbeat.autopilot = MAV_AUTOPILOT_PX4;
    mavlink_msg_heartbeat_encode(_vehicle->id(), MAV_COMP_ID_AUTOPILOT1, &message, &heartbeat);
    QVERIFY(receiveTelemetry(_vehicle, _mockLink, message));
    state.landed_state = MAV_LANDED_STATE_ON_GROUND;
    mavlink_msg_extended_sys_state_encode(_vehicle->id(), MAV_COMP_ID_AUTOPILOT1, &message, &state);
    QVERIFY(receiveTelemetry(_vehicle, _mockLink, message));
    QCOMPARE(service.sessions()->currentSession().value("state").toString(), QStringLiteral("ended"));
    QCOMPARE(service.sessions()->currentSession().value("flightId"), flightId);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 1);
}

void FlightTaskServiceTest::_missionStartHomeUpdateAfterArming_data()
{
    QTest::addColumn<bool>("duringArming");
    QTest::newRow("arming") << true;
    QTest::newRow("waiting-for-takeoff") << false;
}

void FlightTaskServiceTest::_missionStartHomeUpdateAfterArming()
{
    QFETCH(bool, duringArming);
    _connectMockLink();
    FlightTaskService service;
    QVERIFY2(_prepareReady(service), qPrintable(QJsonDocument(QJsonObject::fromVariantMap(service.missionReadiness())).toJson()));
    const QVariantMap proposal = service.prepareMissionExecution(_vehicle);
    const QString id = proposal.value("requestId").toString();
    const QGeoCoordinate originalHome = _vehicle->homePosition();
    bool homeReceived = false;
    const auto updateHome = [&] {
        homeReceived = provideHomeTelemetry(_vehicle, _mockLink,
            qRound(originalHome.latitude() * 1e7) + 5, qRound(originalHome.longitude() * 1e7),
            qRound(originalHome.altitude() * 1000) + 100);
    };
    QStringList startupStates;
    connect(&service, &FlightTaskService::missionExecutionChanged, &service, [&] {
        const QString state = service.missionExecution().value("state").toString();
        startupStates.append(state);
        // Exercise Home arriving as soon as the arm request is committed, before
        // armed telemetry can move the startup state to waiting_takeoff.
        if (duringArming && state == "arming" && !homeReceived) updateHome();
    });
    service.confirmMissionExecution(id);
    QTRY_COMPARE_WITH_TIMEOUT(service.missionExecution().value("state").toString(), QStringLiteral("waiting_takeoff"), 5000);
    if (!duringArming) updateHome();
    QVERIFY(homeReceived);
    service._advanceMissionStart(); // Also exercises the snapshot comparison.
    QCOMPARE(service.missionExecution().value("state").toString(), QStringLiteral("waiting_takeoff"));
    QVERIFY(service.sessions()->currentSession().value("homeReferenceChanged").toBool());
    QCOMPARE(service.missionExecution().value("home"), proposal.value("home"));
    QCOMPARE(service.sessions()->currentSession().value("startupState").toString(), QStringLiteral("waiting_takeoff"));
    QVERIFY(!startupStates.contains("unverified"));
    QVERIFY(!startupStates.contains("started")); // Home changes alone never confirm takeoff.
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 1);

    mavlink_message_t message{};
    mavlink_extended_sys_state_t flightState{};
    flightState.landed_state = MAV_LANDED_STATE_IN_AIR;
    mavlink_msg_extended_sys_state_encode(_vehicle->id(), MAV_COMP_ID_AUTOPILOT1, &message, &flightState);
    QVERIFY(receiveTelemetry(_vehicle, _mockLink, message));
    QTRY_COMPARE_WITH_TIMEOUT(service.missionExecution().value("state").toString(), QStringLiteral("started"), 1000);
    QCOMPARE(service.sessions()->currentSession().value("startupState").toString(), QStringLiteral("started"));
    QVERIFY(!startupStates.contains("unverified"));
    service.confirmMissionExecution(id);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 1);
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
    QVERIFY2(_prepareReady(service, true), qPrintable(QJsonDocument(QJsonObject::fromVariantMap(service.missionReadiness())).toJson()));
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
