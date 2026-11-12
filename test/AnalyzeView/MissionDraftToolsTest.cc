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
    QCOMPARE(pending.first().toMap().value("status").toString(), QStringLiteral("not_applied"));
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
