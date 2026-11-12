/**
 * @file MissionPlanningServiceTest.cc
 * @brief Verify invalid or stale draft requests cannot replace valid local state.
 * @author Codex
 * @date 2026-11-12
 * @ingroup MissionManagerTest
 */
#include "MissionPlanningServiceTest.h"

#include <QtCore/QFile>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QScopeGuard>
#include <QtCore/QTemporaryDir>
#include <QtTest/QSignalSpy>
#include <QtTest/QTest>
#include <limits>

#include "AppSettings.h"
#include "MissionManager.h"
#include "MissionPlanningService.h"
#include "MissionSettingsItem.h"
#include "PlanMasterController.h"
#include "SettingsManager.h"
#include "SimpleMissionItem.h"
#include "SpeedSection.h"
#include "Vehicle.h"

namespace
{
QVariantMap request()
{
    return {{"coordinate_frame", "WGS84"},
            {"altitude_reference", "relative_home"},
            {"origin", "explicit"},
            {"origin_coordinate",
             QVariantMap{{"latitude", 47.397742}, {"longitude", 8.545594}, {"altitude_amsl_m", 488.0}}},
            {"takeoff_altitude_m", 30.0},
            {"default_altitude_m", 30.0},
            {"mission_speed_m_s", 5.0},
            {"waypoints", QVariantList{QVariantMap{{"name", "A"}, {"latitude", 47.3978}, {"longitude", 8.5461}},
                                       QVariantMap{{"name", "B"}, {"latitude", 47.3980}, {"longitude", 8.5465}},
                                       QVariantMap{{"name", "C"}, {"latitude", 47.3976}, {"longitude", 8.5468}}}},
            {"end_action", "return_to_launch"}};
}

QByteArray executionItems(const QJsonObject &mission)
{
    QJsonArray result;
    for (const QJsonValue &value : mission.value("items").toArray())
    {
        QJsonObject item = value.toObject();
        // QGC refreshes this editor cache on load even for relative-Home items. It is not sent to the aircraft.
        item.remove("AMSLAltAboveTerrain");
        result.append(item);
    }
    // Compare the persisted representation, including null for native optional NaN parameters.
    return QJsonDocument(result).toJson(QJsonDocument::Compact);
}
}  // namespace

void MissionPlanningServiceTest::validDraftAndIdempotence()
{
    MissionPlanningService service;
    QSignalSpy changes(&service, &MissionPlanningService::draftChanged);
    QVERIFY(!service.hasDraft());
    const QVariantMap result = service.createDraft(request());
    QVERIFY(result.value("ok").toBool());
    const QVariantMap draft = result.value("draft").toMap();
    QVERIFY(!draft.value("draftId").toString().isEmpty());
    QCOMPARE(draft.value("revision").toInt(), 1);
    QCOMPARE(draft.value("contentHash").toString().size(), 64);
    QCOMPARE(draft.value("source").toString(), QStringLiteral("local_draft"));
    const QVariantList points = draft.value("mission").toMap().value("waypoints").toList();
    QCOMPARE(points.size(), 3);
    QCOMPARE(points.first().toMap().value("altitude_m").toDouble(), 30.0);
    QCOMPARE(points.first().toMap().value("id").toString(), QStringLiteral("wp-1"));
    QVERIFY(service.createDraft(request()).value("ok").toBool());
    QCOMPARE(service.draft(), draft);
    QCOMPARE(changes.count(), 1);
    MissionPlanningService another;
    QVERIFY(another.createDraft(request()).value("ok").toBool());
    QCOMPARE(another.draft().value("contentHash"), draft.value("contentHash"));
    QVERIFY(another.draft().value("draftId") != draft.value("draftId"));
}

