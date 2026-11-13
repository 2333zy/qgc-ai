/**
 * @file FlightTaskServiceTest.cc
 * @brief Exercise human-authorized mission startup against MockLink and the native QML card.
 * @author Codex
 * @date 2026-11-11
 * @ingroup AnalyzeViewTest
 */
#include "FlightTaskServiceTest.h"

#include <QtCore/QDir>
#include <QtCore/QJsonDocument>
#include <QtCore/QScopeGuard>
#include <QtGui/QImage>
#include <QtQml/QQmlComponent>
#include <QtQml/QQmlEngine>
#include <QtQuick/QQuickItem>
#include <QtQuick/QQuickWindow>
#include <QtTest/QTest>
#include <limits>

#include "AIAssistantSettings.h"
#include "AIDiagnosticController.h"
#include "AppSettings.h"
#include "FlightTaskService.h"
#include "MissionPlanningService.h"
#include "ParameterManager.h"
#include "PlanMasterController.h"
#include "PreflightTestHelpers.h"
#include "QGCApplication.h"
#include "QGCPalette.h"
#include "SettingsManager.h"
#include "SimpleMissionItem.h"
#include "VehicleLinkManager.h"

using namespace PreflightTestHelpers;

namespace
{
QVariantMap flightDraft()
{
    return {{"coordinate_frame", "WGS84"},
            {"altitude_reference", "relative_home"},
            {"origin", "explicit"},
            {"origin_coordinate",
             QVariantMap{{"latitude", 47.397742}, {"longitude", 8.545594}, {"altitude_amsl_m", 488.0}}},
            {"takeoff_altitude_m", 30.0},
            {"default_altitude_m", 30.0},
            {"mission_speed_m_s", 3.0},
            {"waypoints", QVariantList{QVariantMap{{"name", "A"}, {"latitude", 47.398}, {"longitude", 8.546}}}},
            {"end_action", "return_to_launch"}};
}

bool uploadFlightDraft(MissionPlanningService &planning, PlanMasterController &editor)
{
    if (!planning.createDraft(flightDraft()).value("ok").toBool())
    {
        return false;
    }
    const QVariantMap draft = planning.draft();
    const QVariantMap proposal =
        planning.prepareUpload(&editor, draft.value("draftId").toString(), draft.value("revision").toInt());
    return proposal.value("ok").toBool() &&
           planning.applyAndUpload(proposal.value("applicationId").toString()).value("ok").toBool();
}

bool reportMissionStart(Vehicle *vehicle, MockLink *link)
{
    if (!vehicle || !link)
    {
        return false;
    }
    // MockLink stores missions but does not stream MISSION_CURRENT as PX4 does.
    mavlink_message_t message{};
    mavlink_mission_current_t current{};
    current.seq = 0;
    mavlink_msg_mission_current_encode(vehicle->id(), MAV_COMP_ID_AUTOPILOT1, &message, &current);
    return receiveTelemetry(vehicle, link, message);
}
}  // namespace

void FlightTaskServiceTest::monitoringTopicBinding()
{
    _connectMockLink();
    FlightTaskService service;
    QVERIFY(_prepareReady(service));
    const QStringList initial = service.monitoringTopics();
    QVERIFY(!service.setFlightMonitoring({"gps", "gps"}).value("ok").toBool());
    QVERIFY(!service.setFlightMonitoring({"control"}).value("ok").toBool());
    QCOMPARE(service.monitoringTopics(), initial);
    QVERIFY(service.setFlightMonitoring({"gps"}).value("ok").toBool());
    const QVariantMap proposal = service.prepareMissionExecution(_vehicle);
    QCOMPARE(proposal.value("monitoringTopics").toStringList(), QStringList{"gps"});
    QVERIFY(service.setFlightMonitoring({"route", "battery"}).value("pendingProposalUpdated").toBool());
    const QStringList frozen{"battery", "route"};
    QCOMPARE(service.missionExecution().value("monitoringTopics").toStringList(), frozen);
    service.confirmMissionExecution(proposal.value("requestId").toString());
    QVERIFY(service.sessions()->observing());
    QCOMPARE(service.sessions()->currentSession().value("monitoringTopics").toStringList(), frozen);
    QVERIFY(!service.setFlightMonitoring({}).value("pendingProposalUpdated").toBool());
    QVERIFY(service.monitoringTopics().isEmpty());
    QCOMPARE(service.sessions()->currentSession().value("monitoringTopics").toStringList(), frozen);
}

