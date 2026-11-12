/**
 * @file MissionDraftToolsTest.cc
 * @brief Verify the same structured draft contracts that the model receives.
 * @author Codex
 * @date 2026-11-12
 * @ingroup AnalyzeViewTest
 */
#include "MissionDraftToolsTest.h"

#include <QtCore/QJsonDocument>
#include <QtTest/QSignalSpy>
#include <QtTest/QTest>
#include <limits>

#include "MissionDraftTools.h"
#include "MissionPlanningService.h"
#include "PlanMasterController.h"

namespace
{
QJsonObject request()
{
    return {{"coordinate_frame", "WGS84"},
            {"altitude_reference", "relative_home"},
            {"origin", "explicit"},
            {"origin_coordinate",
             QJsonObject{{"latitude", 47.397742}, {"longitude", 8.545594}, {"altitude_amsl_m", 488.0}}},
            {"takeoff_altitude_m", 30.0},
            {"default_altitude_m", 30.0},
            {"mission_speed_m_s", 5.0},
            {"waypoints", QJsonArray{QJsonObject{{"name", "A"}, {"latitude", 47.3978}, {"longitude", 8.5461}},
                                     QJsonObject{{"name", "B"}, {"latitude", 47.3980}, {"longitude", 8.5465}},
                                     QJsonObject{{"name", "C"}, {"latitude", 47.3976}, {"longitude", 8.5468}}}},
            {"end_action", "return_to_launch"}};
}

QJsonObject updateRequest(const MissionPlanningService &service, const QJsonObject &changes)
{
    const QVariantMap draft = service.draft();
    return {{"draft_id", draft.value("draftId").toString()},
            {"expected_revision", draft.value("revision").toInt()},
            {"changes", changes}};
}

QJsonObject mission(const MissionPlanningService &service)
{
    return QJsonObject::fromVariantMap(service.draft().value("mission").toMap());
}
}  // namespace

void MissionDraftToolsTest::createReadAndRetry()
{
    MissionPlanningService service;
    PlanMasterController editor;
    editor.setFlyView(false);
    editor.start();
    const QJsonDocument original = editor.saveToJson();
    QSignalSpy changes(&service, &MissionPlanningService::draftChanged);
    const QJsonObject result = MissionDraftTools::execute("create_mission_draft", request(), &service);
    QCOMPARE(result.value("status").toString(), QStringLiteral("ok"));
    QVERIFY(result.value("data").toObject().value("changed").toBool());
    QCOMPARE(service.draft().value("source").toString(), QStringLiteral("local_draft"));
    QCOMPARE(service.draft().value("revision").toInt(), 1);
    QCOMPARE(changes.count(), 1);
    const QVariantMap first = service.draft();
    const QJsonObject retry = MissionDraftTools::execute("create_mission_draft", request(), &service);
    QCOMPARE(retry.value("status").toString(), QStringLiteral("ok"));
    QVERIFY(!retry.value("data").toObject().value("changed").toBool());
    QCOMPARE(service.draft(), first);
    QCOMPARE(changes.count(), 1);
    const QJsonObject read = MissionDraftTools::execute("get_mission_draft", {}, &service).value("data").toObject();
    QCOMPARE(read.value("draft").toObject(), QJsonObject::fromVariantMap(first));
    QVERIFY(read.value("applicationRequiresHuman").toBool());
    QVERIFY(!read.value("aircraftActionsPerformed").toBool());
    QCOMPARE(editor.saveToJson(), original);
}

