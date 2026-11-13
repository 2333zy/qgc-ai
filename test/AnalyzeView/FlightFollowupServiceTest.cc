/**
 * @file FlightFollowupServiceTest.cc
 * @brief Verify M6 without a real aircraft, external model or flight-control command.
 * @author Codex
 * @date 2026-11-13
 * @ingroup AnalyzeViewTest
 */
#include "FlightFollowupServiceTest.h"

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QRegularExpression>
#include <QtCore/QTemporaryDir>
#include <QtCore/QUuid>
#include <QtGui/QImage>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QTcpSocket>
#include <QtQml/QQmlComponent>
#include <QtQml/QQmlEngine>
#include <QtQuick/QQuickItem>
#include <QtQuick/QQuickWindow>
#include <QtTest/QTest>
#include <algorithm>

#include "AIAssistantSettings.h"
#include "FlightFollowupService.h"
#include "FlightSessionService.h"
#include "FlightTaskService.h"
#include "QGCApplication.h"
#include "QGCPalette.h"
#include "SettingsManager.h"
#include "Vehicle.h"

namespace
{
// Local HTTP transport exercises the actual controller's no-tool request path.
class FollowupEndpoint
{
   public:
    explicit FollowupEndpoint(bool is_configured = true)
    {
        settings_ = SettingsManager::instance()->aiAssistantSettings();
        previous_url_ = settings_->endpointUrl()->rawValue();
        previous_model_ = settings_->modelName()->rawValue();
        previous_key_ = settings_->apiKey()->rawValue();
        const bool is_listening = server_.listen(QHostAddress::LocalHost);
        settings_->endpointUrl()->setRawValue(
            is_configured && is_listening
                ? QStringLiteral("http://127.0.0.1:%1/v1/chat/completions").arg(server_.serverPort())
                : QString());
        settings_->modelName()->setRawValue(is_configured ? "followup-test" : "");
        settings_->apiKey()->setRawValue(QString());
        QObject::connect(
            &server_, &QTcpServer::newConnection, &server_,
            [this]
            {
                while (server_.hasPendingConnections())
                {
                    QTcpSocket *socket = server_.nextPendingConnection();
                    if (!socket)
                    {
                        continue;
                    }
                    QObject::connect(
                        socket, &QTcpSocket::readyRead, &server_,
                        [this, socket]
                        {
                            if (socket->property("parsed").toBool())
                            {
                                return;
                            }
                            QByteArray buffer = socket->property("requestBuffer").toByteArray() + socket->readAll();
                            socket->setProperty("requestBuffer", buffer);
                            const qsizetype end = buffer.indexOf("\r\n\r\n");
                            const auto length = QRegularExpression("(?im)^Content-Length:\\s*(\\d+)")
                                                    .match(QString::fromLatin1(buffer.left(end)));
                            if (end < 0 || !length.hasMatch() || buffer.size() < end + 4 + length.captured(1).toInt())
                            {
                                return;
                            }
                            socket->setProperty("parsed", true);
                            requests.append(QJsonDocument::fromJson(buffer.mid(end + 4)).object());
                            if (should_hold)
                            {
                                held_socket = socket;
                            }
                            else
                            {
                                respond(socket);
                            }
                        });
                }
            });
    }

    ~FollowupEndpoint()
    {
        settings_->endpointUrl()->setRawValue(previous_url_);
        settings_->modelName()->setRawValue(previous_model_);
        settings_->apiKey()->setRawValue(previous_key_);
    }

    void respond(QTcpSocket *socket)
    {
        if (!socket || socket->state() == QAbstractSocket::UnconnectedState)
        {
            return;
        }
        const QByteArray body = QJsonDocument(QJsonObject{{"choices", QJsonArray{QJsonObject{{"message", response}}}}})
                                    .toJson(QJsonDocument::Compact);
        const QByteArray reply =
            "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n"
            "Content-Length: " +
            QByteArray::number(body.size()) + "\r\n\r\n" + body;
        if (socket->write(reply) != reply.size())
        {
            qWarning("Follow-up test server could not write its full response.");
        }
        socket->disconnectFromHost();
    }

    QList<QJsonObject> requests;
    QJsonObject response{{"content", "已观察到飞行事件；缺失数据仍未知。"}};
    bool should_hold = false;
    QPointer<QTcpSocket> held_socket;

   private:
    QTcpServer server_;
    AIAssistantSettings *settings_ = nullptr;
    QVariant previous_url_;
    QVariant previous_model_;
    QVariant previous_key_;
};

QString startSession(FlightSessionService &sessions, Vehicle &vehicle, const QStringList &topics = {"gps", "battery"})
{
    return sessions.beginSession(
        &vehicle, {{"requestId", QUuid::createUuid().toString(QUuid::WithoutBraces)}, {"monitoringTopics", topics}}, {},
        {}, {});
}

QVariantMap lastEvent(const FlightSessionService &sessions)
{
    const QVariantList events = sessions.currentSession().value("events").toList();
    return events.isEmpty() ? QVariantMap{} : events.last().toMap();
}
}  // namespace