void FlightTaskServiceTest::verifiedDraftSessionBinding()
{
    _connectMockLink();
    FlightTaskService service;
    QVERIFY(_prepareReady(service));
    PlanMasterController editor;
    editor.setFlyView(false);
    editor.start();
    MissionPlanningService *planning = qgcApp()->missionPlanningService();
    QVERIFY(planning);
    QVERIFY(uploadFlightDraft(*planning, editor));
    QVERIFY(!service.canConfirmMission());
    const QVariantMap blocked = service.prepareMissionExecution(_vehicle);
    QCOMPARE(blocked.value("state").toString(), QStringLiteral("blocked"));
    service.confirmMissionExecution(blocked.value("requestId").toString());
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
    QTRY_COMPARE_WITH_TIMEOUT(planning->uploadState().value("state").toString(), QString("verified"), 15000);
    QVERIFY(reportMissionStart(_vehicle, _mockLink));
    QTRY_COMPARE_WITH_TIMEOUT(_vehicle->missionManager()->currentIndex(), 0, 5000);
    const QVariantMap proposal = service.prepareMissionExecution(_vehicle, true);
    QCOMPARE(proposal.value("state").toString(), QString("reviewing"));
    QCOMPARE(proposal.value("missionUpload").toMap().value("uploadId"), planning->uploadState().value("uploadId"));
    QCOMPARE(QJsonDocument::fromVariant(proposal.value("mission").toMap().value("items")).toJson(),
             QJsonDocument::fromVariant(planning->uploadState().value("mission").toMap().value("items")).toJson());
    const QString id = proposal.value("requestId").toString();
    QCOMPARE(service.completeMissionExplanation(id).value("state").toString(), QString("awaiting_confirmation"));
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
    service.confirmMissionExecution(id);
    QTRY_COMPARE_WITH_TIMEOUT(service.missionExecution().value("state").toString(), QString("waiting_takeoff"), 5000);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 1);
    const QVariantMap session = service.sessions()->currentSession();
    QVERIFY(!session.value("flightId").toString().isEmpty());
    QCOMPARE(session.value("missionUpload").toMap().value("draftId"), planning->uploadState().value("draftId"));
    QCOMPARE(session.value("missionUpload").toMap().value("revision"), planning->uploadState().value("revision"));
    QCOMPARE(QJsonDocument::fromVariant(session.value("mission")).toJson(),
             QJsonDocument::fromVariant(proposal.value("mission")).toJson());
    QVERIFY(session.value("missionUpload").toMap().value("readbackComplete").toBool());
    QVERIFY(session.value("missionUpload").toMap().value("verified").toBool());
}

