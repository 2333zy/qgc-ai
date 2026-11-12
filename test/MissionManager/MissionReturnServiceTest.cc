/**
 * @file MissionReturnServiceTest.cc
 * @brief Test real MockLink PARAM_SET/PARAM_REQUEST_READ with denial, timeout and connection changes.
 * @author Codex
 * @date 2026-11-12
 * @ingroup MissionManagerTest
 */
#include "MissionReturnServiceTest.h"

#include <QtCore/QJsonDocument>
#include <QtTest/QSignalSpy>
#include <QtTest/QTest>

#include "Fact.h"
#include "MissionPlanningService.h"
#include "MissionReturnService.h"
#include "MissionReturnSettings.h"
#include "MultiVehicleManager.h"
#include "ParameterManager.h"
#include "PlanMasterController.h"
#include "PreflightTestHelpers.h"
#include "Vehicle.h"
#include "VehicleLinkManager.h"

namespace
{
QVariantMap request(double altitude = 10.0)
{
    return {{"coordinate_frame", "WGS84"},
            {"altitude_reference", "relative_home"},
            {"origin", "explicit"},
            {"origin_coordinate",
             QVariantMap{{"latitude", 47.397742}, {"longitude", 8.545594}, {"altitude_amsl_m", 488.0}}},
            {"takeoff_altitude_m", 5.0},
            {"default_altitude_m", 5.0},
            {"mission_speed_m_s", 3.0},
            {"waypoints", QVariantList{QVariantMap{{"name", "A"}, {"latitude", 47.3978}, {"longitude", 8.5461}}}},
            {"end_action", "return_to_launch"},
            {"requested_return_altitude_m", altitude}};
}

QVariantMap prepare(MissionPlanningService &service)
{
    return service.prepareReturnSetting(service.draft().value("draftId").toString(),
                                        service.draft().value("revision").toInt());
}

QVariantMap uploadProposal(MissionPlanningService &service, PlanMasterController &editor)
{
    return service.prepareUpload(&editor, service.draft().value("draftId").toString(),
                                 service.draft().value("revision").toInt());
}
}  // namespace

void MissionReturnServiceTest::separateHumanToken()
{
    MissionPlanningService offline;
    QVERIFY(offline.createDraft(request()).value("ok").toBool());
    QVERIFY(!prepare(offline).value("ok").toBool());
    _connectMockLink();
    MissionPlanningService service;
    QVERIFY(service.createDraft(request()).value("ok").toBool());
    const QVariantMap proposal = prepare(service);
    QVERIFY2(proposal.value("ok").toBool(), qPrintable(QJsonDocument::fromVariant(proposal).toJson()));
    QCOMPARE(_mockLink->returnParameterWriteCount(), 0);
    QVERIFY(!service.confirmReturnSetting("invalid").value("ok").toBool());
    service.dismissReturnSetting(proposal.value("confirmationId").toString());
    QVERIFY(!service.confirmReturnSetting(proposal.value("confirmationId").toString()).value("ok").toBool());
    QCOMPARE(_mockLink->returnParameterWriteCount(), 0);
    const QVariantMap expired = prepare(service);
    QVERIFY(expired.value("ok").toBool());
    service.returnService()->confirmation_age_.invalidate();
    QVERIFY(!service.confirmReturnSetting(expired.value("confirmationId").toString()).value("ok").toBool());
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
}

void MissionReturnServiceTest::writeAndReadback()
{
    _connectMockLink();
    MissionPlanningService service;
    QVERIFY(service.createDraft(request()).value("ok").toBool());
    PlanMasterController editor;
    editor.setFlyView(false);
    editor.start();
    QVERIFY(!uploadProposal(service, editor).value("ok").toBool());
    const QVariantMap proposal = prepare(service);
    QVERIFY(proposal.value("ok").toBool());
    const QString token = proposal.value("confirmationId").toString();
    QVERIFY(service.confirmReturnSetting(token).value("ok").toBool());
    QVERIFY(!service.confirmReturnSetting(token).value("ok").toBool());
    QVERIFY(service.returnService()->busy());
    QVERIFY(!service.returnService()->executionProblems(_vehicle).isEmpty());
    QTRY_VERIFY_WITH_TIMEOUT(service.returnSettingState().value("verified").toBool(), 10000);
    const QVariantMap state = service.returnSettingState();
    QVERIFY(state.value("writeAttempted").toBool());
    QVERIFY(state.value("writeAcknowledged").toBool());
    QVERIFY(state.value("readbackComplete").toBool());
    QCOMPARE(state.value("readbackValue").toDouble(), 10.0);
    QCOMPARE(_mockLink->returnParameterWriteCount(), 1);
    QVERIFY(!service.draft().value("hasUnappliedRequirements").toBool());
    QVERIFY(!service.draft().value("returnSetting").toMap().isEmpty());
    QVERIFY(uploadProposal(service, editor).value("ok").toBool());
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_DO_SET_MODE), 0);
    Fact *fact = _vehicle->parameterManager()->getParameter(-1, "RTL_RETURN_ALT");
    fact->containerSetRawValue(11.0F);
    QVERIFY(service.draft().value("hasUnappliedRequirements").toBool());
    QVERIFY(!service.returnService()->bindingProblems(_vehicle, state).isEmpty());
    QVERIFY(!uploadProposal(service, editor).value("ok").toBool());
}

