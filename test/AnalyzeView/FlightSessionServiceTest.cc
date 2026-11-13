/**
 * @file FlightSessionServiceTest.cc
 * @brief Verify bounded flight records and persistent mission/return-setting provenance.
 * @author Original contributors: see Git history; Codex (M4/M5 provenance assertions)
 * @date 2026-11-12 (M4/M5 provenance assertions)
 * @ingroup AnalyzeViewTest
 */
#include "FlightSessionServiceTest.h"
#include "FlightTaskService.h"
#include "FlightSessionService.h"
#include "AIDiagnosticContextBuilder.h"
#include "AppSettings.h"
#include "QGCPalette.h"
#include "PreflightTestHelpers.h"
#include "SettingsManager.h"

#include <QtCore/QJsonDocument>
#include <QtCore/QUuid>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QtMath>
#include <QtGui/QImage>
#include <QtQml/QQmlComponent>
#include <QtQml/QQmlEngine>
#include <QtQuick/QQuickItem>
#include <QtQuick/QQuickWindow>
#include <QtTest/QTest>
#include <QtTest/QSignalSpy>

#include <cmath>
#include <algorithm>
#include <limits>

using namespace PreflightTestHelpers;

void FlightSessionServiceTest::init()
{
    UnitTest::init();
    QVERIFY(_recordsDirectory.isValid());
    auto *path = SettingsManager::instance()->appSettings()->savePath();
    _previousSavePath = path->rawValue().toString();
    path->setRawValue(_recordsDirectory.path());
}

void FlightSessionServiceTest::cleanup()
{
    SettingsManager::instance()->appSettings()->savePath()->setRawValue(_previousSavePath);
    UnitTest::cleanup();
}

bool FlightSessionServiceTest::_prepareReady(FlightTaskService &service, bool withSpeedSetting)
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