void FlightTaskServiceTest::verifiedReturnSettingSessionBinding()
{
    _connectMockLink();
    FlightTaskService service;
    QVERIFY(_prepareReady(service));
    MissionPlanningService *planning = qgcApp()->missionPlanningService();
    QVariantMap input = flightDraft();
    input.insert("requested_return_altitude_m", 10.0);
    QVERIFY(planning->createDraft(input).value("ok").toBool());
    const QVariantMap draft = planning->draft();
    const QVariantMap setting = planning->prepareReturnSetting(draft.value("draftId").toString(), 1);
    QVERIFY(setting.value("ok").toBool());
    QVERIFY(planning->confirmReturnSetting(setting.value("confirmationId").toString()).value("ok").toBool());
    QTRY_VERIFY_WITH_TIMEOUT(planning->returnSettingState().value("verified").toBool(), 10000);
    PlanMasterController editor;
    editor.setFlyView(false);
    editor.start();
    const QVariantMap upload = planning->prepareUpload(&editor, draft.value("draftId").toString(), 1);
    QVERIFY(upload.value("ok").toBool());
    QVERIFY(planning->applyAndUpload(upload.value("applicationId").toString()).value("ok").toBool());
    QTRY_VERIFY_WITH_TIMEOUT(planning->uploadState().value("verified").toBool(), 15000);
    QVERIFY(reportMissionStart(_vehicle, _mockLink));
    const QVariantMap proposal = service.prepareMissionExecution(_vehicle);
    QCOMPARE(proposal.value("state").toString(), QString("awaiting_confirmation"));
    QCOMPARE(proposal.value("returnSetting").toMap().value("requestedValue").toDouble(), 10.0);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
    service.confirmMissionExecution(proposal.value("requestId").toString());
    QTRY_COMPARE_WITH_TIMEOUT(service.missionExecution().value("state").toString(), QString("waiting_takeoff"), 5000);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 1);
    const QVariantMap session = service.sessions()->currentSession();
    QCOMPARE(session.value("returnSetting").toMap().value("operationId"),
             planning->returnSettingState().value("operationId"));
    QVERIFY(session.value("returnSetting").toMap().value("readbackComplete").toBool());
}

void FlightTaskServiceTest::changedReturnSettingInvalidatesTakeoff()
{
    _connectMockLink();
    FlightTaskService service;
    QVERIFY(_prepareReady(service));
    MissionPlanningService *planning = qgcApp()->missionPlanningService();
    QVariantMap input = flightDraft();
    input.insert("requested_return_altitude_m", 10.0);
    QVERIFY(planning->createDraft(input).value("ok").toBool());
    const QVariantMap draft = planning->draft();
    const QVariantMap setting = planning->prepareReturnSetting(draft.value("draftId").toString(), 1);
    QVERIFY(setting.value("ok").toBool());
    QVERIFY(planning->confirmReturnSetting(setting.value("confirmationId").toString()).value("ok").toBool());
    QTRY_VERIFY_WITH_TIMEOUT(planning->returnSettingState().value("verified").toBool(), 10000);
    PlanMasterController editor;
    editor.setFlyView(false);
    editor.start();
    const QVariantMap upload = planning->prepareUpload(&editor, draft.value("draftId").toString(), 1);
    QVERIFY(upload.value("ok").toBool());
    QVERIFY(planning->applyAndUpload(upload.value("applicationId").toString()).value("ok").toBool());
    QTRY_VERIFY_WITH_TIMEOUT(planning->uploadState().value("verified").toBool(), 15000);
    QVERIFY(reportMissionStart(_vehicle, _mockLink));
    const QVariantMap proposal = service.prepareMissionExecution(_vehicle);
    QCOMPARE(proposal.value("state").toString(), QString("awaiting_confirmation"));
    _vehicle->parameterManager()->getParameter(-1, "RTL_DESCEND_ALT")->containerSetRawValue(15.0F);
    service.confirmMissionExecution(proposal.value("requestId").toString());
    QCOMPARE(service.missionExecution().value("state").toString(), QString("invalidated"));
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_DO_SET_MODE), 0);
    QVERIFY(!planning->uploadState().value("verified").toBool());
}

void FlightTaskServiceTest::editedDraftInvalidatesTakeoff()
{
    _connectMockLink();
    FlightTaskService service;
    QVERIFY(_prepareReady(service));
    PlanMasterController editor;
    editor.setFlyView(false);
    editor.start();
    MissionPlanningService *planning = qgcApp()->missionPlanningService();
    QVERIFY(planning);
    QVERIFY(uploadFlightDraft(*planning, editor));
    QTRY_COMPARE_WITH_TIMEOUT(planning->uploadState().value("state").toString(), QString("verified"), 15000);
    QVERIFY(reportMissionStart(_vehicle, _mockLink));
    QTRY_COMPARE_WITH_TIMEOUT(_vehicle->missionManager()->currentIndex(), 0, 5000);
    const QVariantMap proposal = service.prepareMissionExecution(_vehicle);
    QCOMPARE(proposal.value("state").toString(), QString("awaiting_confirmation"));
    auto *items = editor.missionController()->visualItems();
    QVERIFY(items && items->count() > 2);
    auto *waypoint = qobject_cast<SimpleMissionItem *>(items->get(2));
    QVERIFY(waypoint);
    waypoint->altitude()->setRawValue(35);
    // Immediate click, before the background binding timer, must still perform the live comparison.
    service.confirmMissionExecution(proposal.value("requestId").toString());
    QCOMPARE(service.missionExecution().value("state").toString(), QString("invalidated"));
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_DO_SET_MODE), 0);
}