void MissionDraftToolsTest::invalidCreation_data()
{
    QTest::addColumn<QJsonObject>("input");
    QTest::addColumn<QString>("field");
    QJsonObject input = request();
    input.remove("mission_speed_m_s");
    QTest::newRow("missing-speed") << input << QStringLiteral("mission_speed_m_s");
    input = request();
    input.insert("mission_speed_m_s", true);
    QTest::newRow("boolean-speed") << input << QStringLiteral("mission_speed_m_s");
    input = request();
    input.insert("mission_speed_m_s", "5 m/s");
    QTest::newRow("text-unit") << input << QStringLiteral("mission_speed_m_s");
    input = request();
    input.insert("takeoff_altitude_m", std::numeric_limits<double>::infinity());
    QTest::newRow("infinite-altitude") << input << QStringLiteral("takeoff_altitude_m");
    input = request();
    input.insert("coordinate_frame", "GCJ02");
    QTest::newRow("unsupported-frame") << input << QStringLiteral("coordinate_frame");
    input = request();
    input.insert("end_action", "wait_and_return");
    QTest::newRow("unsupported-action") << input << QStringLiteral("end_action");
    input = request();
    input.insert("auto_upload", true);
    QTest::newRow("unknown-control-field") << input << QStringLiteral("auto_upload");
    input = request();
    QJsonArray points = input.value("waypoints").toArray();
    QJsonObject point = points.first().toObject();
    point.remove("longitude");
    points[0] = point;
    input.insert("waypoints", points);
    QTest::newRow("missing-longitude") << input << QStringLiteral("waypoints[0].longitude");
    point.insert("longitude", 47.3978);
    point.insert("latitude", 121.5);
    points[0] = point;
    input.insert("waypoints", points);
    QTest::newRow("swapped-out-of-range") << input << QStringLiteral("waypoints[0].latitude");
    point.insert("latitude", 47.3978);
    point.insert("hold_seconds", 30);
    points[0] = point;
    input.insert("waypoints", points);
    QTest::newRow("nested-unsupported-action") << input << QStringLiteral("waypoints[0].hold_seconds");
    input = request();
    input.insert("waypoints", QJsonArray{});
    QTest::newRow("empty-waypoints") << input << QStringLiteral("waypoints");
    input = request();
    input.insert("origin_coordinate", "company entrance");
    QTest::newRow("invented-origin") << input << QStringLiteral("origin_coordinate");
}

void MissionDraftToolsTest::invalidCreation()
{
    QFETCH(QJsonObject, input);
    QFETCH(QString, field);
    MissionPlanningService service;
    QVERIFY(service.createDraft(request().toVariantMap()).value("ok").toBool());
    const QVariantMap original = service.draft();
    const QJsonObject result = MissionDraftTools::execute("create_mission_draft", input, &service);
    QCOMPARE(result.value("status").toString(), QStringLiteral("invalid_arguments"));
    QVERIFY2(result.value("message").toString().contains(field), qPrintable(result.value("message").toString()));
    QCOMPARE(service.draft(), original);
}

void MissionDraftToolsTest::pendingReturnHeight()
{
    MissionPlanningService service;
    QJsonObject input = request();
    input.insert("requested_return_altitude_m", 50.0);
    const QJsonObject result = MissionDraftTools::execute("create_mission_draft", input, &service);
    QCOMPARE(result.value("status").toString(), QStringLiteral("ok"));
    QVERIFY(service.draft().value("hasUnappliedRequirements").toBool());
    const QVariantList pending = service.draft().value("pendingRequirements").toList();
    QCOMPARE(pending.size(), 1);
    QCOMPARE(pending.first().toMap().value("status").toString(), QStringLiteral("not_verified"));
}

void MissionDraftToolsTest::offlineAndScope()
{
    QCOMPARE(MissionDraftTools::execute("create_mission_draft", request(), nullptr).value("status").toString(),
             QStringLiteral("unavailable"));
    MissionPlanningService service;
    QCOMPARE(MissionDraftTools::execute("get_mission_draft", {}, &service).value("status").toString(),
             QStringLiteral("unavailable"));
    QVERIFY(!MissionDraftTools::snapshot(nullptr).value("available").toBool());
    QVERIFY(!MissionDraftTools::handles("apply_to_plan"));
    QVERIFY(!MissionDraftTools::handles("upload_mission"));
    QVERIFY(!MissionDraftTools::handles("start_mission"));
    QCOMPARE(MissionDraftTools::execute("upload_mission", {}, &service).value("status").toString(),
             QStringLiteral("rejected"));
    QJsonObject input = request();
    input.insert("origin", "vehicle_home");
    input.remove("origin_coordinate");
    QCOMPARE(MissionDraftTools::execute("create_mission_draft", input, &service).value("status").toString(),
             QStringLiteral("invalid_arguments"));
    QVERIFY(!service.hasDraft());
}

