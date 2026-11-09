#include "FlightSessionServiceTest.h"
#include "FlightTaskService.h"
#include "FlightSessionService.h"
#include "AIDiagnosticContextBuilder.h"
#include "QGCPalette.h"
#include "PreflightTestHelpers.h"

#include <QtCore/QJsonDocument>
#include <QtCore/QUuid>
#include <QtCore/QDir>
#include <QtGui/QImage>
#include <QtQml/QQmlComponent>
#include <QtQml/QQmlEngine>
#include <QtQuick/QQuickItem>
#include <QtQuick/QQuickWindow>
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

namespace {
QVariantMap observationRequest()
{
    return {{QStringLiteral("requestId"), QUuid::createUuid().toString(QUuid::WithoutBraces)}};
}

void observedHeartbeat(Vehicle &vehicle, bool armed, int component = -1, int system = -1)
{
    mavlink_message_t message{};
    mavlink_heartbeat_t heartbeat{};
    heartbeat.type = MAV_TYPE_QUADROTOR;
    heartbeat.autopilot = MAV_AUTOPILOT_PX4;
    heartbeat.base_mode = armed ? MAV_MODE_FLAG_SAFETY_ARMED : 0;
    mavlink_msg_heartbeat_encode(system < 0 ? vehicle.id() : system,
        component < 0 ? vehicle.defaultComponentId() : component, &message, &heartbeat);
    emit vehicle.mavlinkMessageReceived(message);
}

void observedLandedState(Vehicle &vehicle, int state, int component = -1)
{
    mavlink_message_t message{};
    mavlink_extended_sys_state_t flightState{};
    flightState.landed_state = state;
    mavlink_msg_extended_sys_state_encode(vehicle.id(), component < 0 ? vehicle.defaultComponentId() : component, &message, &flightState);
    emit vehicle.mavlinkMessageReceived(message);
}

void observedMission(Vehicle &vehicle, int state, int total, int sequence, int component = -1, quint32 missionId = 0)
{
    mavlink_message_t message{};
    mavlink_mission_current_t current{};
    current.seq = sequence;
    current.total = total;
    current.mission_state = state;
    current.mission_id = missionId;
    mavlink_msg_mission_current_encode(vehicle.id(), component < 0 ? vehicle.defaultComponentId() : component, &message, &current);
    emit vehicle.mavlinkMessageReceived(message);
}
} // namespace

void FlightSessionServiceTest::_flightSessionLifecycle()
{
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    FlightSessionService sessions;
    sessions._landedStableMs = 25;
    const QString id = sessions.beginSession(&vehicle, observationRequest(), {}, {}, {});
    QVERIFY(!id.isEmpty());
    observedHeartbeat(vehicle, false);
    observedLandedState(vehicle, MAV_LANDED_STATE_ON_GROUND);
    QVERIFY(sessions.observing()); // A ground sample during startup must not end the attempt.
    observedLandedState(vehicle, MAV_LANDED_STATE_IN_AIR, MAV_COMP_ID_CAMERA);
    observedHeartbeat(vehicle, true, -1, 255);
    QVERIFY(!sessions.currentSession().value("takeoffConfirmed").toBool());
    observedHeartbeat(vehicle, true);
    observedLandedState(vehicle, MAV_LANDED_STATE_IN_AIR);
    QCOMPARE(sessions.currentSession().value("state").toString(), QStringLiteral("airborne"));
    QVERIFY(!sessions.currentSession().value("takeoffConfirmedAtUtc").toString().isEmpty());
    observedLandedState(vehicle, MAV_LANDED_STATE_LANDING);
    QCOMPARE(sessions.currentSession().value("state").toString(), QStringLiteral("landing"));
    observedLandedState(vehicle, MAV_LANDED_STATE_ON_GROUND);
    QVERIFY(sessions.observing()); // Landing alone is insufficient while armed.
    observedHeartbeat(vehicle, false);
    QVERIFY(sessions.observing()); // Wait for stable, fresh evidence.
    QTest::qWait(35);
    sessions._evaluate();
    QVERIFY(!sessions.observing());
    const QVariantMap ended = sessions.currentSession();
    QCOMPARE(ended.value("state").toString(), QStringLiteral("ended"));
    QCOMPARE(ended.value("outcome").toString(), QStringLiteral("landed_completion_unknown"));
    QVERIFY(!ended.value("endedAtUtc").toString().isEmpty());
    QVERIFY(ended.value("flightDurationMs").toLongLong() >= 0);
    observedLandedState(vehicle, MAV_LANDED_STATE_IN_AIR);
    QCOMPARE(sessions.currentSession(), ended);
    QCOMPARE(sessions.history().size(), 1);
    int takeoffs = 0;
    for (const QVariant &event : ended.value("events").toList()) if (event.toMap().value("type").toString() == "takeoff") ++takeoffs;
    QCOMPARE(takeoffs, 1);
}