bool FlightTaskServiceTest::_prepareReady(FlightTaskService &service, bool withSpeedSetting)
{
    if (!_vehicle || !_mockLink) return false;
    _mockLink->setBattery2VoltageAvailable(true);
    if (!provideMissionRoute(_vehicle, withSpeedSetting)) return false;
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

void FlightTaskServiceTest::_nativeReadiness_data()
{
    QTest::addColumn<QString>("change");
    QTest::addColumn<bool>("allowed");
    QTest::newRow("native-permission-without-local-report") << QString() << true;
    QTest::newRow("no-native-report") << QStringLiteral("missing") << false;
    QTest::newRow("mission-permission-unknown") << QStringLiteral("unknown") << false;
    QTest::newRow("can-arm-but-cannot-start-mission") << QStringLiteral("denied") << false;
    QTest::newRow("local-battery-threshold-ignored") << QStringLiteral("battery") << true;
    QTest::newRow("invalid-home-not-an-extra-gate") << QStringLiteral("home") << true;
}

void FlightTaskServiceTest::_nativeReadiness()
{
    QFETCH(QString, change);
    QFETCH(bool, allowed);
    _connectMockLink();
    FlightTaskService service;
    QVERIFY(_prepareReady(service));
    auto *report = _vehicle->healthAndArmingCheckReport();
    if (change == "missing") report->invalidate();
    else if (change == "unknown") report->setModeGroups(1, -1);
    else if (change == "denied") {
        report->update(MAV_COMP_ID_AUTOPILOT1, permissionResults(false), 0);
        QVERIFY(report->canArm());
        QVERIFY(!report->canStartMission());
    } else if (change == "battery") service.preflight()->setMinimumBatteryPercent(100);
    else if (change == "home") QVERIFY(provideHomeTelemetry(_vehicle, _mockLink, 1000000000));
    QCOMPARE(service.canConfirmMission(), allowed);
    QCOMPARE(service.missionReadiness().value("source").toString(), QStringLiteral("flight_controller"));
    QVERIFY(service.preflight()->report().isEmpty());
    const QVariantMap request = service.prepareMissionExecution(_vehicle);
    QCOMPARE(request.value("state").toString(), allowed ? QStringLiteral("awaiting_confirmation") : QStringLiteral("blocked"));
    service.confirmMissionExecution("wrong-id");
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

void FlightTaskServiceTest::_explanationBeforeTakeoffCard()
{
    _connectMockLink();
    FlightTaskService service;
    QVERIFY(_prepareReady(service));
    const QVariantMap review = service.prepareMissionExecution(_vehicle, true);
    const QString id = review.value("requestId").toString();
    QCOMPARE(review.value("state").toString(), QStringLiteral("reviewing"));
    QVERIFY(review.value("awaitingExplanation").toBool());
    QVERIFY(review.value("readiness").toMap().value("canConfirm").toBool());
    QVERIFY(review.value("expiresAtUtc").toString().isEmpty());
    service.confirmMissionExecution(id);
    QCOMPARE(service.missionExecution(), review);

    QQmlEngine engine;
    engine.addImportPath(QStringLiteral("qrc:/qml"));
    QQmlComponent component(&engine, QUrl(QStringLiteral("qrc:/qml/QGroundControl/AnalyzeView/AIMissionPanel.qml")));
    QVERIFY2(component.isReady(), qPrintable(component.errorString()));
    const QVariantMap properties{{QStringLiteral("taskService"), QVariant::fromValue<QObject *>(&service)}};
    QScopedPointer<QObject> panel(component.createWithInitialProperties(properties));
    QVERIFY2(panel, qPrintable(component.errorString()));
    auto *visual = qobject_cast<QQuickItem *>(panel.data());
    QVERIFY(visual);
    // Effective visibility requires a displayed parent, so test the same window lifecycle as the assistant.
    QQuickWindow window;
    visual->setParentItem(window.contentItem());
    visual->setWidth(720);
    window.resize(720, 600);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QVERIFY(!panel->property("visible").toBool());
    QObject *button = panel->findChild<QObject *>(QStringLiteral("confirmMissionExecutionButton"));
    QVERIFY(button);
    QVERIFY(!button->property("enabled").toBool());

    QCOMPARE(service.completeMissionExplanation("wrong-request"), review);
    const QVariantMap published = service.completeMissionExplanation(id);
    QCOMPARE(published.value("state").toString(), QStringLiteral("awaiting_confirmation"));
    QVERIFY(!published.value("awaitingExplanation").toBool());
    QCOMPARE(published.value("missionPlan"), review.value("missionPlan"));
    QTRY_VERIFY(panel->property("visible").toBool());
    QTRY_VERIFY(button->property("enabled").toBool());
    QCOMPARE(service.completeMissionExplanation(id), published);
    QCOMPARE(service.prepareMissionExecution(_vehicle, true), published);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_DO_SET_MODE), 0);
    service.cancelMissionExecution(id);
    // The synchronized route remains reusable after cancellation; no upload is needed while current item is 0.
    const QVariantMap retry = service.prepareMissionExecution(_vehicle, true);
    QCOMPARE(retry.value("state").toString(), QStringLiteral("reviewing"));
    QCOMPARE(retry.value("missionPlan"), published.value("missionPlan"));
    QVERIFY(retry.value("requestId") != published.value("requestId"));
    service.cancelMissionExecution(retry.value("requestId").toString());
}