void MissionPlanningServiceTest::invalidInput_data()
{
    QTest::addColumn<QString>("field");
    QTest::addColumn<QVariant>("value");
    QTest::newRow("wrong-frame") << QStringLiteral("coordinate_frame") << QVariant("GCJ02");
    QTest::newRow("missing-frame") << QStringLiteral("coordinate_frame") << QVariant();
    QTest::newRow("wrong-height-reference") << QStringLiteral("altitude_reference") << QVariant("absolute");
    QTest::newRow("unknown-origin") << QStringLiteral("origin") << QVariant("map_center");
    QTest::newRow("invalid-origin") << QStringLiteral("origin_coordinate") << QVariant(QVariantMap{});
    QTest::newRow("negative-height") << QStringLiteral("default_altitude_m") << QVariant(-1.0);
    QTest::newRow("zero-takeoff") << QStringLiteral("takeoff_altitude_m") << QVariant(0.0);
    QTest::newRow("excessive-height") << QStringLiteral("takeoff_altitude_m") << QVariant(501.0);
    QTest::newRow("nan-height") << QStringLiteral("takeoff_altitude_m")
                                << QVariant(std::numeric_limits<double>::quiet_NaN());
    QTest::newRow("infinite-speed") << QStringLiteral("mission_speed_m_s")
                                    << QVariant(std::numeric_limits<double>::infinity());
    QTest::newRow("zero-speed") << QStringLiteral("mission_speed_m_s") << QVariant(0.0);
    QTest::newRow("excessive-speed") << QStringLiteral("mission_speed_m_s") << QVariant(20.1);
    QTest::newRow("string-speed") << QStringLiteral("mission_speed_m_s") << QVariant("5");
    QTest::newRow("boolean-speed") << QStringLiteral("mission_speed_m_s") << QVariant(true);
    QTest::newRow("empty-points") << QStringLiteral("waypoints") << QVariant(QVariantList{});
    QTest::newRow("wrong-point-type") << QStringLiteral("waypoints") << QVariant(QVariantList{42});
    QTest::newRow("missing-coordinate") << QStringLiteral("waypoints")
                                        << QVariant(QVariantList{QVariantMap{{"latitude", 30.0}}});
    QTest::newRow("invalid-latitude") << QStringLiteral("waypoints")
                                      << QVariant(QVariantList{QVariantMap{{"latitude", 181.0}, {"longitude", 30.0}}});
    QTest::newRow("invalid-longitude") << QStringLiteral("waypoints")
                                       << QVariant(QVariantList{QVariantMap{{"latitude", 30.0}, {"longitude", 181.0}}});
    QTest::newRow("invalid-point-height")
        << QStringLiteral("waypoints")
        << QVariant(QVariantList{QVariantMap{{"latitude", 30.0}, {"longitude", 31.0}, {"altitude_m", -1.0}}});
    QTest::newRow("unsupported-command") << QStringLiteral("waypoints")
                                         << QVariant(QVariantList{QVariantMap{
                                                {"latitude", 30.0}, {"longitude", 31.0}, {"command", "jump"}}});
    QTest::newRow("unsupported-end") << QStringLiteral("end_action") << QVariant("wait_and_relaunch");
    QTest::newRow("unsupported-field") << QStringLiteral("automatic_upload") << QVariant(true);
}

void MissionPlanningServiceTest::invalidInput()
{
    QFETCH(QString, field);
    QFETCH(QVariant, value);
    MissionPlanningService service;
    QVERIFY(service.createDraft(request()).value("ok").toBool());
    const QVariantMap original = service.draft();
    QSignalSpy changes(&service, &MissionPlanningService::draftChanged);
    QVariantMap invalid = request();
    invalid.insert(field, value);
    const QVariantMap result = service.createDraft(invalid);
    QVERIFY(!result.value("ok").toBool());
    QVERIFY(!result.value("errors").toList().isEmpty());
    QCOMPARE(service.draft(), original);
    QCOMPARE(changes.count(), 0);
}