void MissionReturnServiceTest::equalValueDoesNotWrite()
{
    _connectMockLink();
    const double actual = _vehicle->parameterManager()->getParameter(-1, "RTL_RETURN_ALT")->rawValue().toDouble();
    MissionPlanningService service;
    QVERIFY(service.createDraft(request(actual)).value("ok").toBool());
    const QVariantMap proposal = prepare(service);
    QVERIFY(proposal.value("ok").toBool());
    QVERIFY(!proposal.value("operation").toMap().value("writeRequired").toBool());
    QVERIFY(service.confirmReturnSetting(proposal.value("confirmationId").toString()).value("ok").toBool());
    QTRY_VERIFY_WITH_TIMEOUT(service.returnSettingState().value("verified").toBool(), 10000);
    QVERIFY(service.returnSettingState().value("readbackComplete").toBool());
    QVERIFY(!service.returnSettingState().value("writeAttempted").toBool());
    QCOMPARE(_mockLink->returnParameterWriteCount(), 0);
    QVERIFY(!service.draft().value("hasUnappliedRequirements").toBool());
}

void MissionReturnServiceTest::failures_data()
{
    QTest::addColumn<int>("failure");
    using Failure = MockLink::ReturnParameterFailure;
    QTest::newRow("reject-write") << static_cast<int>(Failure::RejectWrite);
    QTest::newRow("ignore-write") << static_cast<int>(Failure::IgnoreWrite);
    QTest::newRow("ignore-readback") << static_cast<int>(Failure::IgnoreReadback);
    QTest::newRow("mismatch-readback") << static_cast<int>(Failure::MismatchReadback);
}

void MissionReturnServiceTest::failures()
{
    QFETCH(int, failure);
    _connectMockLink();
    const auto mode = static_cast<MockLink::ReturnParameterFailure>(failure);
    _mockLink->setReturnParameterFailure(mode);
    MissionPlanningService service;
    QVERIFY(service.createDraft(request()).value("ok").toBool());
    const QVariantMap proposal = prepare(service);
    QVERIFY(proposal.value("ok").toBool());
    QVERIFY(service.confirmReturnSetting(proposal.value("confirmationId").toString()).value("ok").toBool());
    if (mode == MockLink::ReturnParameterFailure::IgnoreWrite)
    {
        QTRY_COMPARE_WITH_TIMEOUT(service.returnSettingState().value("state").toString(), QString("writing"), 5000);
        QTRY_VERIFY(_mockLink->returnParameterWriteCount() > 0);
        QVERIFY(QMetaObject::invokeMethod(&service.returnService()->watchdog_, "timeout", Qt::DirectConnection));
    }
    else if (mode == MockLink::ReturnParameterFailure::IgnoreReadback)
    {
        QTRY_COMPARE_WITH_TIMEOUT(service.returnSettingState().value("state").toString(), QString("reading_back"),
                                  5000);
        QVERIFY(service.returnSettingState().value("writeAcknowledged").toBool());
        QVERIFY(QMetaObject::invokeMethod(&service.returnService()->watchdog_, "timeout", Qt::DirectConnection));
    }
    QTRY_VERIFY_WITH_TIMEOUT(!service.returnService()->busy(), 10000);
    QVERIFY(!service.returnSettingState().value("verified").toBool());
    QVERIFY(service.draft().value("hasUnappliedRequirements").toBool());
    QVERIFY(service.draft().value("returnSetting").toMap().isEmpty());
    QVERIFY(service.hasDraft());
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
    if (mode == MockLink::ReturnParameterFailure::RejectWrite)
    {
        _mockLink->setReturnParameterFailure(MockLink::ReturnParameterFailure::None);
        const QVariantMap retry = prepare(service);
        QVERIFY(retry.value("ok").toBool());
        QVERIFY(service.confirmReturnSetting(retry.value("confirmationId").toString()).value("ok").toBool());
        QTRY_VERIFY_WITH_TIMEOUT(service.returnSettingState().value("verified").toBool(), 10000);
        QCOMPARE(_mockLink->returnParameterWriteCount(), 2);
    }
}