void FlightTaskServiceTest::_explanationRevalidation_data()
{
    QTest::addColumn<QString>("change");
    QTest::newRow("route-changed") << QStringLiteral("route");
    QTest::newRow("permission-withdrawn") << QStringLiteral("permission");
    QTest::newRow("cancelled") << QStringLiteral("cancel");
}

void FlightTaskServiceTest::_explanationRevalidation()
{
    QFETCH(QString, change);
    _connectMockLink();
    FlightTaskService service;
    QVERIFY(_prepareReady(service));
    const QVariantMap review = service.prepareMissionExecution(_vehicle, true);
    const QString id = review.value("requestId").toString();
    if (change == QStringLiteral("route"))
    {
        const auto &items = _vehicle->missionManager()->missionItems();
        QVERIFY(items.size() > 1);
        items.at(1)->setParam7(80);
    }
    else if (change == QStringLiteral("permission"))
    {
        _vehicle->healthAndArmingCheckReport()->update(MAV_COMP_ID_AUTOPILOT1, permissionResults(false), 0);
    }
    else
    {
        service.cancelMissionExecution(id);
    }
    const QVariantMap result = service.completeMissionExplanation(id);
    QCOMPARE(result.value("state").toString(),
             change == QStringLiteral("cancel") ? QStringLiteral("cancelled") : QStringLiteral("invalidated"));
    QVERIFY(!result.value("awaitingExplanation").toBool());
    QCOMPARE(result.value("requestId"), review.value("requestId"));
    QCOMPARE(result.value("missionPlan"), review.value("missionPlan"));
    service.confirmMissionExecution(id);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_DO_SET_MODE), 0);
}

void FlightTaskServiceTest::_confirmationDeadlineStartsAfterExplanation()
{
    _connectMockLink();
    FlightTaskService service;
    QVERIFY(_prepareReady(service));
    // A zero human-review timeout must not expire the preceding explanation stage.
    service._confirmationTimeoutMs = 0;
    const QVariantMap review = service.prepareMissionExecution(_vehicle, true);
    service._refreshMissionExecution();
    QCOMPARE(service.missionExecution().value("state").toString(), QStringLiteral("reviewing"));
    const QVariantMap published = service.completeMissionExplanation(review.value("requestId").toString());
    QCOMPARE(published.value("state").toString(), QStringLiteral("awaiting_confirmation"));
    QVERIFY(!published.value("expiresAtUtc").toString().isEmpty());
    service._refreshMissionExecution();
    QCOMPARE(service.missionExecution().value("state").toString(), QStringLiteral("expired"));
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
}