void MissionDraftToolsTest::multiTurnEdits()
{
    MissionPlanningService service;
    QVERIFY(service.createDraft(request().toVariantMap()).value("ok").toBool());
    const QString id = service.draft().value("draftId").toString();
    const QJsonArray original = mission(service).value("waypoints").toArray();
    const QJsonObject higher{{"waypoint_updates", QJsonArray{QJsonObject{{"id", "wp-2"}, {"altitude_m", 40.0}}}}};
    QCOMPARE(MissionDraftTools::execute("update_mission_draft", updateRequest(service, higher), &service)
                 .value("status")
                 .toString(),
             QStringLiteral("ok"));
    QCOMPARE(service.draft().value("draftId").toString(), id);
    QCOMPARE(service.draft().value("revision").toInt(), 2);
    QJsonArray points = mission(service).value("waypoints").toArray();
    QCOMPARE(points.size(), 3);
    QCOMPARE(points.at(1).toObject().value("altitude_m").toDouble(), 40.0);
    QCOMPARE(points.first(), original.first());
    const QJsonObject second{{"remove_waypoint_ids", QJsonArray{"wp-3"}},
                             {"settings", QJsonObject{{"mission_speed_m_s", 3.0}}}};
    const QJsonObject second_request = updateRequest(service, second);
    QCOMPARE(MissionDraftTools::execute("update_mission_draft", second_request, &service).value("status").toString(),
             QStringLiteral("ok"));
    points = mission(service).value("waypoints").toArray();
    QCOMPARE(points.size(), 2);
    QCOMPARE(points.at(1).toObject().value("id").toString(), QStringLiteral("wp-2"));
    QCOMPARE(points.at(1).toObject().value("altitude_m").toDouble(), 40.0);
    QCOMPARE(mission(service).value("mission_speed_m_s").toDouble(), 3.0);
    QCOMPARE(service.draft().value("revision").toInt(), 3);
    const QVariantMap latest = service.draft();
    QCOMPARE(MissionDraftTools::execute("update_mission_draft", second_request, &service).value("status").toString(),
             QStringLiteral("version_conflict"));
    QCOMPARE(service.draft(), latest);
    // An already satisfied patch with the current version is a no-op and does not age the draft.
    const QJsonObject no_op =
        MissionDraftTools::execute("update_mission_draft", updateRequest(service, higher), &service);
    QCOMPARE(no_op.value("status").toString(), QStringLiteral("ok"));
    QVERIFY(!no_op.value("data").toObject().value("changed").toBool());
    QCOMPARE(service.draft(), latest);
}