void MissionPlanningServiceTest::versionedReplacementAndCancel()
{
    MissionPlanningService service;
    QVERIFY(service.createDraft(request()).value("ok").toBool());
    const QString id = service.draft().value("draftId").toString();
    QVariantMap updated = service.draft().value("mission").toMap();
    updated.insert("mission_speed_m_s", 3.0);
    QVERIFY(!service.replaceDraft("wrong-id", 1, updated).value("ok").toBool());
    QVERIFY(service.replaceDraft(id, 1, updated).value("ok").toBool());
    QCOMPARE(service.draft().value("draftId").toString(), id);
    QCOMPARE(service.draft().value("revision").toInt(), 2);
    const QVariantMap latest = service.draft();
    QVERIFY(!service.replaceDraft(id, 1, request()).value("ok").toBool());
    QCOMPARE(service.draft(), latest);
    QVERIFY(!service.cancelDraft(id, 1).value("ok").toBool());
    QVERIFY(service.replaceDraft(id, 2, updated).value("ok").toBool());
    QCOMPARE(service.draft(), latest);
    QVERIFY(service.cancelDraft(id, 2).value("ok").toBool());
    QVERIFY(!service.hasDraft());
    QVERIFY(!service.cancelDraft(id, 2).value("ok").toBool());
}

void MissionPlanningServiceTest::pendingReturnHeightAndLanding()
{
    MissionPlanningService service;
    QVariantMap input = request();
    input.insert("requested_return_altitude_m", 50.0);
    QVERIFY(service.createDraft(input).value("ok").toBool());
    QVERIFY(service.draft().value("hasUnappliedRequirements").toBool());
    const QVariantList pending = service.draft().value("pendingRequirements").toList();
    QCOMPARE(pending.size(), 1);
    QCOMPARE(pending.first().toMap().value("status").toString(), QStringLiteral("not_verified"));
    input.insert("end_action", "land");
    QVERIFY(!service.createDraft(input).value("ok").toBool());
    input.remove("requested_return_altitude_m");
    QVERIFY(!service.createDraft(input).value("ok").toBool());
    input.insert("landing_altitude_m", -10.0);
    QVERIFY(service.createDraft(input).value("ok").toBool());
    QVERIFY(!service.draft().value("hasUnappliedRequirements").toBool());
}

void MissionPlanningServiceTest::waypointIdentityAndBounds()
{
    MissionPlanningService service;
    QVariantMap input = request();
    QVariantList points = input.value("waypoints").toList();
    points.append(points.first());
    input.insert("waypoints", points);
    QVERIFY(!service.createDraft(input).value("ok").toBool());
    points.clear();
    constexpr int MAX_WAYPOINTS = 50;
    for (int i = 0; i < MAX_WAYPOINTS; ++i)
    {
        points.append(QVariantMap{{"latitude", 47.0 + i * 0.0001}, {"longitude", 8.0}});
    }
    input.insert("waypoints", points);
    QVERIFY(service.createDraft(input).value("ok").toBool());
    points.append(QVariantMap{{"latitude", 47.0}, {"longitude", 8.0}});
    input.insert("waypoints", points);
    QVERIFY(!service.createDraft(input).value("ok").toBool());
}