void FlightSessionServiceTest::_flightSessionTelemetryGap()
{
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    FlightSessionService sessions;
    sessions._freshnessMs = 15;
    sessions._landedStableMs = 25;
    QVERIFY(!sessions.beginSession(&vehicle, observationRequest(), {}, {}, {}).isEmpty());
    observedHeartbeat(vehicle, true);
    observedLandedState(vehicle, MAV_LANDED_STATE_IN_AIR);
    observedLandedState(vehicle, MAV_LANDED_STATE_ON_GROUND);
    observedHeartbeat(vehicle, false);
    // No timer tick occurs in this gap. New messages must still reset stability.
    QTest::qWait(40);
    observedHeartbeat(vehicle, false);
    observedLandedState(vehicle, MAV_LANDED_STATE_ON_GROUND);
    QVERIFY(sessions.observing());
    QVERIFY(sessions.currentSession().value("hadObservationGap").toBool());
    sessions._freshnessMs = 3000;
    QTest::qWait(35);
    sessions._evaluate();
    QCOMPARE(sessions.currentSession().value("state").toString(), QStringLiteral("ended"));
    QVERIFY(!sessions.currentSession().contains("flightDurationMs"));
    QVERIFY(sessions.currentSession().contains("observedFlightSpanMs"));

    QVERIFY(!sessions.beginSession(&vehicle, observationRequest(), {}, {}, {}).isEmpty());
    observedHeartbeat(vehicle, true);
    observedLandedState(vehicle, MAV_LANDED_STATE_IN_AIR);
    sessions._freshnessMs = 1;
    QTest::qWait(5);
    sessions._evaluate();
    QCOMPARE(sessions.currentSession().value("state").toString(), QStringLiteral("observation_interrupted"));
    QVERIFY(sessions.currentSession().value("endedAtUtc").toString().isEmpty());
    sessions.updateStartup(sessions.currentSession().value("requestId").toString(), "started", "started", true);
    sessions.endObservation("wrong-id");
    QVERIFY(sessions.observing());
    sessions.endObservation(sessions.currentSession().value("flightId").toString());
    QVERIFY(!sessions.observing());
    QCOMPARE(sessions.currentSession().value("outcome").toString(), QStringLiteral("unknown"));
    QVERIFY(sessions.currentSession().value("endedAtUtc").toString().isEmpty());
}

void FlightSessionServiceTest::_flightSessionStartOutcome_data()
{
    QTest::addColumn<bool>("armSent");
    QTest::newRow("stopped-before-arming") << false;
    QTest::newRow("arming-outcome-unknown") << true;
}

void FlightSessionServiceTest::_flightSessionStartOutcome()
{
    QFETCH(bool, armSent);
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    FlightSessionService sessions;
    sessions._landedStableMs = 0;
    const QVariantMap request = observationRequest();
    QVERIFY(!sessions.beginSession(&vehicle, request, {}, {}, {}).isEmpty());
    sessions.updateStartup(request.value("requestId").toString(), armSent ? "unverified" : "failed", "test", armSent);
    observedHeartbeat(vehicle, false);
    observedLandedState(vehicle, MAV_LANDED_STATE_ON_GROUND);
    QCOMPARE(sessions.currentSession().value("state").toString(), armSent ? QStringLiteral("start_unconfirmed") : QStringLiteral("not_flown"));
    QVERIFY(!sessions.observing());
    QVERIFY(sessions.currentSession().value("takeoffConfirmedAtUtc").toString().isEmpty());
    QVERIFY(!sessions.currentSession().contains("flightDurationMs"));
}