void MissionDraftToolsTest::invalidEdits_data()
{
    QTest::addColumn<QJsonObject>("changes");
    QTest::newRow("empty") << QJsonObject{};
    QTest::newRow("unknown-field") << QJsonObject{{"upload", true}};
    QTest::newRow("unknown-setting") << QJsonObject{{"settings", QJsonObject{{"RTL_RETURN_ALT", 80.0}}}};
    QTest::newRow("missing-point-id") << QJsonObject{
        {"waypoint_updates", QJsonArray{QJsonObject{{"altitude_m", 40.0}}}}};
    QTest::newRow("id-without-edit") << QJsonObject{{"waypoint_updates", QJsonArray{QJsonObject{{"id", "wp-1"}}}}};
    QTest::newRow("unknown-point") << QJsonObject{
        {"waypoint_updates", QJsonArray{QJsonObject{{"id", "wp-99"}, {"altitude_m", 40.0}}}}};
    QTest::newRow("bad-coordinate-and-speed")
        << QJsonObject{{"settings", QJsonObject{{"mission_speed_m_s", 3.0}}},
                       {"waypoint_updates", QJsonArray{QJsonObject{{"id", "wp-1"}, {"latitude", 121.5}}}}};
    QTest::newRow("good-point-and-unknown-point")
        << QJsonObject{{"waypoint_updates", QJsonArray{QJsonObject{{"id", "wp-1"}, {"altitude_m", 40.0}},
                                                       QJsonObject{{"id", "unknown"}, {"altitude_m", 50.0}}}}};
    QTest::newRow("duplicate-point-patches")
        << QJsonObject{{"waypoint_updates", QJsonArray{QJsonObject{{"id", "wp-1"}, {"altitude_m", 40.0}},
                                                       QJsonObject{{"id", "wp-1"}, {"altitude_m", 50.0}}}}};
    QTest::newRow("edit-and-delete") << QJsonObject{
        {"waypoint_updates", QJsonArray{QJsonObject{{"id", "wp-1"}, {"altitude_m", 40.0}}}},
        {"remove_waypoint_ids", QJsonArray{"wp-1"}}};
    QTest::newRow("unknown-delete") << QJsonObject{{"remove_waypoint_ids", QJsonArray{"unknown"}}};
    QTest::newRow("duplicate-delete") << QJsonObject{{"remove_waypoint_ids", QJsonArray{"wp-3", "wp-3"}}};
    QTest::newRow("delete-all") << QJsonObject{{"remove_waypoint_ids", QJsonArray{"wp-1", "wp-2", "wp-3"}}};
    QTest::newRow("incomplete-order") << QJsonObject{{"waypoint_order", QJsonArray{"wp-2", "wp-1"}}};
    QTest::newRow("duplicate-order") << QJsonObject{{"waypoint_order", QJsonArray{"wp-2", "wp-1", "wp-1"}}};
    QTest::newRow("unknown-order") << QJsonObject{{"waypoint_order", QJsonArray{"wp-2", "wp-1", "unknown"}}};
    QTest::newRow("unsupported-end") << QJsonObject{{"settings", QJsonObject{{"end_action", "loiter"}}}};
    QTest::newRow("land-missing-height") << QJsonObject{{"settings", QJsonObject{{"end_action", "land"}}}};
    QTest::newRow("rtl-with-landing-height")
        << QJsonObject{{"settings", QJsonObject{{"end_action", "return_to_launch"}, {"landing_altitude_m", 10.0}}}};
    QTest::newRow("set-and-clear-requirement") << QJsonObject{
        {"settings", QJsonObject{{"requested_return_altitude_m", 50.0}}}, {"clear_return_altitude_requirement", true}};
}

void MissionDraftToolsTest::invalidEdits()
{
    QFETCH(QJsonObject, changes);
    MissionPlanningService service;
    QVERIFY(service.createDraft(request().toVariantMap()).value("ok").toBool());
    const QVariantMap original = service.draft();
    const QJsonObject document = service.missionDocument();
    QSignalSpy notifications(&service, &MissionPlanningService::draftChanged);
    const QJsonObject result =
        MissionDraftTools::execute("update_mission_draft", updateRequest(service, changes), &service);
    QCOMPARE(result.value("status").toString(), QStringLiteral("invalid_arguments"));
    QCOMPARE(service.draft(), original);
    QCOMPARE(service.missionDocument(), document);
    QVERIFY(notifications.isEmpty());
}