void MissionPlanningServiceTest::nativeMissionItems()
{
    MissionPlanningService service;
    QVariantMap input = request();
    QVariantList points = input.value("waypoints").toList();
    QVERIFY(points.size() > 1);
    QVariantMap middle = points.at(1).toMap();
    middle.insert("altitude_m", 40.0);
    points[1] = middle;
    input.insert("waypoints", points);
    QVERIFY(service.createDraft(input).value("ok").toBool());
    QVERIFY(service.previewController());
    QCOMPARE(service.previewController()->readyForSaveState(), int(VisualMissionItem::ReadyForSave));
    const QJsonObject document = service.missionDocument();
    QCOMPARE(document.value("firmwareType").toInt(), int(MAV_AUTOPILOT_PX4));
    QCOMPARE(document.value("vehicleType").toInt(), int(MAV_TYPE_QUADROTOR));
    QCOMPARE(document.value("plannedHomePosition").toArray(), QJsonArray({47.397742, 8.545594, 488.0}));
    const QJsonArray items = document.value("items").toArray();
    QCOMPARE(items.size(), 6);
    const QJsonObject speed = items.at(0).toObject();
    QCOMPARE(speed.value("command").toInt(), int(MAV_CMD_DO_CHANGE_SPEED));
    QCOMPARE(speed.value("frame").toInt(), int(MAV_FRAME_MISSION));
    QCOMPARE(speed.value("params").toArray(), QJsonArray({1, 5, -1, 0, 0, 0, 0}));
    const QJsonObject takeoff = items.at(1).toObject();
    QCOMPARE(takeoff.value("command").toInt(), int(MAV_CMD_NAV_TAKEOFF));
    const QJsonArray takeoff_params = takeoff.value("params").toArray();
    QCOMPARE(takeoff_params.size(), 7);
    QCOMPARE(takeoff_params.at(4).toDouble(), 47.397742);
    QCOMPARE(takeoff_params.at(5).toDouble(), 8.545594);
    QCOMPARE(takeoff_params.at(6).toDouble(), 30.0);
    for (qsizetype i = 0; i < points.size(); ++i)
    {
        QVERIFY(i + 2 < items.size());
        const QJsonObject item = items.at(i + 2).toObject();
        QCOMPARE(item.value("command").toInt(), int(MAV_CMD_NAV_WAYPOINT));
        QCOMPARE(item.value("frame").toInt(), int(MAV_FRAME_GLOBAL_RELATIVE_ALT));
        const QJsonArray params = item.value("params").toArray();
        QCOMPARE(params.size(), 7);
        const QVariantMap expected = points.at(i).toMap();
        QCOMPARE(params.at(4).toDouble(), expected.value("latitude").toDouble());
        QCOMPARE(params.at(5).toDouble(), expected.value("longitude").toDouble());
        QCOMPARE(params.at(6).toDouble(), i == 1 ? 40.0 : 30.0);
    }
    QCOMPARE(items.last().toObject().value("command").toInt(), int(MAV_CMD_NAV_RETURN_TO_LAUNCH));
    QVERIFY(service.draft().value("summaryText").toString().contains(QStringLiteral("40")));
}

void MissionPlanningServiceTest::nativeLanding()
{
    MissionPlanningService service;
    QVariantMap input = request();
    input.insert("end_action", "land");
    input.insert("landing_altitude_m", -10.0);
    QVERIFY(service.createDraft(input).value("ok").toBool());
    const QJsonArray items = service.missionDocument().value("items").toArray();
    QVERIFY(!items.isEmpty());
    const QJsonObject landing = items.last().toObject();
    QCOMPARE(landing.value("command").toInt(), int(MAV_CMD_NAV_LAND));
    QCOMPARE(landing.value("frame").toInt(), int(MAV_FRAME_GLOBAL_RELATIVE_ALT));
    const QJsonArray params = landing.value("params").toArray();
    QCOMPARE(params.size(), 7);
    QCOMPARE(params.at(4).toDouble(), 47.3976);
    QCOMPARE(params.at(5).toDouble(), 8.5468);
    QCOMPARE(params.at(6).toDouble(), -10.0);
}

