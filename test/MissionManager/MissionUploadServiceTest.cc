/**
 * @file MissionUploadServiceTest.cc
 * @brief Distinguish upload ACK from downloaded task evidence and from flight commands.
 * @author Codex
 * @date 2026-11-12
 * @ingroup MissionManagerTest
 */
#include "MissionUploadServiceTest.h"

#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtTest/QSignalSpy>
#include <QtTest/QTest>
#include <cmath>
#include <limits>

#include "GeoFenceManager.h"
#include "MissionManager.h"
#include "MissionPlanningService.h"
#include "MissionUploadService.h"
#include "MultiVehicleManager.h"
#include "PlanMasterController.h"
#include "RallyPointManager.h"
#include "SimpleMissionItem.h"
#include "Vehicle.h"

namespace
{
QVariantMap request()
{
    return {
        {"coordinate_frame", "WGS84"},
        {"altitude_reference", "relative_home"},
        {"origin", "explicit"},
        {"origin_coordinate",
         QVariantMap{{"latitude", 47.397742}, {"longitude", 8.545594}, {"altitude_amsl_m", 488.0}}},
        {"takeoff_altitude_m", 30.0},
        {"default_altitude_m", 30.0},
        {"mission_speed_m_s", 3.3},
        {"waypoints", QVariantList{QVariantMap{{"name", "A"}, {"latitude", 47.397812345}, {"longitude", 8.546123456}}}},
        {"end_action", "return_to_launch"}};
}

QVariantMap prepare(MissionPlanningService &service, PlanMasterController &editor)
{
    return service.prepareUpload(&editor, service.draft().value("draftId").toString(),
                                 service.draft().value("revision").toInt());
}

bool start(MissionPlanningService &service, PlanMasterController &editor)
{
    const QVariantMap proposal = prepare(service, editor);
    return proposal.value("ok").toBool() &&
           service.applyAndUpload(proposal.value("applicationId").toString()).value("ok").toBool();
}
}  // namespace

void MissionUploadServiceTest::comparison_data()
{
    QTest::addColumn<QString>("change");
    QTest::addColumn<bool>("matches");
    QTest::newRow("unchanged") << QString() << true;
    QTest::newRow("wire-precision") << QString("rounding") << true;
    QTest::newRow("optional-yaw") << QString("yaw") << true;
    QTest::newRow("height-changed") << QString("height") << false;
    QTest::newRow("coordinate-changed") << QString("coordinate") << false;
    QTest::newRow("speed-changed") << QString("speed") << false;
    QTest::newRow("frame-changed") << QString("frame") << false;
    QTest::newRow("command-changed") << QString("command") << false;
    QTest::newRow("sequence-changed") << QString("sequenceNumber") << false;
    QTest::newRow("continue-changed") << QString("autoContinue") << false;
    QTest::newRow("missing-item") << QString("count") << false;
    QTest::newRow("null-height") << QString("null") << false;
    QTest::newRow("short-parameters") << QString("short") << false;
}

void MissionUploadServiceTest::comparison()
{
    QFETCH(QString, change);
    QFETCH(bool, matches);
    QJsonArray parameters{0.0, 3.3, 0.0, 0.0, 47.397812345, 8.546123456, 30.0};
    if (change == "yaw")
    {
        parameters[3] = QJsonValue::Null;
    }
    QJsonObject item{{"sequenceNumber", 0},
                     {"command", MAV_CMD_NAV_WAYPOINT},
                     {"frame", MAV_FRAME_GLOBAL_RELATIVE_ALT},
                     {"autoContinue", true},
                     {"parameters", parameters}};
    const QJsonObject expected{{"items", QJsonArray{item}}};
    if (change == "rounding")
    {
        parameters[1] = static_cast<double>(static_cast<float>(3.3));
        parameters[4] = 47.3978123;
        parameters[5] = 8.5461234;
    }
    else if (change == "height")
    {
        parameters[6] = 31.0;
    }
    else if (change == "coordinate")
    {
        parameters[4] = 47.397813;
    }
    else if (change == "speed")
    {
        parameters[1] = 3.4;
    }
    else if (change == "null")
    {
        parameters[6] = QJsonValue::Null;
    }
    else if (change == "short")
    {
        parameters.removeLast();
    }
    else if (change == "frame" || change == "command" || change == "sequenceNumber")
    {
        item.insert(change, item.value(change).toInt() + 1);
    }
    else if (change == "autoContinue")
    {
        item.insert(change, false);
    }
    item.insert("parameters", parameters);
    const QJsonObject actual{{"items", change == "count" ? QJsonArray{} : QJsonArray{item}}};
    QCOMPARE(MissionUploadService::compare(expected, actual).isEmpty(), matches);
}