void FlightFollowupServiceTest::sourceEventsPreserveUnknowns()
{
    FollowupEndpoint endpoint(false);
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    FlightSessionService sessions;
    FlightFollowupService followup(&sessions);
    followup.setAIEnabled(true);
    QVERIFY(!startSession(sessions, vehicle).isEmpty());
    mavlink_message_t message{};
    mavlink_battery_status_t battery{};
    for (quint16 &voltage : battery.voltages)
    {
        voltage = UINT16_MAX;
    }
    battery.battery_remaining = -1;
    battery.charge_state = MAV_BATTERY_CHARGE_STATE_LOW;
    mavlink_msg_battery_status_encode(vehicle.id(), vehicle.defaultComponentId(), &message, &battery);
    emit vehicle.mavlinkMessageReceived(message);
    QCOMPARE(lastEvent(sessions).value("type").toString(), QStringLiteral("battery_state"));
    const QVariantMap data = lastEvent(sessions).value("data").toMap();
    QVERIFY(!data.value("voltage").toMap().value("available").toBool());
    QVERIFY(!data.value("remaining").toMap().value("available").toBool());
    QCOMPARE(data.value("voltage").toMap().value("unit").toString(), QStringLiteral("V"));
    QCOMPARE(lastEvent(sessions).value("source").toString(), QStringLiteral("MAVLink.BATTERY_STATUS"));
    const qsizetype count = followup.current().value("events").toList().size();
    emit vehicle.mavlinkMessageReceived(message);
    QCOMPARE(followup.current().value("events").toList().size(), count);
    battery.charge_state = MAV_BATTERY_CHARGE_STATE_OK;
    battery.voltages[0] = 15600;
    battery.battery_remaining = 80;
    mavlink_msg_battery_status_encode(vehicle.id(), vehicle.defaultComponentId(), &message, &battery);
    emit vehicle.mavlinkMessageReceived(message);
    const QVariantMap known_battery = lastEvent(sessions).value("data").toMap();
    QVERIFY(known_battery.value("voltage").toMap().value("available").toBool());
    QCOMPARE(known_battery.value("voltage").toMap().value("value").toDouble(), 15.6);
    QCOMPARE(known_battery.value("remaining").toMap().value("value").toInt(), 80);
    const qsizetype battery_count = followup.current().value("events").toList().size();
    mavlink_gps_raw_int_t gps{};
    gps.fix_type = GPS_FIX_TYPE_NO_FIX;
    gps.satellites_visible = UINT8_MAX;
    mavlink_msg_gps_raw_int_encode(vehicle.id(), MAV_COMP_ID_CAMERA, &message, &gps);
    emit vehicle.mavlinkMessageReceived(message);
    QCOMPARE(followup.current().value("events").toList().size(), battery_count);
    mavlink_msg_gps_raw_int_encode(vehicle.id(), vehicle.defaultComponentId(), &message, &gps);
    emit vehicle.mavlinkMessageReceived(message);
    QCOMPARE(lastEvent(sessions).value("type").toString(), QStringLiteral("gps_fix"));
    QVERIFY(!lastEvent(sessions).value("data").toMap().value("satellitesVisible").toMap().value("available").toBool());
    mavlink_statustext_t alert{};
    alert.severity = MAV_SEVERITY_INFO;
    const QByteArray text("test warning chunk");
    std::copy(text.cbegin(), text.cend(), alert.text);
    mavlink_msg_statustext_encode(vehicle.id(), vehicle.defaultComponentId(), &message, &alert);
    emit vehicle.mavlinkMessageReceived(message);
    QCOMPARE(lastEvent(sessions).value("type").toString(), QStringLiteral("gps_fix"));
    alert.severity = MAV_SEVERITY_WARNING;
    alert.id = 12;
    alert.chunk_seq = 1;
    mavlink_msg_statustext_encode(vehicle.id(), vehicle.defaultComponentId(), &message, &alert);
    emit vehicle.mavlinkMessageReceived(message);
    QCOMPARE(lastEvent(sessions).value("type").toString(), QStringLiteral("flight_alert"));
    QCOMPARE(lastEvent(sessions).value("data").toMap().value("chunkSequence").toInt(), 1);
    QVERIFY(lastEvent(sessions).value("data").toMap().value("isFragment").toBool());
    QVERIFY(!lastEvent(sessions).value("atUtc").toString().isEmpty());
    alert.id = 0;
    alert.chunk_seq = 0;
    mavlink_msg_statustext_encode(vehicle.id(), vehicle.defaultComponentId(), &message, &alert);
    emit vehicle.mavlinkMessageReceived(message);
    const qsizetype first_warning_count = followup.current().value("events").toList().size();
    // Two warnings may have identical severity/IDs but different payload text.
    alert.text[0] = 'X';
    mavlink_msg_statustext_encode(vehicle.id(), vehicle.defaultComponentId(), &message, &alert);
    emit vehicle.mavlinkMessageReceived(message);
    QCOMPARE(followup.current().value("events").toList().size(), first_warning_count + 1);
    emit vehicle.mavlinkMessageReceived(message);
    QCOMPARE(followup.current().value("events").toList().size(), first_warning_count + 1);
    QCOMPARE(endpoint.requests.size(), 0);
}

