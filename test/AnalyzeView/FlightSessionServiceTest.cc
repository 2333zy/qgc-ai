#include "FlightSessionServiceTest.h"
#include "FlightTaskService.h"
#include "FlightSessionService.h"
#include "PreflightTestHelpers.h"

#include <QtCore/QJsonDocument>
#include <QtQml/QQmlComponent>
#include <QtQml/QQmlEngine>
#include <QtQuick/QQuickItem>
#include <QtTest/QTest>

using namespace PreflightTestHelpers;

bool FlightSessionServiceTest::_prepareReady(FlightTaskService &service, bool withSpeedSetting)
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

void FlightSessionServiceTest::_flightSessionBinding()
{
    _connectMockLink();
    FlightTaskService service;
    QVERIFY(_prepareReady(service));
    const QVariantMap request = service.prepareMissionExecution(_vehicle);
    const QVariantMap preflight = service.preflight()->report();
    QVERIFY(service.sessions()->currentSession().isEmpty());
    bool boundBeforeCommands = false;
    connect(&service, &FlightTaskService::missionExecutionChanged, this, [&] {
        if (service.missionExecution().value("state").toString() != "setting_mode") return;
        boundBeforeCommands = !service.sessions()->currentSession().value("flightId").toString().isEmpty()
            && _mockLink->receivedMavCommandCount(MAV_CMD_DO_SET_MODE) == 0
            && _mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM) == 0;
    });
    const QString requestId = request.value("requestId").toString();
    connect(service.sessions(), &FlightSessionService::sessionChanged, this, [&] {
        service.confirmMissionExecution(requestId);
    });
    service.confirmMissionExecution(requestId);
    QVERIFY(boundBeforeCommands);
    const QVariantMap session = service.sessions()->currentSession();
    QVERIFY(!session.value("flightId").toString().isEmpty());
    QCOMPARE(service.missionExecution().value("flightId"), session.value("flightId"));
    QCOMPARE(session.value("requestId"), request.value("requestId"));
    QCOMPARE(session.value("checkId"), request.value("checkId"));
    QVERIFY(!session.value("vehicleSessionId").toString().isEmpty());
    QCOMPARE(session.value("mission"), request.value("mission"));
    QCOMPARE(session.value("preflightReport").toMap(), preflight);
    QCOMPARE(session.value("home"), request.value("home"));
    QCOMPARE(session.value("vehicleId").toInt(), _vehicle->id());
    QCOMPARE(session.value("routeContentHash").toString().size(), 64);
    QCOMPARE(session.value("missionCompletion").toString(), QStringLiteral("unknown"));
    service.confirmMissionExecution(requestId);
    QCOMPARE(service.sessions()->history().size(), 1);
    QCOMPARE(service.sessions()->currentSession().value("flightId"), session.value("flightId"));

    QQmlEngine engine;
    engine.addImportPath(QStringLiteral("qrc:/qml"));
    QQmlComponent component(&engine, QUrl(QStringLiteral("qrc:/qml/QGroundControl/AnalyzeView/AIFlightSessionPanel.qml")));
    QVERIFY2(component.isReady(), qPrintable(component.errorString()));
    const QVariantMap properties{{QStringLiteral("sessionService"), QVariant::fromValue<QObject*>(service.sessions())}};
    {
        QScopedPointer<QObject> panel(component.createWithInitialProperties(properties));
        QVERIFY2(panel, qPrintable(component.errorString()));
        QCOMPARE(panel->property("session").toMap().value("flightId"), session.value("flightId"));
    }
    QScopedPointer<QObject> reopened(component.createWithInitialProperties(properties));
    QVERIFY(reopened);
    QCOMPARE(reopened->property("session").toMap().value("flightId"), session.value("flightId"));
    QCOMPARE(service.sessions()->history().size(), 1);
}

void FlightSessionServiceTest::_flightSessionRouteIdentity()
{
    const QJsonObject item{{"sequenceNumber", 0}, {"command", MAV_CMD_NAV_TAKEOFF},
        {"frame", MAV_FRAME_GLOBAL_RELATIVE_ALT}, {"autoContinue", true},
        {"parameters", QJsonArray{0, 0, 0, 0, 47.397, 8.545, 10}}};
    const QJsonObject mission{{"items", QJsonArray{item}}, {"currentIndex", 0}, {"syncComplete", true}};
    const QString original = FlightSessionService::routeContentHash(mission);
    QJsonObject progressed = mission;
    progressed.insert("currentIndex", 1);
    progressed.insert("syncComplete", false);
    progressed.insert("vehicleId", 255);
    QCOMPARE(FlightSessionService::routeContentHash(progressed), original);
    QJsonObject changed = item;
    changed.insert("parameters", QJsonArray{0, 0, 0, 0, 47.397, 8.545, 20});
    progressed.insert("items", QJsonArray{changed});
    QVERIFY(FlightSessionService::routeContentHash(progressed) != original);
}