void MissionUploadServiceTest::uploadRequiresSeparateHumanToken()
{
    _connectMockLink();
    PlanMasterController editor;
    editor.setFlyView(false);
    editor.start();
    MissionPlanningService service;
    QVERIFY(service.createDraft(request()).value("ok").toBool());
    const QVariantMap draft = service.draft();
    const QJsonDocument original = editor.saveToJson();
    const QVariantMap proposal = prepare(service, editor);
    QVERIFY2(proposal.value("ok").toBool(), qPrintable(QJsonDocument::fromVariant(proposal).toJson()));
    QCOMPARE(editor.saveToJson(), original);
    QVERIFY(!service.uploads()->busy());
    QVERIFY(!service.applyAndUpload("wrong-token").value("ok").toBool());
    service.dismissApplication(proposal.value("applicationId").toString());
    QVERIFY(!service.applyAndUpload(proposal.value("applicationId").toString()).value("ok").toBool());
    const QVariantMap local = service.prepareApplication(&editor, draft.value("draftId").toString(), 1);
    QVERIFY(local.value("ok").toBool());
    QVERIFY(!service.applyAndUpload(local.value("applicationId").toString()).value("ok").toBool());
    QCOMPARE(editor.saveToJson(), original);
    QVERIFY(service.uploadState().isEmpty());
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_DO_SET_MODE), 0);
}

void MissionUploadServiceTest::uploadAndReadback()
{
    _connectMockLink();
    PlanMasterController editor;
    editor.setFlyView(false);
    editor.start();
    editor.geoFenceController()->addInclusionCircle(QGeoCoordinate(47.398, 8.545), QGeoCoordinate(47.396, 8.547));
    editor.rallyPointController()->addPoint(QGeoCoordinate(47.397, 8.546, 10));
    const QJsonObject original = editor.saveToJson().object();
    MissionPlanningService service;
    QVERIFY(service.createDraft(request()).value("ok").toBool());
    const QVariantMap draft = service.draft();
    QSignalSpy verified(service.uploads(), &MissionUploadService::verified);
    QSignalSpy sent(_vehicle->missionManager(), &MissionManager::sendComplete);
    QSignalSpy downloaded(_vehicle->missionManager(), &MissionManager::newMissionItemsAvailable);
    QVERIFY(start(service, editor));
    QVERIFY(service.hasDraft());
    QTRY_COMPARE_WITH_TIMEOUT(service.uploadState().value("state").toString(), QString("verified"), 15000);
    QCOMPARE(sent.size(), 1);
    QCOMPARE(downloaded.size(), 1);
    QCOMPARE(verified.size(), 1);
    QVERIFY(!service.hasDraft());
    const QVariantMap state = service.uploadState();
    QVERIFY(state.value("uploadAcknowledged").toBool());
    QVERIFY(state.value("readbackComplete").toBool());
    QCOMPARE(state.value("draftId"), draft.value("draftId"));
    QCOMPARE(state.value("revision"), draft.value("revision"));
    QCOMPARE(state.value("mission").toMap().value("itemCount").toInt(), 4);
    QVERIFY(service.uploads()->executionProblems(_vehicle).isEmpty());
    QCOMPARE(service.uploads()->verifiedBinding(_vehicle).value("uploadId"), state.value("uploadId"));
    const QJsonObject applied = editor.saveToJson().object();
    QCOMPARE(applied.value("geoFence"), original.value("geoFence"));
    QCOMPARE(applied.value("rallyPoints"), original.value("rallyPoints"));
    QVERIFY(_vehicle->geoFenceManager()->missionItems().isEmpty());
    QVERIFY(_vehicle->rallyPointManager()->missionItems().isEmpty());
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_DO_SET_MODE), 0);
}

void MissionUploadServiceTest::failedUploadAndRetry()
{
    _connectMockLink();
    PlanMasterController editor;
    editor.setFlyView(false);
    editor.start();
    MissionPlanningService service;
    QVERIFY(service.createDraft(request()).value("ok").toBool());
    _mockLink->setMissionItemFailureMode(MockLinkMissionItemHandler::FailWriteFinalAckErrorAck, MAV_MISSION_ERROR);
    QVERIFY(start(service, editor));
    QTRY_COMPARE_WITH_TIMEOUT(service.uploadState().value("state").toString(), QString("failed"), 15000);
    QVERIFY(service.hasDraft());
    QVERIFY(!service.uploads()->executionProblems(_vehicle).isEmpty());
    QVERIFY(!service.uploadState().value("readbackComplete").toBool());
    QTRY_VERIFY(!_vehicle->missionManager()->inProgress());
    _mockLink->setMissionItemFailureMode(MockLinkMissionItemHandler::FailNone, MAV_MISSION_ACCEPTED);
    QVERIFY(start(service, editor));
    QTRY_COMPARE_WITH_TIMEOUT(service.uploadState().value("state").toString(), QString("verified"), 15000);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
}