void FlightFollowupServiceTest::unavailableModelAndBounds()
{
    FollowupEndpoint endpoint(false);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    FlightSessionService sessions;
    sessions._storageDirectory = directory.path();
    FlightFollowupService followup(&sessions);
    followup.setAIEnabled(true);
    const QString id = startSession(sessions, vehicle, {"route"});
    QVERIFY(!id.isEmpty());
    sessions._event("gps_fix", "GPS changed", {{"fixType", 0}});
    QVERIFY(followup.current().value("events").toList().isEmpty());
    constexpr int EVENT_COUNT = 1050;
    for (int index = 0; index < EVENT_COUNT; ++index)
    {
        sessions._event("mission_progress", "item", {{"sequence", index}});
    }
    QCOMPARE(followup.current().value("events").toList().size(), FlightFollowupService::MAX_LOCAL_EVENTS);
    QCOMPARE(followup.pending_.size(), FlightFollowupService::MAX_PENDING_EVENTS);
    QCOMPARE(followup.current().value("aiState").toString(), QStringLiteral("unconfigured"));
    QVERIFY(sessions.currentSession().value("eventsTruncated").toBool());
    sessions._finishUnknown("test observation ended");
    QCOMPARE(followup.current().value("aiState").toString(), QStringLiteral("ended"));
    QTRY_COMPARE_WITH_TIMEOUT(sessions.currentSession().value("storage").toString(), QStringLiteral("saved"), 5000);
    QFile file(sessions.currentSession().value("recordPath").toString());
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QJsonObject record = QJsonDocument::fromJson(file.readAll()).object();
    const QJsonObject saved = record.value("session").toObject().value("followup").toObject();
    QCOMPARE(saved.value("flightId").toString(), id);
    QCOMPARE(saved.value("aiState").toString(), QStringLiteral("ended"));
    QCOMPARE(saved.value("events").toArray().last().toObject().value("type").toString(),
             QStringLiteral("observation_ended"));
    QCOMPARE(saved, record.value("report").toObject().value("followup").toObject());
    QCOMPARE(endpoint.requests.size(), 0);
}

void FlightFollowupServiceTest::evidenceOnlyAndThrottling()
{
    FollowupEndpoint endpoint;
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    FlightSessionService sessions;
    FlightFollowupService followup(&sessions);
    followup.setAIEnabled(true);
    const QString id = startSession(sessions, vehicle);
    sessions._event("takeoff", "Actual takeoff");
    QTRY_COMPARE_WITH_TIMEOUT(followup.current().value("explanations").toList().size(), 1, 5000);
    QCOMPARE(endpoint.requests.size(), 1);
    const QJsonObject request = endpoint.requests.first();
    QVERIFY(!request.contains("tools"));
    const QString evidence = request.value("messages").toArray().last().toObject().value("content").toString();
    QVERIFY(evidence.contains(id));
    QVERIFY(evidence.contains(lastEvent(sessions).value("eventId").toString()));
    QVERIFY(evidence.contains("QGC reception times"));
    sessions._event("mission_progress", "item", {{"sequence", 2}});
    QTest::qWait(50);
    QCOMPARE(endpoint.requests.size(), 1);
    followup.last_request_ms_ -= FlightFollowupService::REQUEST_INTERVAL_MS;
    followup.drain();
    QTRY_COMPARE_WITH_TIMEOUT(followup.current().value("explanations").toList().size(), 2, 5000);
    followup.setAIEnabled(false);
    sessions._event("mission_progress", "item", {{"sequence", 3}});
    QCOMPARE(followup.current().value("aiState").toString(), QStringLiteral("paused"));
    QCOMPARE(endpoint.requests.size(), 2);
    followup.setAIEnabled(true);
    followup.request_count_ = FlightFollowupService::MAX_REQUESTS;
    sessions._event("mission_progress", "item", {{"sequence", 4}});
    QCOMPARE(followup.current().value("aiState").toString(), QStringLiteral("limit_reached"));
    QCOMPARE(endpoint.requests.size(), 2);
}