void FlightTaskServiceTest::_proposalInvalidation_data()
{
    QTest::addColumn<QString>("change");
    for (const QString &change : {QStringLiteral("expiry"), QStringLiteral("permission"), QStringLiteral("mission"),
        QStringLiteral("missing"), QStringLiteral("link-reset"), QStringLiteral("vehicle"), QStringLiteral("disconnect")}) {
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
    else if (change == "permission") _vehicle->healthAndArmingCheckReport()->update(MAV_COMP_ID_AUTOPILOT1, permissionResults(false), 0);
    else if (change == "mission") _vehicle->missionManager()->missionItems().at(1)->setParam7(30);
    else if (change == "missing") _vehicle->healthAndArmingCheckReport()->invalidate();
    else if (change == "link-reset") emit _vehicle->vehicleLinkManager()->primaryLinkChanged();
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
    QVERIFY(service.preflight()->report().isEmpty());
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
    QTest::addColumn<QString>("stage");
    QTest::newRow("awaiting-confirmation") << QStringLiteral("awaiting_confirmation");
    QTest::newRow("before-arming") << QStringLiteral("setting_mode");
    QTest::newRow("arming") << QStringLiteral("arming");
    QTest::newRow("waiting-for-takeoff") << QStringLiteral("waiting_takeoff");
}

void FlightTaskServiceTest::_missionStartHomeUpdateAfterArming()
{
    QFETCH(QString, stage);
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
        if (state == stage && !homeReceived) updateHome();
    });
    if (stage == "awaiting_confirmation") {
        updateHome();
        service._refreshMissionExecution();
        QCOMPARE(service.missionExecution().value("state").toString(), QStringLiteral("awaiting_confirmation"));
        QCOMPARE(service.missionExecution().value("requestId"), proposal.value("requestId"));
    }
    service.confirmMissionExecution(id);
    QTRY_COMPARE_WITH_TIMEOUT(service.missionExecution().value("state").toString(), QStringLiteral("waiting_takeoff"), 5000);
    QVERIFY(homeReceived);
    service._advanceMissionStart(); // Also exercises the snapshot comparison.
    QCOMPARE(service.missionExecution().value("state").toString(), QStringLiteral("waiting_takeoff"));
    if (stage != "awaiting_confirmation") QVERIFY(service.sessions()->currentSession().value("homeReferenceChanged").toBool());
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
    QCOMPARE(repeated.value("state").toString(), QStringLiteral("blocked")); // An unresolved flight observation prevents a retry.
}