void MissionPlanningServiceTest::planFileRoundTrip()
{
    AppSettings *settings = SettingsManager::instance()->appSettings();
    const QVariant firmware = settings->offlineEditingFirmwareClass()->rawValue();
    const QVariant vehicle_class = settings->offlineEditingVehicleClass()->rawValue();
    const QVariant hover_speed = settings->offlineEditingHoverSpeed()->rawValue();
    const QVariant cruise_speed = settings->offlineEditingCruiseSpeed()->rawValue();
    const auto restore_settings = qScopeGuard(
        [&]()
        {
            settings->offlineEditingFirmwareClass()->setRawValue(firmware);
            settings->offlineEditingVehicleClass()->setRawValue(vehicle_class);
            settings->offlineEditingHoverSpeed()->setRawValue(hover_speed);
            settings->offlineEditingCruiseSpeed()->setRawValue(cruise_speed);
        });
    MissionPlanningService service;
    QVERIFY(service.createDraft(request()).value("ok").toBool());
    PlanMasterController source;
    source.setFlyView(false);
    source.start();
    QString error;
    QVERIFY2(source.missionController()->load(service.missionDocument(), error), qPrintable(error));
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("draft.plan"));
    source.saveToFile(path);
    QFile saved(path);
    QVERIFY(saved.open(QIODevice::ReadOnly));
    const QJsonObject file_mission = QJsonDocument::fromJson(saved.readAll()).object().value("mission").toObject();
    QCOMPARE(executionItems(file_mission), executionItems(service.missionDocument()));
    QCOMPARE(file_mission.value("plannedHomePosition"), service.missionDocument().value("plannedHomePosition"));
    PlanMasterController reloaded;
    reloaded.setFlyView(false);
    reloaded.start();
    reloaded.loadFromFile(path);
    const QJsonObject restored = reloaded.saveToJson().object().value("mission").toObject();
    QCOMPARE(executionItems(restored), executionItems(file_mission));
    QCOMPARE(restored.value("plannedHomePosition"), file_mission.value("plannedHomePosition"));
    auto *items = reloaded.missionController()->visualItems();
    QVERIFY(items && items->count() > 1);
    auto *settings_item = qobject_cast<MissionSettingsItem *>(items->get(0));
    QVERIFY(settings_item && settings_item->speedSection()->specifyFlightSpeed());
    QCOMPARE(settings_item->speedSection()->flightSpeed()->rawValue().toDouble(), 5.0);
}

void MissionPlanningServiceTest::nativeDraftIsolation()
{
    AppSettings *settings = SettingsManager::instance()->appSettings();
    const QVariant firmware = settings->offlineEditingFirmwareClass()->rawValue();
    const QVariant vehicle_class = settings->offlineEditingVehicleClass()->rawValue();
    const QVariant default_altitude = settings->defaultMissionItemAltitude()->rawValue();
    PlanMasterController editor;
    editor.setFlyView(false);
    editor.start();
    editor.missionController()->insertSimpleMissionItem(QGeoCoordinate(31.2, 121.5), -1);
    const QJsonDocument before = editor.saveToJson();
    const bool is_dirty = editor.dirty();
    MissionPlanningService service;
    QVERIFY(service.createDraft(request()).value("ok").toBool());
    MissionController *preview = service.previewController();
    const QJsonObject generated = service.missionDocument();
    QVariantMap invalid = request();
    invalid.insert("mission_speed_m_s", -1);
    QVERIFY(!service.createDraft(invalid).value("ok").toBool());
    QCOMPARE(service.previewController(), preview);
    QCOMPARE(service.missionDocument(), generated);
    QCOMPARE(editor.saveToJson(), before);
    QCOMPARE(editor.dirty(), is_dirty);
    const QVariantMap draft = service.draft();
    QVERIFY(
        service.cancelDraft(draft.value("draftId").toString(), draft.value("revision").toInt()).value("ok").toBool());
    QVERIFY(!service.previewController());
    QVERIFY(service.missionDocument().isEmpty());
    QCOMPARE(editor.saveToJson(), before);
    QCOMPARE(editor.dirty(), is_dirty);
    QCOMPARE(settings->offlineEditingFirmwareClass()->rawValue(), firmware);
    QCOMPARE(settings->offlineEditingVehicleClass()->rawValue(), vehicle_class);
    QCOMPARE(settings->defaultMissionItemAltitude()->rawValue(), default_altitude);
}