void FlightFollowupServiceTest::modelToolsAreRejected()
{
    FollowupEndpoint endpoint;
    endpoint.response = {
        {"tool_calls", QJsonArray{QJsonObject{{"id", "unauthorized"},
                                              {"type", "function"},
                                              {"function", QJsonObject{{"name", "set_flight_monitoring"},
                                                                       {"arguments", "{\"topics\":[]}"}}}}}}};
    const QStringList topics = qgcApp()->flightTaskService()->monitoringTopics();
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    FlightSessionService sessions;
    FlightFollowupService followup(&sessions);
    followup.setAIEnabled(true);
    QVERIFY(!startSession(sessions, vehicle).isEmpty());
    sessions._event("takeoff", "Actual takeoff");
    QTRY_COMPARE_WITH_TIMEOUT(followup.current().value("aiState").toString(), QStringLiteral("error"), 5000);
    QCOMPARE(qgcApp()->flightTaskService()->monitoringTopics(), topics);
    QVERIFY(followup.current().value("explanations").toList().isEmpty());
    QCOMPARE(endpoint.requests.size(), 1);
}

void FlightFollowupServiceTest::endedFlightRejectsLateAnswers()
{
    FollowupEndpoint endpoint;
    endpoint.should_hold = true;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    FlightSessionService sessions;
    sessions._storageDirectory = directory.path();
    FlightFollowupService followup(&sessions);
    followup.setAIEnabled(true);
    const QString first_id = startSession(sessions, vehicle);
    sessions._event("takeoff", "Actual takeoff");
    QTRY_COMPARE_WITH_TIMEOUT(endpoint.requests.size(), 1, 5000);
    sessions._finishUnknown("Interrupted; not a landing confirmation");
    QCOMPARE(followup.current().value("aiState").toString(), QStringLiteral("ended"));
    QVERIFY(!followup.current().contains("error"));
    const QString next_id = startSession(sessions, vehicle, {});
    QVERIFY(!next_id.isEmpty() && next_id != first_id);
    endpoint.respond(endpoint.held_socket);
    followup.finishAnswer("Late answer for old flight");
    QTest::qWait(100);
    QCOMPARE(followup.current().value("flightId").toString(), next_id);
    QVERIFY(followup.current().value("explanations").toList().isEmpty());
    QVERIFY(followup.current().value("monitoringTopics").toStringList().isEmpty());
}

void FlightFollowupServiceTest::panelLayout()
{
    QGCPalette::setGlobalTheme(QGCPalette::Light);
    FollowupEndpoint endpoint(false);
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    FlightSessionService sessions;
    FlightFollowupService followup(&sessions);
    followup.setAIEnabled(true);
    QVERIFY(!startSession(sessions, vehicle).isEmpty());
    sessions._event("flight_alert", "<b>飞控原文不应按 HTML 解释</b>", {{"severity", 4}});
    QQmlEngine engine;
    engine.addImportPath(QStringLiteral("qrc:/qml"));
    QQmlComponent component(&engine, QUrl("qrc:/qml/QGroundControl/AnalyzeView/AIFlightFollowupPanel.qml"));
    QTRY_VERIFY_WITH_TIMEOUT(!component.isLoading(), 5000);
    QVERIFY2(component.isReady(), qPrintable(component.errorString()));
    QQuickWindow window;
    window.setHeight(1200);
    window.show();
    for (const int width : {360, 640})
    {
        window.setWidth(width);
        QScopedPointer<QObject> object(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *item = qobject_cast<QQuickItem *>(object.data());
        QVERIFY(item);
        item->setParentItem(window.contentItem());
        QVERIFY(item->setProperty("followupService", QVariant::fromValue(&followup)));
        item->setWidth(width);
        connect(item, &QQuickItem::implicitHeightChanged, item, [item] { item->setHeight(item->implicitHeight()); });
        item->setHeight(item->implicitHeight());
        QTRY_VERIFY(item->height() > 150 && item->height() <= window.height());
        auto *content = item->findChild<QQuickItem *>("followupContent");
        QVERIFY(content);
        QTRY_VERIFY(content->height() > 0 && content->y() + content->height() <= item->height());
        auto *label = item->findChild<QQuickItem *>("followupLatestEvent");
        QVERIFY(label && label->isVisible());
        QCOMPARE(label->property("textFormat").toInt(), static_cast<int>(Qt::PlainText));
        QVERIFY(label->width() < width);
        const QString output = qEnvironmentVariable("QGC_UNITTEST_OUTPUT");
        if (!output.isEmpty())
        {
            QTest::qWait(50);
            QVERIFY(
                window.grabWindow().save(QDir(output).filePath(QStringLiteral("flight-followup-%1.png").arg(width))));
        }
    }
}
