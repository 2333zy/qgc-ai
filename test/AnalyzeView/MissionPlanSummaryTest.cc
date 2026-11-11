/**
 * @file MissionPlanSummaryTest.cc
 * @brief Verify explanations do not invent speed, altitude, landing or ordering facts.
 * @author Codex
 * @date 2026-11-11
 * @ingroup AnalyzeViewTest
 */
#include "MissionPlanSummaryTest.h"

#include <QtCore/QJsonArray>
#include <QtTest/QTest>

#include "MissionPlanSummary.h"

namespace
{
QJsonObject missionItem(int sequence, int command, int frame = MAV_FRAME_GLOBAL_RELATIVE_ALT)
{
    return {{"sequenceNumber", sequence},
            {"command", command},
            {"frame", frame},
            {"autoContinue", true},
            {"parameters", QJsonArray{0, 0, 0, QJsonValue::Null, 47.3978, 8.5461, 30}}};
}

QJsonObject mission(const QJsonArray &items)
{
    return {{"available", true}, {"vehicleId", 42}, {"currentIndex", 0}, {"syncState", "complete"}, {"items", items}};
}
}  // namespace

void MissionPlanSummaryTest::uploadedFacts()
{
    QJsonObject speed = missionItem(0, MAV_CMD_DO_CHANGE_SPEED, MAV_FRAME_MISSION);
    speed.insert("parameters", QJsonArray{1, 5, -1, 0, 0, 0, 0});
    const QJsonObject result = MissionPlanSummary::build(
        mission({speed, missionItem(1, MAV_CMD_NAV_TAKEOFF), missionItem(2, MAV_CMD_NAV_WAYPOINT),
                 missionItem(3, MAV_CMD_NAV_RETURN_TO_LAUNCH)}));
    QCOMPARE(result.value("source").toString(), QStringLiteral("vehicle_uploaded"));
    QVERIFY(result.value("available").toBool());
    QCOMPARE(result.value("vehicleId").toInt(), 42);
    QCOMPARE(result.value("itemCount").toInt(), 4);
    QCOMPARE(result.value("steps").toArray().size(), 4);
    QCOMPARE(result.value("endAction").toString(), QStringLiteral("return_to_launch"));
    QVERIFY(result.value("hasExplicitSpeed").toBool());
    QVERIFY(result.value("estimatedDurationS").isNull());
    QVERIFY(!result.value("unknowns").toArray().isEmpty());
    const QString summary = result.value("summaryText").toString();
    QVERIFY(summary.contains(
        QCoreApplication::translate("MissionPlanSummary", "Set target ground speed to %1 m/s").arg(5)));
    QVERIFY(summary.contains(QCoreApplication::translate("MissionPlanSummary", "%1 m relative to Home").arg(30)));

    const QJsonObject landing =
        MissionPlanSummary::build(mission({missionItem(0, MAV_CMD_NAV_TAKEOFF), missionItem(1, MAV_CMD_NAV_LAND)}));
    QCOMPARE(landing.value("endAction").toString(), QStringLiteral("land"));
    QVERIFY(!landing.value("hasExplicitSpeed").toBool());
    const QJsonObject waypoint_end = MissionPlanSummary::build(mission({missionItem(0, MAV_CMD_NAV_WAYPOINT)}));
    QCOMPARE(waypoint_end.value("endAction").toString(), QStringLiteral("unknown"));
    QVERIFY(waypoint_end.value("unknowns").toArray().size() > landing.value("unknowns").toArray().size());
}

void MissionPlanSummaryTest::unavailableMission()
{
    QJsonObject uploading = mission({missionItem(0, MAV_CMD_NAV_TAKEOFF)});
    uploading.insert("available", false);
    uploading.insert("syncState", "in_progress");
    const QJsonObject result = MissionPlanSummary::build(uploading);
    QVERIFY(!result.value("available").toBool());
    QVERIFY(result.value("steps").toArray().isEmpty());
    QCOMPARE(result.value("syncState").toString(), QStringLiteral("in_progress"));
    QVERIFY(!MissionPlanSummary::build({}).value("available").toBool());
}

void MissionPlanSummaryTest::altitudeFrames_data()
{
    QTest::addColumn<int>("frame");
    QTest::addColumn<QString>("reference");
    QTest::newRow("relative") << int(MAV_FRAME_GLOBAL_RELATIVE_ALT) << QStringLiteral("%1 m relative to Home");
    QTest::newRow("relative-int") << int(MAV_FRAME_GLOBAL_RELATIVE_ALT_INT) << QStringLiteral("%1 m relative to Home");
    QTest::newRow("absolute") << int(MAV_FRAME_GLOBAL) << QStringLiteral("%1 m AMSL");
    QTest::newRow("terrain") << int(MAV_FRAME_GLOBAL_TERRAIN_ALT) << QStringLiteral("%1 m above terrain");
}

void MissionPlanSummaryTest::altitudeFrames()
{
    QFETCH(int, frame);
    QFETCH(QString, reference);
    const QJsonObject result = MissionPlanSummary::build(mission({missionItem(0, MAV_CMD_NAV_TAKEOFF, frame)}));
    const QByteArray source = reference.toUtf8();
    const QString expected = QCoreApplication::translate("MissionPlanSummary", source.constData()).arg(30);
    QVERIFY(result.value("summaryText").toString().contains(expected));
}

void MissionPlanSummaryTest::invalidAndUnknownActions()
{
    QJsonObject invalid = missionItem(0, MAV_CMD_NAV_WAYPOINT);
    invalid.insert("parameters", QJsonArray{0, 0, 0, 0, 150, 8, QJsonValue::Null});
    const QJsonObject result = MissionPlanSummary::build(mission({invalid, missionItem(1, MAV_CMD_DO_JUMP)}));
    QVERIFY(result.value("unknowns").toArray().size() >= 4);
    QCOMPARE(result.value("endAction").toString(), QStringLiteral("unknown"));
    QJsonObject speed = missionItem(0, MAV_CMD_DO_CHANGE_SPEED, MAV_FRAME_MISSION);
    speed.insert("parameters", QJsonArray{1, 5, 50, 0, 0, 0, 0});
    QVERIFY(!MissionPlanSummary::isStandardSpeedSetting(speed));
    speed.insert("parameters", QJsonArray{1, QJsonValue::Null, -1, 0, 0, 0, 0});
    QVERIFY(!MissionPlanSummary::isStandardSpeedSetting(speed));
}

void MissionPlanSummaryTest::revisionTracksContent()
{
    QJsonObject original = mission({missionItem(0, MAV_CMD_NAV_TAKEOFF)});
    const QJsonValue revision = MissionPlanSummary::build(original).value("contentRevision");
    original.insert("currentIndex", 1);
    QCOMPARE(MissionPlanSummary::build(original).value("contentRevision"), revision);
    original.insert("items", QJsonArray{missionItem(0, MAV_CMD_NAV_LAND)});
    QVERIFY(MissionPlanSummary::build(original).value("contentRevision") != revision);
}
