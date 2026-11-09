#include "FlightTaskServiceTest.h"

#include "FlightTaskService.h"
#include "PreflightTestHelpers.h"
#include "VehicleLinkManager.h"

#include <QtTest/QTest>

using namespace PreflightTestHelpers;

void FlightTaskServiceTest::_prepareReady(FlightTaskService &service)
{
    QVERIFY(provideMissionRoute(_vehicle));
    mavlink_message_t message{};
    mavlink_mission_current_t current{};
    current.seq = 0;
    mavlink_msg_mission_current_encode(_vehicle->id(), MAV_COMP_ID_AUTOPILOT1, &message, &current);
    QVERIFY(receiveTelemetry(_vehicle, _mockLink, message));
    provideCompleteBatteryTelemetry(_vehicle);
    QVERIFY(providePositionTelemetry(_vehicle, _mockLink));
    QVERIFY(provideHomeTelemetry(_vehicle, _mockLink));
    _vehicle->healthAndArmingCheckReport()->setModeGroups(1, 2);
    _vehicle->healthAndArmingCheckReport()->update(MAV_COMP_ID_AUTOPILOT1, permissionResults(true), 0);
    service.preflight()->startCheck();
    QVERIFY(service.canConfirmMission());
    _mockLink->clearReceivedMavCommandCounts();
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
    _prepareReady(service);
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
    _prepareReady(service);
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
    _prepareReady(service);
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