void MissionUploadServiceTest::failedReadback()
{
    _connectMockLink();
    PlanMasterController editor;
    editor.setFlyView(false);
    editor.start();
    MissionPlanningService service;
    QVERIFY(service.createDraft(request()).value("ok").toBool());
    _mockLink->setMissionItemFailureMode(MockLinkMissionItemHandler::FailReadRequest0ErrorAck, MAV_MISSION_ERROR);
    QVERIFY(start(service, editor));
    QTRY_COMPARE_WITH_TIMEOUT(service.uploadState().value("state").toString(), QString("failed"), 15000);
    QVERIFY(service.uploadState().value("uploadAcknowledged").toBool());
    QVERIFY(!service.uploadState().value("verified").toBool());
    QVERIFY(!service.uploadState().value("readbackComplete").toBool());
    QVERIFY(service.hasDraft());
    QVERIFY(!service.uploads()->executionProblems(_vehicle).isEmpty());
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
}

void MissionUploadServiceTest::mismatchedReadback()
{
    _connectMockLink();
    PlanMasterController editor;
    editor.setFlyView(false);
    editor.start();
    MissionPlanningService service;
    QVERIFY(service.createDraft(request()).value("ok").toBool());
    // Alter only the received cache before the verifier's readback slot, emulating a different saved aircraft task.
    connect(_vehicle->missionManager(), &MissionManager::newMissionItemsAvailable, &service,
            [this](bool)
            {
                const auto &items = _vehicle->missionManager()->missionItems();
                if (!items.isEmpty())
                {
                    items.first()->setParam2(9.0);
                }
            });
    QVERIFY(start(service, editor));
    QTRY_COMPARE_WITH_TIMEOUT(service.uploadState().value("state").toString(), QString("mismatch"), 15000);
    QVERIFY(!service.uploadState().value("differences").toStringList().isEmpty());
    QVERIFY(service.hasDraft());
    QVERIFY(service.uploads()->verifiedBinding(_vehicle).isEmpty());
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
}

void MissionUploadServiceTest::bindingInvalidation_data()
{
    QTest::addColumn<QString>("change");
    QTest::newRow("map-edited") << QString("map");
    QTest::newRow("new-sync") << QString("sync");
    QTest::newRow("aircraft-switched-away-and-back") << QString("vehicle");
    QTest::newRow("link-changed") << QString("link");
    QTest::newRow("timeout") << QString("timeout");
    QTest::newRow("draft-revised") << QString("draft");
}

void MissionUploadServiceTest::bindingInvalidation()
{
    QFETCH(QString, change);
    _connectMockLink();
    PlanMasterController editor;
    editor.setFlyView(false);
    editor.start();
    MissionPlanningService service;
    QVERIFY(service.createDraft(request()).value("ok").toBool());
    QVERIFY(start(service, editor));
    if (change == "timeout")
    {
        QVERIFY(QMetaObject::invokeMethod(&service.uploads()->watchdog_, "timeout"));
        QCOMPARE(service.uploadState().value("state").toString(), QString("failed"));
        QTRY_VERIFY(!_vehicle->missionManager()->inProgress());
        QVERIFY(!service.uploadState().value("verified").toBool());
        return;
    }
    QTRY_COMPARE_WITH_TIMEOUT(service.uploadState().value("state").toString(), QString("verified"), 15000);
    if (change == "map")
    {
        auto *items = editor.missionController()->visualItems();
        QVERIFY(items && items->count() > 2);
        auto *waypoint = qobject_cast<SimpleMissionItem *>(items->get(2));
        QVERIFY(waypoint);
        waypoint->altitude()->setRawValue(35);
        QVERIFY(!service.uploads()->executionProblems(_vehicle).isEmpty());
    }
    else if (change == "sync")
    {
        _vehicle->missionManager()->loadFromVehicle();
    }
    else if (change == "vehicle")
    {
        // Exercise loss of authorization even when the active pointer returns to the same vehicle.
        QVERIFY(QMetaObject::invokeMethod(MultiVehicleManager::instance(), "activeVehicleChanged",
                                          Q_ARG(Vehicle *, _vehicle)));
    }
    else if (change == "link")
    {
        QVERIFY(QMetaObject::invokeMethod(_vehicle->vehicleLinkManager(), "primaryLinkChanged"));
    }
    else if (change == "draft")
    {
        QVERIFY(service.createDraft(request()).value("ok").toBool());
    }
    QTRY_COMPARE(service.uploadState().value("state").toString(), QString("invalidated"));
    QVERIFY(service.uploads()->verifiedBinding(_vehicle).isEmpty());
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
}

