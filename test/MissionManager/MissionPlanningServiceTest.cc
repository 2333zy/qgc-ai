/**
 * @file MissionPlanningServiceTest.cc
 * @brief Verify invalid or stale draft requests cannot replace valid local state.
 * @author Codex
 * @date 2026-11-12
 * @ingroup MissionManagerTest
 */
#include "MissionPlanningServiceTest.h"

#include <QtTest/QSignalSpy>
#include <QtTest/QTest>
#include <limits>

#include "MissionPlanningService.h"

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
    QCOMPARE(pending.first().toMap().value("status").toString(), QStringLiteral("not_applied"));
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