void MissionDraftToolsTest::appendOrderAndRetry()
{
    MissionPlanningService service;
    QVERIFY(service.createDraft(request().toVariantMap()).value("ok").toBool());
    const QJsonObject addition{{"id", "wp-4"}, {"name", "D"}, {"latitude", 47.3982}, {"longitude", 8.5467}};
    const QJsonObject changes{{"append_waypoints", QJsonArray{addition}},
                              {"waypoint_order", QJsonArray{"wp-1", "wp-4", "wp-2", "wp-3"}}};
    const QJsonObject input = updateRequest(service, changes);
    QCOMPARE(MissionDraftTools::execute("update_mission_draft", input, &service).value("status").toString(),
             QStringLiteral("ok"));
    QJsonArray points = mission(service).value("waypoints").toArray();
    QCOMPARE(points.size(), 4);
    QCOMPARE(points.at(1).toObject().value("name").toString(), QStringLiteral("D"));
    const QVariantMap latest = service.draft();
    QCOMPARE(MissionDraftTools::execute("update_mission_draft", input, &service).value("status").toString(),
             QStringLiteral("version_conflict"));
    const QJsonObject duplicate = updateRequest(service, {{"append_waypoints", QJsonArray{addition}}});
    QCOMPARE(MissionDraftTools::execute("update_mission_draft", duplicate, &service).value("status").toString(),
             QStringLiteral("invalid_arguments"));
    QCOMPARE(service.draft(), latest);
    QJsonObject wrong_id = updateRequest(service, {{"settings", QJsonObject{{"mission_speed_m_s", 4.0}}}});
    wrong_id.insert("draft_id", "another-draft");
    QCOMPARE(MissionDraftTools::execute("update_mission_draft", wrong_id, &service).value("status").toString(),
             QStringLiteral("version_conflict"));
    QCOMPARE(service.draft(), latest);
}

void MissionDraftToolsTest::globalAndIndividualHeights()
{
    MissionPlanningService service;
    QVERIFY(service.createDraft(request().toVariantMap()).value("ok").toBool());
    const QJsonObject changes{{"settings", QJsonObject{{"default_altitude_m", 60.0}}},
                              {"waypoint_updates", QJsonArray{QJsonObject{{"id", "wp-2"}, {"altitude_m", 40.0}}}}};
    QCOMPARE(MissionDraftTools::execute("update_mission_draft", updateRequest(service, changes), &service)
                 .value("status")
                 .toString(),
             QStringLiteral("ok"));
    const QJsonArray points = mission(service).value("waypoints").toArray();
    QCOMPARE(points.size(), 3);
    QCOMPARE(points.at(0).toObject().value("altitude_m").toDouble(), 60.0);
    QCOMPARE(points.at(1).toObject().value("altitude_m").toDouble(), 40.0);
    QCOMPARE(points.at(2).toObject().value("altitude_m").toDouble(), 60.0);
    QCOMPARE(mission(service).value("takeoff_altitude_m").toDouble(), 30.0);
}

void MissionDraftToolsTest::returnRequirementAndEndAction()
{
    MissionPlanningService service;
    QJsonObject initial = request();
    initial.insert("requested_return_altitude_m", 50.0);
    QVERIFY(service.createDraft(initial.toVariantMap()).value("ok").toBool());
    const QJsonObject speed{{"settings", QJsonObject{{"mission_speed_m_s", 3.0}}}};
    QCOMPARE(MissionDraftTools::execute("update_mission_draft", updateRequest(service, speed), &service)
                 .value("status")
                 .toString(),
             QStringLiteral("ok"));
    QVERIFY(service.draft().value("hasUnappliedRequirements").toBool());
    const QJsonObject landing{{"settings", QJsonObject{{"end_action", "land"}, {"landing_altitude_m", 0.0}}}};
    const QVariantMap before = service.draft();
    QCOMPARE(MissionDraftTools::execute("update_mission_draft", updateRequest(service, landing), &service)
                 .value("status")
                 .toString(),
             QStringLiteral("invalid_arguments"));
    QCOMPARE(service.draft(), before);
    QJsonObject resolved = landing;
    resolved.insert("clear_return_altitude_requirement", true);
    QCOMPARE(MissionDraftTools::execute("update_mission_draft", updateRequest(service, resolved), &service)
                 .value("status")
                 .toString(),
             QStringLiteral("ok"));
    QVERIFY(!service.draft().value("hasUnappliedRequirements").toBool());
    QCOMPARE(mission(service).value("end_action").toString(), QStringLiteral("land"));
    const QJsonObject rtl{{"settings", QJsonObject{{"end_action", "return_to_launch"}}}};
    QCOMPARE(MissionDraftTools::execute("update_mission_draft", updateRequest(service, rtl), &service)
                 .value("status")
                 .toString(),
             QStringLiteral("ok"));
    QVERIFY(!mission(service).contains("landing_altitude_m"));
}