void MissionPlanningServiceTest::applicationPreservesOtherPlanData()
{
    PlanMasterController editor;
    editor.setFlyView(false);
    editor.start();
    editor.missionController()->insertSimpleMissionItem(QGeoCoordinate(31.2, 121.5), -1);
    editor.geoFenceController()->addInclusionCircle(QGeoCoordinate(31.21, 121.49), QGeoCoordinate(31.19, 121.51));
    editor.rallyPointController()->addPoint(QGeoCoordinate(31.2, 121.5, 10));
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString original_path = directory.filePath(QStringLiteral("original.plan"));
    editor.saveToFile(original_path);
    QFile original_file(original_path);
    QVERIFY(original_file.open(QIODevice::ReadOnly));
    const QByteArray original_bytes = original_file.readAll();
    original_file.close();
    editor.missionController()->insertSimpleMissionItem(QGeoCoordinate(31.21, 121.51), -1);
    QVERIFY(editor.dirty());
    const QJsonObject original = editor.saveToJson().object();
    MissionPlanningService service;
    QVERIFY(service.createDraft(request()).value("ok").toBool());
    const QVariantMap draft = service.draft();
    const QJsonObject expected = service.missionDocument();
    const QVariantMap proposal =
        service.prepareApplication(&editor, draft.value("draftId").toString(), draft.value("revision").toInt());
    QVERIFY(proposal.value("ok").toBool());
    QVERIFY(proposal.value("replacesMission").toBool());
    QVERIFY(proposal.value("hasUnsavedChanges").toBool());
    QCOMPARE(editor.saveToJson().object(), original);
    const QString token = proposal.value("applicationId").toString();
    QVERIFY(!service.applyToPlan("unrelated-token").value("ok").toBool());
    const QVariantMap result = service.applyToPlan(token);
    QVERIFY(result.value("ok").toBool());
    QVERIFY(result.value("draftCleared").toBool());
    QCOMPARE(result.value("draftId"), draft.value("draftId"));
    const QJsonObject applied = editor.saveToJson().object();
    QCOMPARE(executionItems(applied.value("mission").toObject()), executionItems(expected));
    QCOMPARE(applied.value("geoFence"), original.value("geoFence"));
    QCOMPARE(applied.value("rallyPoints"), original.value("rallyPoints"));
    QVERIFY(editor.currentPlanFile().isEmpty());
    QVERIFY(editor.dirty());
    QVERIFY(!service.hasDraft());
    QVERIFY(original_file.open(QIODevice::ReadOnly));
    QCOMPARE(original_file.readAll(), original_bytes);
    QVERIFY(!service.applyToPlan(token).value("ok").toBool());
    QmlObjectListModel *items = editor.missionController()->visualItems();
    QVERIFY(items && items->count() > 2);
    auto *waypoint = qobject_cast<SimpleMissionItem *>(items->get(2));
    QVERIFY(waypoint);
    waypoint->setCoordinate(QGeoCoordinate(47.3979, 8.5462));
    const QJsonArray changed = editor.saveToJson().object().value("mission").toObject().value("items").toArray();
    QVERIFY(changed.size() > 2);
    const QJsonArray parameters = changed.at(2).toObject().value("params").toArray();
    QCOMPARE(parameters.size(), 7);
    QCOMPARE(parameters.at(4).toDouble(), 47.3979);
    QCOMPARE(parameters.at(5).toDouble(), 8.5462);
}

void MissionPlanningServiceTest::applicationConflictsAndDismissal()
{
    MissionPlanningService service;
    QVERIFY(service.createDraft(request()).value("ok").toBool());
    PlanMasterController editor;
    editor.setFlyView(false);
    editor.start();
    auto prepare = [&]()
    {
        const QVariantMap draft = service.draft();
        return service.prepareApplication(&editor, draft.value("draftId").toString(), draft.value("revision").toInt());
    };
    const QVariantMap proposal = prepare();
    QVERIFY(proposal.value("ok").toBool());
    editor.missionController()->insertSimpleMissionItem(QGeoCoordinate(31.2, 121.5), -1);
    const QJsonDocument changed_plan = editor.saveToJson();
    QVERIFY(!service.applyToPlan(proposal.value("applicationId").toString()).value("ok").toBool());
    QCOMPARE(editor.saveToJson(), changed_plan);
    const QVariantMap second = prepare();
    QVERIFY(second.value("ok").toBool());
    service.dismissApplication(second.value("applicationId").toString());
    QVERIFY(!service.applyToPlan(second.value("applicationId").toString()).value("ok").toBool());
    QCOMPARE(editor.saveToJson(), changed_plan);
    QVERIFY(service.hasDraft());
    const QVariantMap third = prepare();
    QVariantMap updated = request();
    updated.insert("mission_speed_m_s", 3.0);
    const QVariantMap draft = service.draft();
    QVERIFY(service.replaceDraft(draft.value("draftId").toString(), draft.value("revision").toInt(), updated)
                .value("ok")
                .toBool());
    QVERIFY(!service.applyToPlan(third.value("applicationId").toString()).value("ok").toBool());
    QCOMPARE(editor.saveToJson(), changed_plan);
    QString destroyed_token;
    {
        PlanMasterController temporary;
        temporary.setFlyView(false);
        temporary.start();
        const QVariantMap latest = service.draft();
        const QVariantMap last_proposal = service.prepareApplication(&temporary, latest.value("draftId").toString(),
                                                                     latest.value("revision").toInt());
        QVERIFY(last_proposal.value("ok").toBool());
        destroyed_token = last_proposal.value("applicationId").toString();
    }
    QVERIFY(!service.applyToPlan(destroyed_token).value("ok").toBool());
}