void MissionReturnServiceTest::invalidation_data()
{
    QTest::addColumn<QString>("change");
    for (const char *name : {"draft", "parameter", "armed", "connection", "aircraft", "home"})
    {
        QTest::newRow(name) << QString::fromLatin1(name);
    }
}

void MissionReturnServiceTest::invalidation()
{
    QFETCH(QString, change);
    _connectMockLink();
    MissionPlanningService service;
    QVERIFY(service.createDraft(request()).value("ok").toBool());
    const QVariantMap proposal = prepare(service);
    QVERIFY(proposal.value("ok").toBool());
    if (change == "draft")
    {
        QVERIFY(
            service.replaceDraft(service.draft().value("draftId").toString(), 1, request(12.0)).value("ok").toBool());
    }
    else if (change == "parameter")
    {
        _vehicle->parameterManager()->getParameter(-1, "RTL_DESCEND_ALT")->containerSetRawValue(12.0F);
    }
    else if (change == "armed")
    {
        mavlink_message_t message{};
        mavlink_heartbeat_t heartbeat{};
        heartbeat.type = MAV_TYPE_QUADROTOR;
        heartbeat.autopilot = MAV_AUTOPILOT_PX4;
        heartbeat.base_mode = MAV_MODE_FLAG_CUSTOM_MODE_ENABLED | MAV_MODE_FLAG_SAFETY_ARMED;
        mavlink_msg_heartbeat_encode(_vehicle->id(), MAV_COMP_ID_AUTOPILOT1, &message, &heartbeat);
        QVERIFY(PreflightTestHelpers::receiveTelemetry(_vehicle, _mockLink, message));
        QVERIFY(_vehicle->armed());
    }
    else if (change == "connection")
    {
        QVERIFY(QMetaObject::invokeMethod(_vehicle->vehicleLinkManager(), "primaryLinkChanged"));
    }
    else if (change == "aircraft")
    {
        MultiVehicleManager::instance()->setActiveVehicle(nullptr);
        QTRY_VERIFY(MultiVehicleManager::instance()->activeVehicle() == nullptr);
    }
    else
    {
        // Home observations are deliberately not part of the return parameter confirmation signature.
        QVERIFY(PreflightTestHelpers::provideHomeTelemetry(_vehicle, _mockLink, 473977430, 85455950, 488100));
        QVERIFY(service.confirmReturnSetting(proposal.value("confirmationId").toString()).value("ok").toBool());
        QTRY_VERIFY_WITH_TIMEOUT(service.returnSettingState().value("verified").toBool(), 10000);
        return;
    }
    QVERIFY(!service.confirmReturnSetting(proposal.value("confirmationId").toString()).value("ok").toBool());
    QCOMPARE(_mockLink->returnParameterWriteCount(), 0);
    if (change == "aircraft")
    {
        // UnitTest's cleanup waits for the selected aircraft to disconnect. Restore selection, not verification.
        MultiVehicleManager::instance()->setActiveVehicle(_vehicle);
        QTRY_COMPARE(MultiVehicleManager::instance()->activeVehicle(), _vehicle);
        QVERIFY(!service.confirmReturnSetting(proposal.value("confirmationId").toString()).value("ok").toBool());
    }
}

void MissionReturnServiceTest::changedImmediatelyBeforeWrite_data()
{
    QTest::addColumn<QString>("change");
    QTest::newRow("draft") << QString("draft");
    QTest::newRow("parameter") << QString("parameter");
}

void MissionReturnServiceTest::changedImmediatelyBeforeWrite()
{
    QFETCH(QString, change);
    _connectMockLink();
    MissionPlanningService service;
    QVERIFY(service.createDraft(request()).value("ok").toBool());
    const QVariantMap proposal = prepare(service);
    QVERIFY(proposal.value("ok").toBool());
    bool has_changed = false;
    bool is_change_ok = false;
    connect(&service, &MissionPlanningService::returnSettingsChanged, &service,
            [&]()
            {
                if (has_changed || service.returnSettingState().value("state").toString() != "writing")
                {
                    return;
                }
                has_changed = true;
                if (change == "draft")
                {
                    const QVariantMap updated =
                        service.replaceDraft(service.draft().value("draftId").toString(),
                                             service.draft().value("revision").toInt(), request(12.0));
                    is_change_ok = updated.value("ok").toBool();
                }
                else
                {
                    Fact *fact = _vehicle->parameterManager()->getParameter(-1, "RTL_DESCEND_ALT");
                    if (fact)
                    {
                        fact->containerSetRawValue(12.0F);
                        is_change_ok = true;
                    }
                }
            });
    QVERIFY(service.confirmReturnSetting(proposal.value("confirmationId").toString()).value("ok").toBool());
    QTRY_VERIFY_WITH_TIMEOUT(has_changed, 5000);
    QVERIFY(is_change_ok);
    QVERIFY(!service.returnService()->busy());
    QVERIFY(!service.returnSettingState().value("writeAttempted").toBool());
    QVERIFY(!service.returnSettingState().value("verified").toBool());
    QVERIFY(service.draft().value("hasUnappliedRequirements").toBool());
    QCOMPARE(_mockLink->returnParameterWriteCount(), 0);
    QVERIFY(!service.confirmReturnSetting(proposal.value("confirmationId").toString()).value("ok").toBool());
}