void FlightSessionServiceTest::_flightSessionConnectionIdentity()
{
    QScopedPointer<Vehicle> original(new Vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR));
    Vehicle other(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR); // Same system ID, different object.
    FlightSessionService sessions;
    const QString flightId = sessions.beginSession(original.data(), observationRequest(), {}, {}, {});
    QVERIFY(!flightId.isEmpty());
    observedHeartbeat(other, true);
    observedLandedState(other, MAV_LANDED_STATE_IN_AIR);
    QVERIFY(!sessions.currentSession().value("takeoffConfirmed").toBool());
    QVERIFY(sessions.beginSession(&other, observationRequest(), {}, {}, {}).isEmpty());
    observedHeartbeat(*original, true);
    observedLandedState(*original, MAV_LANDED_STATE_IN_AIR);
    QVERIFY(sessions.currentSession().value("takeoffConfirmed").toBool());
    original.reset();
    QCOMPARE(sessions.currentSession().value("state").toString(), QStringLiteral("observation_interrupted"));
    QVERIFY(!sessions.observing());
    QVERIFY(sessions.currentSession().value("endedAtUtc").toString().isEmpty());
    observedHeartbeat(other, false);
    observedLandedState(other, MAV_LANDED_STATE_ON_GROUND);
    QCOMPARE(sessions.currentSession().value("flightId").toString(), flightId);
    QVERIFY(!sessions.beginSession(&other, observationRequest(), {}, {}, {}).isEmpty());
    QCOMPARE(sessions.history().size(), 2);
    QCOMPARE(sessions.history().first().toMap().value("flightId").toString(), flightId);
    QCOMPARE(sessions.history().first().toMap().value("outcome").toString(), QStringLiteral("unknown"));
}

void FlightSessionServiceTest::_flightSessionMissionCompletion()
{
    _connectMockLink();
    FlightTaskService service;
    QVERIFY(_prepareReady(service));
    FlightSessionService *sessions = service.sessions();
    sessions->_landedStableMs = 0;
    const QJsonObject snapshot = AIDiagnosticContextBuilder::buildPreflightSnapshot(_vehicle);
    const int count = snapshot.value("mission").toObject().value("itemCount").toInt();
    QVERIFY(!sessions->beginSession(_vehicle, observationRequest(), {}, {}, snapshot).isEmpty());
    observedHeartbeat(*_vehicle, true);
    observedLandedState(*_vehicle, MAV_LANDED_STATE_IN_AIR);
    observedMission(*_vehicle, MISSION_STATE_COMPLETE, count, count - 1);
    QCOMPARE(sessions->currentSession().value("missionCompletion").toString(), QStringLiteral("unknown"));
    observedMission(*_vehicle, MISSION_STATE_UNKNOWN, count, count - 1);
    QCOMPARE(sessions->currentSession().value("missionCompletion").toString(), QStringLiteral("unknown"));
    observedMission(*_vehicle, MISSION_STATE_ACTIVE, count, 0);
    observedMission(*_vehicle, MISSION_STATE_COMPLETE, count, count - 1, MAV_COMP_ID_CAMERA);
    QCOMPARE(sessions->currentSession().value("missionCompletion").toString(), QStringLiteral("unknown"));
    observedMission(*_vehicle, MISSION_STATE_COMPLETE, count + 1, count - 1);
    QCOMPARE(sessions->currentSession().value("missionCompletion").toString(), QStringLiteral("unknown"));
    observedMission(*_vehicle, MISSION_STATE_COMPLETE, count, count - 1);
    QCOMPARE(sessions->currentSession().value("missionCompletion").toString(), QStringLiteral("confirmed"));
    QVERIFY(sessions->observing()); // Explicit mission completion does not prove landing.
    observedLandedState(*_vehicle, MAV_LANDED_STATE_ON_GROUND);
    observedHeartbeat(*_vehicle, false);
    QCOMPARE(sessions->currentSession().value("outcome").toString(), QStringLiteral("landed_completed"));
    QVERIFY(!sessions->beginSession(_vehicle, observationRequest(), {}, {}, snapshot).isEmpty());
    observedHeartbeat(*_vehicle, true);
    observedLandedState(*_vehicle, MAV_LANDED_STATE_IN_AIR);
    observedMission(*_vehicle, MISSION_STATE_ACTIVE, count, 0);
    _vehicle->missionManager()->missionItems().at(1)->setParam7(60);
    observedMission(*_vehicle, MISSION_STATE_COMPLETE, count, count - 1);
    QVERIFY(!sessions->currentSession().value("routeReferenceValid").toBool());
    QCOMPARE(sessions->currentSession().value("missionCompletion").toString(), QStringLiteral("unknown"));
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
}