void MissionUploadServiceTest::preparationConflicts_data()
{
    QTest::addColumn<QString>("change");
    QTest::newRow("editor") << QString("editor");
    QTest::newRow("draft") << QString("draft");
    QTest::newRow("armed") << QString("armed");
    QTest::newRow("link") << QString("link");
    QTest::newRow("another-sync") << QString("sync");
}

void MissionUploadServiceTest::preparationConflicts()
{
    QFETCH(QString, change);
    _connectMockLink();
    PlanMasterController editor;
    editor.setFlyView(false);
    editor.start();
    MissionPlanningService service;
    QVERIFY(service.createDraft(request()).value("ok").toBool());
    const QVariantMap proposal = prepare(service, editor);
    QVERIFY(proposal.value("ok").toBool());
    if (change == "editor")
    {
        editor.missionController()->insertSimpleMissionItem(QGeoCoordinate(47.4, 8.55), -1);
    }
    else if (change == "draft")
    {
        QVariantMap updated = request();
        updated.insert("mission_speed_m_s", 4.0);
        QVERIFY(service.createDraft(updated).value("ok").toBool());
    }
    else if (change == "armed")
    {
        _vehicle->setArmed(true, false);
        QTRY_VERIFY(_vehicle->armed());
    }
    else if (change == "sync")
    {
        _vehicle->missionManager()->loadFromVehicle();
        QTRY_VERIFY(!_vehicle->missionManager()->inProgress());
    }
    else
    {
        QVERIFY(QMetaObject::invokeMethod(_vehicle->vehicleLinkManager(), "primaryLinkChanged"));
    }
    const QJsonDocument before = editor.saveToJson();
    QVERIFY(!service.applyAndUpload(proposal.value("applicationId").toString()).value("ok").toBool());
    QCOMPARE(editor.saveToJson(), before);
    QVERIFY(service.uploadState().isEmpty());
}

void MissionUploadServiceTest::offlineAndPendingRequirements()
{
    PlanMasterController offline;
    offline.setFlyView(false);
    offline.start();
    MissionPlanningService service;
    QVERIFY(service.createDraft(request()).value("ok").toBool());
    QVERIFY(!prepare(service, offline).value("ok").toBool());
    _connectMockLink();
    PlanMasterController editor;
    editor.setFlyView(false);
    editor.start();
    QVariantMap pending = request();
    pending.insert("requested_return_altitude_m", 10.0);
    QVERIFY(service.createDraft(pending).value("ok").toBool());
    QVERIFY(!prepare(service, editor).value("ok").toBool());
    QVERIFY(service.uploadState().isEmpty());
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
}

void MissionUploadServiceTest::homeDriftPreservesVerification()
{
    _connectMockLink();
    // Establish a Home sample explicitly: MockLink's initial connection does not guarantee one yet.
    mavlink_home_position_t initial{};
    initial.latitude = 473977420;
    initial.longitude = 85455940;
    initial.altitude = 488000;
    mavlink_message_t message{};
    mavlink_msg_home_position_encode(_vehicle->id(), MAV_COMP_ID_AUTOPILOT1, &message, &initial);
    QVERIFY(QMetaObject::invokeMethod(_vehicle, "_mavlinkMessageReceived", Qt::DirectConnection,
                                      Q_ARG(LinkInterface *, _mockLink), Q_ARG(mavlink_message_t, message)));
    PlanMasterController editor;
    editor.setFlyView(false);
    editor.start();
    MissionPlanningService service;
    QVERIFY(service.createDraft(request()).value("ok").toBool());
    QVERIFY(start(service, editor));
    QTRY_COMPARE_WITH_TIMEOUT(service.uploadState().value("state").toString(), QString("verified"), 15000);
    const QGeoCoordinate home = _vehicle->homePosition();
    QVERIFY(home.isValid());
    mavlink_home_position_t update{};
    update.latitude = static_cast<int>(home.latitude() * 1e7) + 1;
    update.longitude = static_cast<int>(home.longitude() * 1e7) + 1;
    update.altitude = static_cast<int>(home.altitude() * 1000) + 10;
    mavlink_msg_home_position_encode(_vehicle->id(), MAV_COMP_ID_AUTOPILOT1, &message, &update);
    QVERIFY(QMetaObject::invokeMethod(_vehicle, "_mavlinkMessageReceived", Qt::DirectConnection,
                                      Q_ARG(LinkInterface *, _mockLink), Q_ARG(mavlink_message_t, message)));
    service.uploads()->checkBinding();
    QCOMPARE(service.uploadState().value("state").toString(), QString("verified"));
    QVERIFY(service.uploads()->executionProblems(_vehicle).isEmpty());
}