void MissionReturnServiceTest::parameterThenMissionFailure()
{
    _connectMockLink();
    MissionPlanningService service;
    QVERIFY(service.createDraft(request()).value("ok").toBool());
    const QVariantMap proposal = prepare(service);
    QVERIFY(proposal.value("ok").toBool());
    QVERIFY(service.confirmReturnSetting(proposal.value("confirmationId").toString()).value("ok").toBool());
    QTRY_VERIFY_WITH_TIMEOUT(service.returnSettingState().value("verified").toBool(), 10000);
    PlanMasterController editor;
    editor.setFlyView(false);
    editor.start();
    _mockLink->setMissionItemFailureMode(MockLinkMissionItemHandler::FailWriteRequest0ErrorAck, MAV_MISSION_ERROR);
    const QVariantMap upload = uploadProposal(service, editor);
    QVERIFY(upload.value("ok").toBool());
    QVERIFY(service.applyAndUpload(upload.value("applicationId").toString()).value("ok").toBool());
    QCOMPARE(service.uploadState().value("returnSetting").toMap().value("operationId"),
             service.returnSettingState().value("operationId"));
    QTRY_COMPARE_WITH_TIMEOUT(service.uploadState().value("state").toString(), QString("failed"), 10000);
    QVERIFY(service.returnSettingState().value("verified").toBool());
    QVERIFY(service.hasDraft());
    QVERIFY(!service.draft().value("hasUnappliedRequirements").toBool());
    QCOMPARE(_mockLink->returnParameterWriteCount(), 1);
    QTRY_VERIFY(!_vehicle->missionManager()->inProgress());
    _mockLink->setMissionItemFailureMode(MockLinkMissionItemHandler::FailNone, MAV_MISSION_ACCEPTED);
    const QVariantMap retry = uploadProposal(service, editor);
    QVERIFY(retry.value("ok").toBool());
    QVERIFY(service.applyAndUpload(retry.value("applicationId").toString()).value("ok").toBool());
    QTRY_VERIFY_WITH_TIMEOUT(service.uploadState().value("verified").toBool(), 15000);
    QCOMPARE(_mockLink->returnParameterWriteCount(), 1);
}

void MissionReturnServiceTest::armedDuringReadback()
{
    _connectMockLink();
    _mockLink->setReturnParameterFailure(MockLink::ReturnParameterFailure::IgnoreReadback);
    MissionPlanningService service;
    QVERIFY(service.createDraft(request()).value("ok").toBool());
    const QVariantMap proposal = prepare(service);
    QVERIFY(proposal.value("ok").toBool());
    QVERIFY(service.confirmReturnSetting(proposal.value("confirmationId").toString()).value("ok").toBool());
    QTRY_COMPARE_WITH_TIMEOUT(service.returnSettingState().value("state").toString(), QString("reading_back"), 5000);
    QVERIFY(service.returnSettingState().value("writeAcknowledged").toBool());
    mavlink_message_t message{};
    mavlink_heartbeat_t heartbeat{};
    heartbeat.type = MAV_TYPE_QUADROTOR;
    heartbeat.autopilot = MAV_AUTOPILOT_PX4;
    heartbeat.base_mode = MAV_MODE_FLAG_CUSTOM_MODE_ENABLED | MAV_MODE_FLAG_SAFETY_ARMED;
    mavlink_msg_heartbeat_encode(_vehicle->id(), MAV_COMP_ID_AUTOPILOT1, &message, &heartbeat);
    QVERIFY(PreflightTestHelpers::receiveTelemetry(_vehicle, _mockLink, message));
    QCOMPARE(service.returnSettingState().value("state").toString(), QString("invalidated"));
    _vehicle->parameterManager()->getParameter(-1, "RTL_RETURN_ALT")->containerSetRawValue(10.0F);
    QVERIFY(!service.returnSettingState().value("verified").toBool());
    QVERIFY(service.draft().value("hasUnappliedRequirements").toBool());
    QCOMPARE(_mockLink->returnParameterWriteCount(), 1);
}