void MissionPlanningServiceTest::applicationScopeAndPendingRequirements()
{
    MissionPlanningService service;
    QVERIFY(service.createDraft(request()).value("ok").toBool());
    const QVariantMap draft = service.draft();
    const QString id = draft.value("draftId").toString();
    const int revision = draft.value("revision").toInt();
    QVERIFY(!service.prepareApplication(nullptr, id, revision).value("ok").toBool());
    PlanMasterController uninitialized;
    uninitialized.setFlyView(false);
    QVERIFY(!service.prepareApplication(&uninitialized, id, revision).value("ok").toBool());
    PlanMasterController fly_view;
    fly_view.start();
    QVERIFY(!service.prepareApplication(&fly_view, id, revision).value("ok").toBool());
    PlanMasterController editor;
    editor.setFlyView(false);
    editor.start();
    const QJsonDocument original = editor.saveToJson();
    QVERIFY(!service.prepareApplication(&editor, id, revision + 1).value("ok").toBool());
    QVariantMap input = request();
    input.insert("requested_return_altitude_m", 50.0);
    QVERIFY(service.replaceDraft(id, revision, input).value("ok").toBool());
    QVERIFY(!service.prepareApplication(&editor, id, revision + 1).value("ok").toBool());
    QCOMPARE(editor.saveToJson(), original);
    QVERIFY(service.hasDraft());
}

void MissionPlanningServiceTest::localApplicationDoesNotCommandAircraft()
{
    _connectMockLink(MAV_AUTOPILOT_PX4);
    QVERIFY(_vehicle && _mockLink);
    // MockLink intentionally delays Home beyond initial connection completion.
    QTRY_VERIFY_WITH_TIMEOUT(_vehicle->homePosition().isValid(), 15000);
    _mockLink->clearReceivedMavCommandCounts();
    MissionManager *manager = _vehicle->missionManager();
    QVERIFY(manager);
    QSignalSpy sent(manager, &MissionManager::sendComplete);
    const qsizetype aircraft_items = manager->missionItems().size();
    PlanMasterController editor;
    editor.setFlyView(false);
    editor.start();
    MissionPlanningService service;
    QVariantMap input = request();
    input.insert("origin", "vehicle_home");
    input.remove("origin_coordinate");
    const QVariantMap created = service.createDraft(input);
    QVERIFY2(created.value("ok").toBool(), qPrintable(QJsonDocument::fromVariant(created).toJson()));
    const QVariantMap draft = service.draft();
    const QVariantMap proposal =
        service.prepareApplication(&editor, draft.value("draftId").toString(), draft.value("revision").toInt());
    QVERIFY(proposal.value("ok").toBool());
    QVERIFY(service.applyToPlan(proposal.value("applicationId").toString()).value("ok").toBool());
    QTest::qWait(100);
    QCOMPARE(sent.count(), 0);
    QCOMPARE(manager->missionItems().size(), aircraft_items);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_DO_SET_MODE), 0);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_NAV_TAKEOFF), 0);
    QVERIFY(!_vehicle->armed());
}