void FlightTaskServiceTest::_missionStartInterrupted_data()
{
    QTest::addColumn<QString>("change");
    for (const QString &change : {QStringLiteral("permission"), QStringLiteral("route"), QStringLiteral("current-item"), QStringLiteral("reupload"),
        QStringLiteral("missing"), QStringLiteral("link-reset"), QStringLiteral("vehicle"), QStringLiteral("disconnect")}) {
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
    if (change == "permission") _vehicle->healthAndArmingCheckReport()->update(MAV_COMP_ID_AUTOPILOT1, permissionResults(false), 0);
    else if (change == "route") _vehicle->missionManager()->missionItems().at(1)->setParam7(30);
    else if (change == "current-item") {
        mavlink_message_t message{};
        mavlink_mission_current_t current{};
        current.seq = 1;
        mavlink_msg_mission_current_encode(_vehicle->id(), MAV_COMP_ID_AUTOPILOT1, &message, &current);
        QVERIFY(receiveTelemetry(_vehicle, _mockLink, message));
    } else if (change == "reupload") QVERIFY(provideMissionRoute(_vehicle));
    else if (change == "missing") _vehicle->healthAndArmingCheckReport()->invalidate();
    else if (change == "link-reset") emit _vehicle->vehicleLinkManager()->primaryLinkChanged();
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
    // Explicitly select the local fallback so this test never depends on a developer's model settings.
    Fact *model = SettingsManager::instance()->aiAssistantSettings()->modelName();
    const QVariant previous_model = model->rawValue();
    const auto restore_model = qScopeGuard([&] { model->setRawValue(previous_model); });
    model->setRawValue(QString());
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
    QVERIFY(confirm->property("enabled").toBool());
    QVERIFY(!panel->findChild<QObject *>(QStringLiteral("missionReviewCheckBox")));
    QObject *summary = panel->findChild<QObject *>(QStringLiteral("missionPlanSummary"));
    QVERIFY(summary);
    QCOMPARE(summary->property("text").toString(),
             request.value("missionPlan").toMap().value("summaryText").toString());
    QVERIFY(!summary->property("text").toString().isEmpty());
    {
        QScopedPointer<QObject> recreated(component.createWithInitialProperties(properties));
        QVERIFY(recreated);
        QCOMPARE(recreated->property("execution").toMap().value("requestId"), request.value("requestId"));
        QObject *recreated_confirm = recreated->findChild<QObject *>(QStringLiteral("confirmMissionExecutionButton"));
        QVERIFY(recreated_confirm);
        QVERIFY(recreated_confirm->property("enabled").toBool());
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
    QCOMPARE(summary->property("text").toString(),
             request.value("missionPlan").toMap().value("summaryText").toString());
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
    for (const QList<QVariant> &notification : warnings) {
        const auto errors = notification.first().value<QList<QQmlError>>();
        for (const QQmlError &error : errors) QVERIFY2(!error.url().fileName().startsWith(QStringLiteral("AIMissionPanel")), qPrintable(error.toString()));
    }
}

void FlightTaskServiceTest::_missionPanelSingleTakeoffClick()
{
    _connectMockLink();
    FlightTaskService service;
    QVERIFY(_prepareReady(service, true));
    const QVariantMap request = service.prepareMissionExecution(_vehicle);
    QCOMPARE(request.value("state").toString(), QStringLiteral("awaiting_confirmation"));
    QQmlEngine engine;
    engine.addImportPath(QStringLiteral("qrc:/qml"));
    QQmlComponent component(&engine, QUrl(QStringLiteral("qrc:/qml/QGroundControl/AnalyzeView/AIMissionPanel.qml")));
    QVERIFY2(component.isReady(), qPrintable(component.errorString()));
    const QVariantMap properties{{QStringLiteral("taskService"), QVariant::fromValue<QObject *>(&service)}};
    QScopedPointer<QObject> panel(component.createWithInitialProperties(properties));
    QVERIFY2(panel, qPrintable(component.errorString()));
    auto *visual = qobject_cast<QQuickItem *>(panel.data());
    QVERIFY(visual);
    auto *button = panel->findChild<QQuickItem *>(QStringLiteral("confirmMissionExecutionButton"));
    QVERIFY(button);
    QQuickWindow window;
    visual->setParentItem(window.contentItem());
    visual->setWidth(720);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QTest::qWait(100);
    visual->setHeight(visual->implicitHeight());
    window.resize(720, qCeil(visual->implicitHeight()));
    QTest::qWait(100);
    QVERIFY(button->isVisible());
    QVERIFY(button->isEnabled());
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
    const QPoint center = button->mapToScene(QPointF(button->width() / 2, button->height() / 2)).toPoint();
    QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, center);
    QTRY_COMPARE_WITH_TIMEOUT(service.missionExecution().value("state").toString(), QStringLiteral("waiting_takeoff"),
                              5000);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 1);
    QVERIFY(!button->isEnabled());
    // Even a second signal invocation cannot reuse the consumed authorization.
    QVERIFY(QMetaObject::invokeMethod(button, "clicked"));
    QTest::qWait(100);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 1);
    QCOMPARE(service.missionExecution().value("requestId"), request.value("requestId"));
}