void FlightSessionServiceTest::_flightSessionPanelPersistenceAndLayout()
{
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    FlightSessionService sessions;
    sessions._landedStableMs = 0;
    QQmlEngine engine;
    engine.addImportPath(QStringLiteral("qrc:/qml"));
    QSignalSpy warnings(&engine, &QQmlEngine::warnings);
    QQmlComponent component(&engine, QUrl(QStringLiteral("qrc:/qml/QGroundControl/AnalyzeView/AIFlightSessionPanel.qml")));
    QVERIFY2(component.isReady(), qPrintable(component.errorString()));
    const QVariantMap properties{{QStringLiteral("sessionService"), QVariant::fromValue<QObject*>(&sessions)}};
    for (bool interrupted : {true, false}) {
        const QVariantMap request = observationRequest();
        const QString id = sessions.beginSession(&vehicle, request, {}, {}, {});
        QVERIFY(!id.isEmpty());
        sessions.updateStartup(request.value("requestId").toString(), "started", "Start confirmed", true);
        observedHeartbeat(vehicle, true);
        observedLandedState(vehicle, MAV_LANDED_STATE_IN_AIR);
        if (interrupted) sessions._interrupt(QStringLiteral("Aircraft communication was lost; landing and mission completion remain unconfirmed."), true);
        else {
            observedLandedState(vehicle, MAV_LANDED_STATE_ON_GROUND);
            observedHeartbeat(vehicle, false);
        }
        sessions._timer.stop();
        QScopedPointer<QObject> panel(component.createWithInitialProperties(properties));
        QVERIFY2(panel, qPrintable(component.errorString()));
        QQuickItem *visual = qobject_cast<QQuickItem*>(panel.data());
        QVERIFY(visual);
        panel->setProperty("detailsExpanded", true);
        QQuickWindow window;
        QGCPalette palette;
        window.setColor(palette.window());
        visual->setParentItem(window.contentItem());
        window.show();
        for (int width : {720, 420}) {
            visual->setWidth(width);
            QTest::qWait(50);
            visual->setHeight(visual->implicitHeight());
            window.resize(width, qCeil(visual->implicitHeight()));
            QTest::qWait(50);
            const auto fits = [width](QQuickItem *item, const auto &self) -> bool {
                for (QQuickItem *child : item->childItems()) {
                    if (child->isVisible() && child->width() > width + 1) return false;
                    if (!self(child, self)) return false;
                }
                return true;
            };
            QVERIFY(fits(visual, fits));
            const QImage screenshot = window.grabWindow();
            const QString output = qEnvironmentVariable("QGC_UNITTEST_OUTPUT");
            if (!screenshot.isNull() && !output.isEmpty()) {
                QVERIFY(screenshot.save(QDir(output).filePath(QStringLiteral("flight-session-%1-%2.png").arg(interrupted ? "interrupted" : "ended").arg(width))));
            }
        }
        if (interrupted) {
            QScopedPointer<QObject> reopened(component.createWithInitialProperties(properties));
            QVERIFY(reopened);
            QCOMPARE(reopened->property("session").toMap().value("flightId").toString(), id);
            QCOMPARE(reopened->property("session").toMap().value("state").toString(), QStringLiteral("observation_interrupted"));
            QObject *end = reopened->findChild<QObject*>(QStringLiteral("endFlightObservationButton"));
            QVERIFY(end);
            QVERIFY(QMetaObject::invokeMethod(end, "clicked"));
            QVERIFY(!sessions.observing());
            QCOMPARE(sessions.currentSession().value("outcome").toString(), QStringLiteral("unknown"));
        }
    }
    for (const QList<QVariant> &notification : warnings) {
        for (const QQmlError &error : notification.first().value<QList<QQmlError>>()) {
            QVERIFY2(!error.url().fileName().startsWith(QStringLiteral("AIFlightSessionPanel")), qPrintable(error.toString()));
        }
    }
}