void FlightSessionServiceTest::_flightSessionBinding()
{
    _connectMockLink();
    FlightTaskService service;
    QVERIFY(_prepareReady(service));
    const QVariantMap request = service.prepareMissionExecution(_vehicle);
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
    QVERIFY(session.value("checkId").toString().isEmpty());
    QVERIFY(!session.value("vehicleSessionId").toString().isEmpty());
    QCOMPARE(session.value("mission"), request.value("mission"));
    QVERIFY(session.value("preflightReport").toMap().isEmpty());
    const QVariantMap readiness = session.value("missionReadiness").toMap();
    QCOMPARE(readiness.value("source").toString(), QStringLiteral("flight_controller"));
    QVERIFY(readiness.value("canConfirm").toBool());
    QVERIFY(readiness.value("healthAndArmingCheckReport").toMap().value("canStartMission").toBool());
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
    QSignalSpy started(&sessions, &FlightSessionService::sessionStarted);
    QSignalSpy landed(&sessions, &FlightSessionService::flightLanded);
    sessions._landedStableMs = 25;
    const QString id = sessions.beginSession(&vehicle, observationRequest(), {}, {}, {});
    QVERIFY(!id.isEmpty());
    QCOMPARE(started.count(), 1);
    QCOMPARE(started.first().at(0).value<Vehicle*>(), &vehicle);
    QCOMPARE(started.first().at(1).toMap().value("flightId").toString(), id);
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
    QVERIFY(landed.isEmpty());
    observedHeartbeat(vehicle, false);
    QVERIFY(sessions.observing()); // Wait for stable, fresh evidence.
    QTest::qWait(35);
    sessions._evaluate();
    QVERIFY(!sessions.observing());
    const QVariantMap ended = sessions.currentSession();
    QCOMPARE(ended.value("state").toString(), QStringLiteral("ended"));
    QCOMPARE(ended.value("outcome").toString(), QStringLiteral("landed_completion_unknown"));
    QCOMPARE(landed.count(), 1);
    QCOMPARE(landed.first().at(0).value<Vehicle*>(), &vehicle);
    QCOMPARE(landed.first().at(1).toMap().value("flightId").toString(), id);
    QVERIFY(!ended.value("endedAtUtc").toString().isEmpty());
    QVERIFY(ended.value("flightDurationMs").toLongLong() >= 0);
    observedLandedState(vehicle, MAV_LANDED_STATE_IN_AIR);
    QCOMPARE(sessions.currentSession(), ended);
    QCOMPARE(landed.count(), 1);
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
    QTRY_COMPARE_WITH_TIMEOUT(sessions.currentSession().value("storage").toString(), QStringLiteral("saved"), 5000);
    const QVariantMap report = sessions.latestReportSession().value("report").toMap();
    QCOMPARE(report.value("flightId"), sessions.currentSession().value("flightId"));
    QVERIFY(report.value("takeoffConfirmed").toBool());
    QVERIFY(report.value("landingConfirmed").toBool());
    QVERIFY(report.value("metrics").toMap().value("flightDuration").toMap().value("value").isNull());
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
    QSignalSpy landed(&sessions, &FlightSessionService::flightLanded);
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
    QTRY_COMPARE_WITH_TIMEOUT(sessions.currentSession().value("storage").toString(), QStringLiteral("saved"), 5000);
    const QVariantMap report = sessions.latestReportSession().value("report").toMap();
    QCOMPARE(report.value("flightId"), sessions.currentSession().value("flightId"));
    QCOMPARE(report.value("startupState").toString(), armSent ? QStringLiteral("unverified") : QStringLiteral("failed"));
    QVERIFY(!report.value("takeoffConfirmed").toBool());
    QVERIFY(!report.value("landingConfirmed").toBool());
    QVERIFY(landed.isEmpty());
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
    const QString blocked = QDir(_recordsDirectory.path()).filePath(QStringLiteral("blocked"));
    QFile blockedFile(blocked);
    QVERIFY(blockedFile.open(QIODevice::WriteOnly));
    blockedFile.close();
    for (const QString &scenario : {QStringLiteral("interrupted"), QStringLiteral("ended"), QStringLiteral("save-error")}) {
        const bool interrupted = scenario == QStringLiteral("interrupted");
        const bool saveError = scenario == QStringLiteral("save-error");
        sessions._storageDirectory = saveError ? blocked + QStringLiteral("/records") : QString();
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
            QTRY_COMPARE_WITH_TIMEOUT(sessions.currentSession().value("storage").toString(),
                saveError ? QStringLiteral("error") : QStringLiteral("saved"), 5000);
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
                QVERIFY(screenshot.save(QDir(output).filePath(QStringLiteral("flight-session-%1-%2.png").arg(scenario).arg(width))));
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

void FlightSessionServiceTest::_flightTelemetryValues()
{
    FlightTelemetryRecorder recorder;
    recorder.start("flight-1");
    const QString received = "2026-11-10T01:02:03.004Z";
    mavlink_message_t message{};
    mavlink_global_position_int_t position{};
    position.time_boot_ms = 1234;
    position.lat = 473970000;
    position.lon = 85455000;
    position.alt = 488056;
    position.relative_alt = 25000;
    position.vx = 300;
    position.vy = 400;
    position.vz = -50;
    position.hdg = 35999;
    mavlink_msg_global_position_int_encode(1, 1, &message, &position);
    QVERIFY(recorder.record(message, received, 10));
    QVERIFY(recorder.record(message, received, 20)); // Unchanged values in a new received packet still count.
    QCOMPARE(recorder.samples().size(), 2);
    QJsonObject sample = recorder.samples().first().toObject();
    QCOMPARE(sample.value("receivedAtUtc").toString(), received);
    QCOMPARE(sample.value("offsetMs").toInt(), 10);
    QCOMPARE(sample.value("flightId").toString(), QStringLiteral("flight-1"));
    QCOMPARE(sample.value("sourceTime").toObject().value("value").toInt(), 1234);
    QCOMPARE(sample.value("source").toObject().value("systemId").toInt(), 1);
    QJsonObject fields = sample.value("fields").toObject();
    QCOMPARE(fields.value("latitude").toObject().value("value").toDouble(), 47.397);
    QCOMPARE(fields.value("altitudeAboveHome").toObject().value("value").toInt(), 25);
    QCOMPARE(fields.value("groundSpeed").toObject().value("value").toInt(), 5);
    QCOMPARE(fields.value("velocityDown").toObject().value("value").toDouble(), -0.5);

    mavlink_attitude_t attitude{};
    attitude.roll = qDegreesToRadians(30.0f);
    attitude.pitch = qDegreesToRadians(-15.0f);
    mavlink_msg_attitude_encode(1, 1, &message, &attitude);
    QVERIFY(recorder.record(message, received, 30));
    fields = recorder.samples().last().toObject().value("fields").toObject();
    QVERIFY(std::abs(fields.value("roll").toObject().value("value").toDouble() - 30) < 0.001);
    QVERIFY(std::abs(fields.value("pitch").toObject().value("value").toDouble() + 15) < 0.001);

    mavlink_battery_status_t battery{};
    for (quint16 &voltage : battery.voltages) voltage = UINT16_MAX;
    battery.voltages[0] = 12000;
    battery.voltages_ext[0] = 4000;
    battery.current_battery = 250;
    battery.battery_remaining = 0; // A real empty battery is not missing data.
    battery.temperature = -500;
    for (int id : {2, 7}) {
        battery.id = id;
        mavlink_msg_battery_status_encode(1, 1, &message, &battery);
        QVERIFY(recorder.record(message, received, 40));
    }
    fields = recorder.samples().last().toObject().value("fields").toObject();
    QCOMPARE(fields.value("batteryId").toObject().value("value").toInt(), 7);
    QCOMPARE(fields.value("voltage").toObject().value("value").toInt(), 16);
    QCOMPARE(fields.value("current").toObject().value("value").toDouble(), 2.5);
    QCOMPARE(fields.value("temperature").toObject().value("value").toInt(), -5);
    QCOMPARE(fields.value("remaining").toObject().value("state").toString(), QStringLiteral("valid"));
    QCOMPARE(fields.value("remaining").toObject().value("value").toInt(), 0);
    const QJsonObject sources = recorder.summary(40).value("sources").toObject();
    QVERIFY(sources.contains("BATTERY_STATUS:2"));
    QVERIFY(sources.contains("BATTERY_STATUS:7"));
}

void FlightSessionServiceTest::_flightTelemetryUnknownValues()
{
    FlightTelemetryRecorder recorder;
    recorder.start("unknowns");
    mavlink_message_t message{};
    mavlink_battery_status_t battery{};
    for (quint16 &voltage : battery.voltages) voltage = UINT16_MAX;
    battery.battery_remaining = -1;
    battery.current_battery = -1;
    battery.current_consumed = -1;
    battery.temperature = INT16_MAX;
    mavlink_msg_battery_status_encode(1, 1, &message, &battery);
    recorder.record(message, "test", 0);
    QJsonObject fields = recorder.samples().last().toObject().value("fields").toObject();
    for (const QString &key : {"voltage", "remaining", "current", "temperature", "consumedCharge", "remainingTime", "chargeState"}) {
        QCOMPARE(fields.value(key).toObject().value("state").toString(), QStringLiteral("missing"));
        QVERIFY(fields.value(key).toObject().value("value").isNull());
    }
    mavlink_attitude_t attitude{};
    attitude.roll = std::numeric_limits<float>::quiet_NaN();
    attitude.yaw = std::numeric_limits<float>::infinity();
    mavlink_msg_attitude_encode(1, 1, &message, &attitude);
    recorder.record(message, "test", 1);
    fields = recorder.samples().last().toObject().value("fields").toObject();
    QCOMPARE(fields.value("roll").toObject().value("state").toString(), QStringLiteral("invalid"));
    QVERIFY(fields.value("yaw").toObject().value("value").isNull());
    QCOMPARE(fields.value("pitch").toObject().value("value").toInt(), 0);

    mavlink_gps_raw_int_t gps{};
    gps.time_usec = std::numeric_limits<quint64>::max();
    gps.eph = gps.epv = gps.vel = gps.cog = UINT16_MAX;
    gps.satellites_visible = UINT8_MAX;
    mavlink_msg_gps_raw_int_encode(1, 1, &message, &gps);
    recorder.record(message, "test", 2);
    fields = recorder.samples().last().toObject().value("fields").toObject();
    QCOMPARE(fields.value("hdop").toObject().value("state").toString(), QStringLiteral("missing"));
    QCOMPARE(recorder.samples().last().toObject().value("sourceTime").toObject().value("value").toString(),
             QStringLiteral("18446744073709551615"));

    mavlink_attitude_quaternion_t quaternion{};
    mavlink_msg_attitude_quaternion_encode(1, 1, &message, &quaternion);
    recorder.record(message, "test", 3);
    fields = recorder.samples().last().toObject().value("fields").toObject();
    QCOMPARE(fields.value("quaternionNorm").toObject().value("state").toString(), QStringLiteral("invalid"));

    mavlink_mission_current_t current{};
    current.mission_state = UINT8_MAX;
    mavlink_msg_mission_current_encode(1, 1, &message, &current);
    recorder.record(message, "test", 4);
    fields = recorder.samples().last().toObject().value("fields").toObject();
    QCOMPARE(fields.value("missionState").toObject().value("state").toString(), QStringLiteral("invalid"));
    mavlink_statustext_t status{};
    status.severity = UINT8_MAX;
    mavlink_msg_statustext_encode(1, 1, &message, &status);
    recorder.record(message, "test", 5);
    fields = recorder.samples().last().toObject().value("fields").toObject();
    QCOMPARE(fields.value("severity").toObject().value("state").toString(), QStringLiteral("invalid"));
}

void FlightSessionServiceTest::_flightTelemetryBoundsAndFreshness()
{
    FlightTelemetryRecorder recorder(2);
    recorder.start("bounded");
    mavlink_message_t message{};
    mavlink_attitude_t attitude{};
    mavlink_msg_attitude_encode(1, 1, &message, &attitude);
    for (int offset : {0, 100, 200}) QVERIFY(recorder.record(message, "test", offset));
    QCOMPARE(recorder.samples().size(), 2);
    QCOMPARE(recorder.summary(200).value("droppedCount").toInt(), 1);
    QVERIFY(recorder.summary(200).value("truncated").toBool());
    QCOMPARE(recorder.summary(1200).value("sources").toObject().value("ATTITUDE").toObject().value("state").toString(), QStringLiteral("stale"));
    recorder.stop(250);
    const QJsonObject frozen = recorder.summary(250);
    QVERIFY(!recorder.record(message, "test", 300));
    QCOMPARE(recorder.summary(10000), frozen);
    recorder.start("next");
    QVERIFY(recorder.samples().isEmpty());
    QCOMPARE(recorder.summary(0).value("droppedCount").toInt(), 0);
    QVERIFY(recorder.record(message, "test", 0));
    QCOMPARE(recorder.samples().first().toObject().value("flightId").toString(), QStringLiteral("next"));

    FlightTelemetryRecorder byteLimited(100, 1);
    byteLimited.start("bytes");
    QVERIFY(byteLimited.record(message, "test", 0));
    QVERIFY(byteLimited.samples().isEmpty());
    QCOMPARE(byteLimited.summary(0).value("droppedCount").toInt(), 1);
}

void FlightSessionServiceTest::_flightTelemetrySessionIsolation()
{
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    Vehicle other(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    FlightSessionService sessions;
    sessions._landedStableMs = 0;
    const QString id = sessions.beginSession(&vehicle, observationRequest(), {}, {}, {});
    QVERIFY(!id.isEmpty());
    mavlink_message_t message{};
    mavlink_attitude_t attitude{};
    mavlink_msg_attitude_encode(vehicle.id(), vehicle.defaultComponentId(), &message, &attitude);
    emit other.mavlinkMessageReceived(message);
    QVERIFY(sessions._telemetry.samples().isEmpty());
    mavlink_msg_attitude_encode(vehicle.id(), MAV_COMP_ID_CAMERA, &message, &attitude);
    emit vehicle.mavlinkMessageReceived(message);
    QVERIFY(sessions._telemetry.samples().isEmpty());
    mavlink_msg_attitude_encode(vehicle.id(), vehicle.defaultComponentId(), &message, &attitude);
    emit vehicle.mavlinkMessageReceived(message);
    QCOMPARE(sessions._telemetry.samples().size(), 1);
    sessions._linkLost = true;
    emit vehicle.mavlinkMessageReceived(message);
    QCOMPARE(sessions._telemetry.samples().size(), 1);
    sessions._linkLost = false;
    observedHeartbeat(vehicle, true);
    observedLandedState(vehicle, MAV_LANDED_STATE_IN_AIR);
    observedLandedState(vehicle, MAV_LANDED_STATE_ON_GROUND);
    observedHeartbeat(vehicle, false);
    QVERIFY(!sessions.observing());
    const QJsonArray frozen = sessions._telemetry.samples();
    emit vehicle.mavlinkMessageReceived(message);
    QCOMPARE(sessions._telemetry.samples(), frozen);
    QCOMPARE(sessions.currentSession().value("telemetry").toMap().value("sampleCount").toInt(), frozen.size());
    QCOMPARE(frozen.first().toObject().value("flightId").toString(), id);
}

namespace {
QJsonObject readRecording(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(file.readAll()).object();
}
} // namespace

void FlightSessionServiceTest::_flightRecordEndSave()
{
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    FlightSessionService sessions;
    sessions._landedStableMs = 0;
    QSignalSpy saved(&sessions, &FlightSessionService::recordingSaved);
    const QJsonObject snapshot{{"mission", QJsonObject{{"items", QJsonArray{QJsonObject{{"command", MAV_CMD_NAV_TAKEOFF}}}}}},
                              {"home", QJsonObject{{"latitude", 47.397}}}};
    const QVariantMap preflight{{"checkId", "preflight-test"}, {"summary", QStringLiteral("飞前检查通过")}};
    QVariantMap request = observationRequest();
    const QVariantMap return_setting{{"operationId", "verified-return-setting-test"},
                                     {"parameter", "RTL_RETURN_ALT"},
                                     {"requestedValue", 10.0},
                                     {"verified", true},
                                     {"writeAcknowledged", true},
                                     {"readbackComplete", true}};
    const QVariantMap upload{{"uploadId", "verified-upload-test"},
                             {"draftId", "draft-version-test"},
                             {"revision", 2},
                             {"verified", true},
                             {"readbackComplete", true},
                             {"returnSetting", return_setting},
                             {"mission", snapshot.value("mission").toObject().toVariantMap()}};
    request.insert("missionUpload", upload);
    request.insert("returnSetting", return_setting);
    request.insert("monitoringTopics", QStringList{"gps", "battery"});
    const QString id = sessions.beginSession(&vehicle, request, {}, preflight, snapshot);
    QVERIFY(!id.isEmpty());
    const QString path = QDir(_recordsDirectory.path()).filePath(QStringLiteral("FlightRecords/%1.json").arg(id));
    observedHeartbeat(vehicle, true);
    observedLandedState(vehicle, MAV_LANDED_STATE_IN_AIR);
    QVERIFY(!QFileInfo::exists(path)); // This MVP intentionally writes only after observation ends.
    observedLandedState(vehicle, MAV_LANDED_STATE_ON_GROUND);
    observedHeartbeat(vehicle, false);
    QTRY_COMPARE_WITH_TIMEOUT(sessions.currentSession().value("storage").toString(), QStringLiteral("saved"), 5000);
    QCOMPARE(saved.size(), 1);
    QCOMPARE(sessions.currentSession().value("recordPath").toString(), path);
    const QJsonObject record = readRecording(path);
    QCOMPARE(record.value("format").toString(), QStringLiteral("qgc-flight-record"));
    QCOMPARE(record.value("schemaVersion").toInt(), 1);
    QCOMPARE(record.value("flightId").toString(), id);
    const QJsonObject report = record.value("report").toObject();
    QCOMPARE(report.value("format").toString(), QStringLiteral("qgc-flight-report"));
    QCOMPARE(report.value("flightId").toString(), id);
    QVERIFY(report.value("landingConfirmed").toBool());
    QCOMPARE(report.value("missionCompletion").toString(), QStringLiteral("unknown"));
    QCOMPARE(report.toVariantMap(), sessions.currentSession().value("report").toMap());
    QCOMPARE(sessions.latestReportSession().value("flightId").toString(), id);
    const QJsonObject session = record.value("session").toObject();
    QCOMPARE(session.value("storage").toString(), QStringLiteral("saved"));
    QCOMPARE(session.value("mission").toObject(), snapshot.value("mission").toObject());
    QCOMPARE(session.value("home").toObject(), snapshot.value("home").toObject());
    QCOMPARE(session.value("preflightReport").toObject().toVariantMap(), preflight);
    QCOMPARE(session.value("missionUpload").toObject().toVariantMap(), upload);
    QCOMPARE(report.value("missionUpload").toObject().toVariantMap(), upload);
    QCOMPARE(session.value("returnSetting").toObject().toVariantMap(), return_setting);
    QCOMPARE(report.value("returnSetting").toObject().toVariantMap(), return_setting);
    QCOMPARE(session.value("monitoringTopics").toArray(), (QJsonArray{"gps", "battery"}));
    QCOMPARE(report.value("monitoringTopics"), session.value("monitoringTopics"));
    QCOMPARE(session.value("outcome").toString(), QStringLiteral("landed_completion_unknown"));
    QCOMPARE(session.value("events").toArray().last().toObject().value("type").toString(), QStringLiteral("observation_ended"));
    const QJsonArray samples = record.value("samples").toArray();
    QCOMPARE(samples.size(), 4);
    for (qsizetype i = 0; i < samples.size(); ++i) {
        const QJsonObject sample = samples.at(i).toObject();
        QCOMPARE(sample.value("sampleIndex").toInt(), i);
        QCOMPARE(sample.value("flightId").toString(), id);
        QVERIFY(!sample.value("receivedAtUtc").toString().isEmpty());
    }
    sessions.retrySave(id);
    observedHeartbeat(vehicle, true);
    QCOMPARE(readRecording(path), record);
    QCOMPARE(saved.size(), 1);
    FlightSessionService reopened;
    QVERIFY(reopened.history().isEmpty()); // No automatic restart recovery in this scope.
    QVERIFY(reopened.latestReportSession().isEmpty());
    QVERIFY(QFileInfo::exists(path));
}

void FlightSessionServiceTest::_flightRecordSaveFailureAndRetry()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QFile blocker(QDir(directory.path()).filePath(QStringLiteral("blocker")));
    QVERIFY(blocker.open(QIODevice::WriteOnly));
    QCOMPARE(blocker.write("keep-existing-file"), 18);
    blocker.close();
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    FlightSessionService sessions;
    sessions._storageDirectory = blocker.fileName() + QStringLiteral("/records");
    sessions._landedStableMs = 0;
    const QString id = sessions.beginSession(&vehicle, observationRequest(), {}, {}, {});
    observedHeartbeat(vehicle, true);
    observedLandedState(vehicle, MAV_LANDED_STATE_IN_AIR);
    observedLandedState(vehicle, MAV_LANDED_STATE_ON_GROUND);
    observedHeartbeat(vehicle, false);
    QTRY_COMPARE_WITH_TIMEOUT(sessions.currentSession().value("storage").toString(), QStringLiteral("error"), 5000);
    QVERIFY(!sessions.currentSession().value("saveError").toString().isEmpty());
    QVERIFY(sessions.currentSession().value("savedAtUtc").toString().isEmpty());
    QVERIFY(!QFileInfo::exists(sessions.currentSession().value("recordPath").toString()));
    QCOMPARE(sessions.latestReportSession().value("report").toMap().value("flightId").toString(), id);
    QCOMPARE(sessions.latestReportSession().value("storage").toString(), QStringLiteral("error"));
    const QVariantMap unsavedReport = sessions.latestReportSession().value("report").toMap();
    sessions.retrySave("another-flight");
    QCOMPARE(sessions.currentSession().value("storage").toString(), QStringLiteral("error"));
    QQmlEngine engine;
    engine.addImportPath(QStringLiteral("qrc:/qml"));
    QQmlComponent component(&engine, QUrl(QStringLiteral("qrc:/qml/QGroundControl/AnalyzeView/AIFlightSessionPanel.qml")));
    QVERIFY2(component.isReady(), qPrintable(component.errorString()));
    const QVariantMap properties{{QStringLiteral("sessionService"), QVariant::fromValue<QObject*>(&sessions)}};
    QScopedPointer<QObject> panel(component.createWithInitialProperties(properties));
    QVERIFY(panel);
    QObject *retry = panel->findChild<QObject*>(QStringLiteral("retryFlightRecordSaveButton"));
    QVERIFY(retry);
    sessions._storageDirectory = QDir(directory.path()).filePath(QStringLiteral("飞行数据"));
    QVERIFY(QMetaObject::invokeMethod(retry, "clicked"));
    QTRY_COMPARE_WITH_TIMEOUT(sessions.currentSession().value("storage").toString(), QStringLiteral("saved"), 5000);
    const QString path = sessions.currentSession().value("recordPath").toString();
    QCOMPARE(readRecording(path).value("flightId").toString(), id);
    QCOMPARE(readRecording(path).value("report").toObject().toVariantMap(), unsavedReport);
    QVERIFY(blocker.open(QIODevice::ReadOnly));
    QCOMPARE(blocker.readAll(), QByteArray("keep-existing-file"));
    QVERIFY(sessions.currentSession().value("saveError").toString().isEmpty());
}

void FlightSessionServiceTest::_flightRecordConsecutiveSaves()
{
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    FlightSessionService sessions;
    sessions._landedStableMs = 0;
    const QString first = sessions.beginSession(&vehicle, observationRequest(), {}, {}, {});
    observedHeartbeat(vehicle, true);
    observedLandedState(vehicle, MAV_LANDED_STATE_IN_AIR);
    observedLandedState(vehicle, MAV_LANDED_STATE_ON_GROUND);
    observedHeartbeat(vehicle, false);
    const QString firstPath = sessions.currentSession().value("recordPath").toString();
    const QString second = sessions.beginSession(&vehicle, observationRequest(), {}, {}, {});
    QVERIFY(!first.isEmpty() && !second.isEmpty() && first != second);
    QTRY_COMPARE_WITH_TIMEOUT(sessions.history().first().toMap().value("storage").toString(), QStringLiteral("saved"), 5000);
    QCOMPARE(sessions.currentSession().value("flightId").toString(), second);
    QCOMPARE(sessions.currentSession().value("storage").toString(), QStringLiteral("memory_only"));
    QVERIFY(sessions.observing());
    QVERIFY(sessions._telemetry.samples().isEmpty());
    QCOMPARE(sessions.latestReportSession().value("report").toMap().value("flightId").toString(), first);
    observedHeartbeat(vehicle, true);
    observedLandedState(vehicle, MAV_LANDED_STATE_IN_AIR);
    observedLandedState(vehicle, MAV_LANDED_STATE_ON_GROUND);
    observedHeartbeat(vehicle, false);
    QTRY_COMPARE_WITH_TIMEOUT(sessions.currentSession().value("storage").toString(), QStringLiteral("saved"), 5000);
    const QString secondPath = sessions.currentSession().value("recordPath").toString();
    QVERIFY(firstPath != secondPath);
    QCOMPARE(sessions.latestReportSession().value("report").toMap().value("flightId").toString(), second);
    for (const QString &path : {firstPath, secondPath}) {
        const QJsonObject record = readRecording(path);
        const QString id = record.value("flightId").toString();
        QCOMPARE(id, path == firstPath ? first : second);
        QCOMPARE(record.value("samples").toArray().size(), 4);
        for (const QJsonValue &sample : record.value("samples").toArray()) QCOMPARE(sample.toObject().value("flightId").toString(), id);
    }
}

void FlightSessionServiceTest::_flightRecordInterruptedSave()
{
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    FlightSessionService sessions;
    const QVariantMap request = observationRequest();
    const QString id = sessions.beginSession(&vehicle, request, {}, {}, {});
    sessions.updateStartup(request.value("requestId").toString(), "started", "test", true);
    observedHeartbeat(vehicle, true);
    observedLandedState(vehicle, MAV_LANDED_STATE_IN_AIR);
    sessions._interrupt(QStringLiteral("test: connection lost"), true);
    QVERIFY(sessions.observing());
    QCOMPARE(sessions.currentSession().value("storage").toString(), QStringLiteral("memory_only"));
    sessions.endObservation(id);
    QTRY_COMPARE_WITH_TIMEOUT(sessions.currentSession().value("storage").toString(), QStringLiteral("saved"), 5000);
    const QJsonObject session = readRecording(sessions.currentSession().value("recordPath").toString()).value("session").toObject();
    QCOMPARE(session.value("outcome").toString(), QStringLiteral("unknown"));
    QCOMPARE(session.value("state").toString(), QStringLiteral("observation_interrupted"));
    QVERIFY(!session.contains("endedAtUtc"));
    QVERIFY(session.value("hadObservationGap").toBool());
    const QJsonObject report = readRecording(sessions.currentSession().value("recordPath").toString()).value("report").toObject();
    QCOMPARE(report.value("status").toString(), QStringLiteral("partial"));
    QVERIFY(!report.value("landingConfirmed").toBool());
    QVERIFY(report.value("metrics").toObject().value("flightDuration").toObject().value("value").isNull());
}

void FlightSessionServiceTest::_flightReportPanelPersistenceAndLayout()
{
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    FlightSessionService sessions;
    sessions._landedStableMs = 0;
    QQmlEngine engine;
    engine.addImportPath(QStringLiteral("qrc:/qml"));
    QSignalSpy warnings(&engine, &QQmlEngine::warnings);
    QQmlComponent component(&engine, QUrl(QStringLiteral("qrc:/qml/QGroundControl/AnalyzeView/AIFlightReportPanel.qml")));
    QVERIFY2(component.isReady(), qPrintable(component.errorString()));
    const QVariantMap properties{{QStringLiteral("sessionService"), QVariant::fromValue<QObject*>(&sessions)}};
    QScopedPointer<QObject> initial(component.createWithInitialProperties(properties));
    QVERIFY2(initial, qPrintable(component.errorString()));
    QVERIFY(!initial->property("visible").toBool());
    for (const QString &scenario : {QStringLiteral("landed"), QStringLiteral("available"), QStringLiteral("interrupted"), QStringLiteral("unsaved")}) {
        const QVariantMap request = observationRequest();
        const QString id = sessions.beginSession(&vehicle, request, {}, {}, {});
        QVERIFY(!id.isEmpty());
        sessions.updateStartup(request.value("requestId").toString(), "started", QStringLiteral("启动已确认；关闭页面不影响记录。"), true);
        mavlink_message_t message{};
        mavlink_battery_status_t battery{};
        battery.id = 3;
        battery.battery_remaining = 80;
        battery.current_battery = 100;
        battery.temperature = INT16_MAX;
        std::fill(std::begin(battery.voltages), std::end(battery.voltages), UINT16_MAX);
        battery.voltages[0] = 16000;
        mavlink_msg_battery_status_encode(vehicle.id(), vehicle.defaultComponentId(), &message, &battery);
        emit vehicle.mavlinkMessageReceived(message);
        if (scenario == "available") {
            mavlink_global_position_int_t position{};
            position.lat = 473970000;
            position.lon = 85455000;
            mavlink_msg_global_position_int_encode(vehicle.id(), vehicle.defaultComponentId(), &message, &position);
            emit vehicle.mavlinkMessageReceived(message);
            mavlink_attitude_t attitude{};
            mavlink_msg_attitude_encode(vehicle.id(), vehicle.defaultComponentId(), &message, &attitude);
            emit vehicle.mavlinkMessageReceived(message);
            mavlink_gps_raw_int_t gps{};
            gps.fix_type = GPS_FIX_TYPE_3D_FIX;
            mavlink_msg_gps_raw_int_encode(vehicle.id(), vehicle.defaultComponentId(), &message, &gps);
            emit vehicle.mavlinkMessageReceived(message);
        }
        observedHeartbeat(vehicle, true);
        observedLandedState(vehicle, MAV_LANDED_STATE_IN_AIR);
        QTest::qWait(10);
        battery.battery_remaining = 75;
        battery.voltages[0] = 15000;
        mavlink_msg_battery_status_encode(vehicle.id(), vehicle.defaultComponentId(), &message, &battery);
        emit vehicle.mavlinkMessageReceived(message);
        mavlink_statustext_t text{};
        text.severity = MAV_SEVERITY_WARNING;
        const QByteArray raw = QStringLiteral("模拟告警 <b>原文</b>").toUtf8();
        std::copy(raw.cbegin(), raw.cend(), text.text);
        mavlink_msg_statustext_encode(vehicle.id(), vehicle.defaultComponentId(), &message, &text);
        emit vehicle.mavlinkMessageReceived(message);
        if (scenario == "unsaved") {
            QFile blocker(QDir(_recordsDirectory.path()).filePath(QStringLiteral("report-blocker")));
            QVERIFY(blocker.open(QIODevice::WriteOnly));
            blocker.close();
            sessions._storageDirectory = blocker.fileName() + QStringLiteral("/records");
        }
        if (scenario == "interrupted") {
            sessions._interrupt(QStringLiteral("测试：状态观测中断"), true);
            sessions.endObservation(id);
        } else {
            observedLandedState(vehicle, MAV_LANDED_STATE_ON_GROUND);
            observedHeartbeat(vehicle, false);
        }
        QTRY_COMPARE_WITH_TIMEOUT(sessions.currentSession().value("storage").toString(),
            scenario == "unsaved" ? QStringLiteral("error") : QStringLiteral("saved"), 5000);
        QScopedPointer<QObject> panel(component.createWithInitialProperties(properties));
        QVERIFY2(panel, qPrintable(component.errorString()));
        QCOMPARE(panel->property("report").toMap().value("flightId").toString(), id);
        QCOMPARE(panel->property("report").toMap().value("dataQuality").toMap().value("state").toString(),
            scenario == "available" ? QStringLiteral("available") : QStringLiteral("partial"));
        if (scenario == "available") {
            QObject *quality = panel->findChild<QObject*>(QStringLiteral("flightReportQuality"));
            QVERIFY(quality);
            QCOMPARE(quality->property("text").toString(), QCoreApplication::translate("AIFlightReportPanel",
                "Data availability: usable; initial receipt waits are listed below."));
        }
        QObject *button = panel->findChild<QObject*>(QStringLiteral("viewFlightReportButton"));
        QVERIFY(button);
        QVERIFY(QMetaObject::invokeMethod(button, "clicked"));
        QVERIFY(panel->property("detailsExpanded").toBool());
        QQuickItem *visual = qobject_cast<QQuickItem*>(panel.data());
        QVERIFY(visual);
        QQuickWindow window;
        QGCPalette palette;
        window.setColor(palette.window());
        visual->setParentItem(window.contentItem());
        window.show();
        for (int width : {720, 420}) {
            visual->setWidth(width);
            QTest::qWait(80);
            visual->setHeight(visual->implicitHeight());
            window.resize(width, qCeil(visual->implicitHeight()));
            QTest::qWait(80);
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
                QVERIFY(screenshot.save(QDir(output).filePath(QStringLiteral("flight-report-%1-%2.png").arg(scenario).arg(width))));
            }
        }
        QScopedPointer<QObject> reopened(component.createWithInitialProperties(properties));
        QVERIFY(reopened);
        QCOMPARE(reopened->property("report").toMap().value("flightId").toString(), id);
        // Changing the active flight must not relabel the latest ended report.
        const QString next = sessions.beginSession(&vehicle, observationRequest(), {}, {}, {});
        QVERIFY(next != id && !next.isEmpty());
        QCOMPARE(reopened->property("report").toMap().value("flightId").toString(), id);
        sessions._finishUnknown(QStringLiteral("End test observation"));
        QTRY_VERIFY_WITH_TIMEOUT(sessions.currentSession().value("storage").toString() != "saving", 5000);
        sessions._storageDirectory.clear();
    }
    for (const QList<QVariant> &notification : warnings) {
        for (const QQmlError &error : notification.first().value<QList<QQmlError>>()) {
            QVERIFY2(!error.url().fileName().startsWith(QStringLiteral("AIFlightReportPanel")), qPrintable(error.toString()));
        }
    }
}
