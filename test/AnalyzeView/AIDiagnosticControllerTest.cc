/****************************************************************************
 *
 * (c) 2009-2024 QGROUNDCONTROL PROJECT <http://www.qgroundcontrol.org>
 *
 * QGroundControl is licensed according to the terms in the file
 * COPYING.md in the root of the source code directory.
 *
 ****************************************************************************/

/**
 * @file AIDiagnosticControllerTest.cc
 * @brief Verify structured model tools against local endpoints and MockLink aircraft.
 * @author lvguofei; Codex (M1 updates)
 * @date 2026-08-11
 * @ingroup AnalyzeViewTest
 */
#include "AIDiagnosticControllerTest.h"

#include <QtCore/QJsonDocument>
#include <QtCore/QRegularExpression>
#include <QtCore/QScopeGuard>
#include <QtCore/QSet>
#include <QtCore/QSettings>
#include <QtNetwork/QHostAddress>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QTcpSocket>
#include <QtQml/QQmlComponent>
#include <QtQml/QQmlEngine>
#include <QtTest/QSignalSpy>
#include <QtTest/QTest>

#include "AIAssistantSettings.h"
#include "AIDiagnosticContextBuilder.h"
#include "AIDiagnosticController.h"
#include "AIProviderPreset.h"
#include "FlightTaskService.h"
#include "HealthAndArmingCheckReport.h"
#include "MissionDraftTools.h"
#include "MissionManager.h"
#include "MissionPlanningService.h"
#include "PX4DiagnosticEvidence.h"
#include "PX4DiagnosticProvider.h"
#include "ParameterManager.h"
#include "PreflightTestHelpers.h"
#include "QGCApplication.h"
#include "QGCMAVLink.h"
#include "SettingsManager.h"
#include "Vehicle.h"
#include "VehicleBatteryFactGroup.h"
#include "VehicleLinkManager.h"

namespace {

QJsonObject completion(const QJsonObject &message)
{
    return QJsonObject{{QStringLiteral("choices"), QJsonArray{QJsonObject{{QStringLiteral("message"), message}}}}};
}

// Exercise the real HTTP/tool protocol without an external model or credentials.
// QGC's unittest application uses its own settings profile; always restore it.
class LocalAIEndpoint
{
public:
    explicit LocalAIEndpoint(const QList<QJsonObject> &replies) : _replies(replies)
    {
        if (!_server.listen(QHostAddress::LocalHost)) return;
        _settings = SettingsManager::instance()->aiAssistantSettings();
        _oldEndpoint = _settings->endpointUrl()->rawValue();
        _oldModel = _settings->modelName()->rawValue();
        _oldKey = _settings->apiKey()->rawValue();
        _settings->endpointUrl()->setRawValue(QStringLiteral("http://127.0.0.1:%1/v1/chat/completions").arg(_server.serverPort()));
        _settings->modelName()->setRawValue(QStringLiteral("local-test-model"));
        _settings->apiKey()->setRawValue(QString());
        QObject::connect(&_server, &QTcpServer::newConnection, &_server, [this] {
            while (_server.hasPendingConnections()) {
                QTcpSocket *socket = _server.nextPendingConnection();
                auto readRequest = [this, socket] {
                    QByteArray &buffer = _buffers[socket];
                    buffer.append(socket->readAll());
                    const qsizetype headerEnd = buffer.indexOf(QByteArrayLiteral("\r\n\r\n"));
                    if (headerEnd < 0) return;
                    const QString headers = QString::fromLatin1(buffer.left(headerEnd));
                    const QRegularExpressionMatch length = QRegularExpression(QStringLiteral("(?im)^Content-Length:\\s*(\\d+)")).match(headers);
                    if (!length.hasMatch()) return;
                    const int bodyLength = length.captured(1).toInt();
                    if (buffer.size() < headerEnd + 4 + bodyLength) return;
                    const QJsonObject request = QJsonDocument::fromJson(buffer.mid(headerEnd + 4, bodyLength)).object();
                    const int replyIndex = requests.size();
                    requests.append(request);
                    const QJsonObject reply = replyIndex < _replies.size() ? _replies.at(replyIndex)
                        : completion(QJsonObject{{QStringLiteral("content"), QStringLiteral("Unexpected extra request")}});
                    const QByteArray body = QJsonDocument(reply).toJson(QJsonDocument::Compact);
                    socket->write(QByteArrayLiteral("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: ")
                        + QByteArray::number(body.size()) + QByteArrayLiteral("\r\n\r\n") + body);
                    socket->disconnectFromHost();
                    _buffers.remove(socket);
                };
                QObject::connect(socket, &QTcpSocket::readyRead, &_server, readRequest);
                if (socket->bytesAvailable()) readRequest();
            }
        });
    }

    ~LocalAIEndpoint()
    {
        _server.close();
        if (_settings) {
            _settings->endpointUrl()->setRawValue(_oldEndpoint);
            _settings->modelName()->setRawValue(_oldModel);
            _settings->apiKey()->setRawValue(_oldKey);
        }
    }

    bool isListening() const { return _server.isListening(); }
    QList<QJsonObject> requests;

private:
    QTcpServer _server;
    QList<QJsonObject> _replies;
    QMap<QTcpSocket*, QByteArray> _buffers;
    AIAssistantSettings *_settings = nullptr;
    QVariant _oldEndpoint;
    QVariant _oldModel;
    QVariant _oldKey;
};

QJsonObject toolCall(const QString &name, const QJsonObject &arguments = QJsonObject(), const QString &id = QStringLiteral("call_1"))
{
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("type"), QStringLiteral("function")},
        {QStringLiteral("function"), QJsonObject{
            {QStringLiteral("name"), name},
            {QStringLiteral("arguments"), QString::fromUtf8(QJsonDocument(arguments).toJson(QJsonDocument::Compact))}
        }}
    };
}

QJsonObject draftRequest()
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

QJsonObject draftEdit(const MissionPlanningService &service, const QJsonObject &changes)
{
    const QVariantMap draft = service.draft();
    return {{"draft_id", draft.value("draftId").toString()},
            {"expected_revision", draft.value("revision").toInt()},
            {"changes", changes}};
}

void clearDraft(MissionPlanningService *service)
{
    if (!service)
    {
        return;
    }
    const QVariantMap draft = service->draft();
    if (!draft.isEmpty())
    {
        const QVariantMap result =
            service->cancelDraft(draft.value("draftId").toString(), draft.value("revision").toInt());
        QVERIFY(result.value("ok").toBool());
    }
}

QList<QJsonObject> draftRound(AIDiagnosticController &controller, const QString &question, const QString &tool,
                              const QJsonObject &arguments)
{
    LocalAIEndpoint endpoint({completion(QJsonObject{{"tool_calls", QJsonArray{toolCall(tool, arguments)}}}),
                              completion(QJsonObject{{"content", "请在地图核对本地草稿，应用、上传仍需人工操作。"}})});
    if (!endpoint.isListening())
    {
        return {};
    }
    QSignalSpy answers(&controller, &AIDiagnosticController::answerReady);
    QSignalSpy failures(&controller, &AIDiagnosticController::requestFailed);
    controller.ask(question);
    if (answers.isEmpty() && !answers.wait(5000))
    {
        return {};
    }
    return failures.isEmpty() ? endpoint.requests : QList<QJsonObject>{};
}

QJsonObject lastToolOutcome(const QJsonObject &request)
{
    const QJsonArray messages = request.value("messages").toArray();
    if (messages.isEmpty())
    {
        return {};
    }
    return QJsonDocument::fromJson(messages.last().toObject().value("content").toString().toUtf8()).object();
}

QJsonObject externalVision(const QJsonObject &evidence)
{
    return evidence.value(QStringLiteral("externalVision")).toObject();
}

}

QJsonObject AIDiagnosticControllerTest::_immediateToolResult(AIDiagnosticController &controller, const QString &name, const QJsonObject &arguments)
{
    AIDiagnosticController::PendingConsoleToolCommand command;
    QJsonObject result;
    if (!controller._buildAIToolCommand(toolCall(name, arguments), &command, &result)) {
        return result;
    }
    return controller._executeImmediateToolCommand(command);
}

void AIDiagnosticControllerTest::_flightLogEvidenceHasNoLiveVehicleTools_test()
{
    LocalAIEndpoint endpoint({completion(QJsonObject{{"content", "离线日志报告"}})});
    QVERIFY(endpoint.isListening());
    AIDiagnosticController controller;
    QSignalSpy answers(&controller, &AIDiagnosticController::answerReady);
    QSignalSpy failures(&controller, &AIDiagnosticController::requestFailed);
    const QJsonObject evidence{{"format", "qgc-ulog-analysis"}, {"schemaVersion", 1},
        {"flightId", "history-001"}, {"metrics", QJsonObject{{"testVoltage", 15.5}}}};
    controller.analyzeFlightLog(evidence);
    QTRY_COMPARE_WITH_TIMEOUT(answers.count(), 1, 5000);
    QVERIFY(failures.isEmpty());
    QCOMPARE(endpoint.requests.size(), 1);
    const QJsonObject request = endpoint.requests.first();
    QVERIFY(!request.contains("tools"));
    QVERIFY(!request.contains("tool_choice"));
    const QJsonArray messages = request.value("messages").toArray();
    QCOMPARE(messages.size(), 2);
    QVERIFY(messages.last().toObject().value("content").toString().contains("history-001"));
    QVERIFY(messages.last().toObject().value("content").toString().contains("15.5"));
    QVERIFY(!controller._requestVehicle);
    QCOMPARE(controller._remainingToolRounds, 0);
}

void AIDiagnosticControllerTest::_toolArgumentValidation_test()
{
    AIDiagnosticController controller;
    AIDiagnosticController::PendingConsoleToolCommand command;
    QJsonObject result;
    for (const QString &text : {QStringLiteral("{bad"), QStringLiteral("[]"), QStringLiteral("null"), QString()}) {
        QJsonObject call = toolCall(QStringLiteral("get_vehicle_status"));
        QJsonObject function = call.value(QStringLiteral("function")).toObject();
        function.insert(QStringLiteral("arguments"), text);
        call.insert(QStringLiteral("function"), function);
        QVERIFY(!controller._buildAIToolCommand(call, &command, &result));
        QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("invalid_arguments"));
    }
    const QList<QJsonObject> invalidArguments{
        QJsonObject{{QStringLiteral("topic"), 1}},
        QJsonObject{{QStringLiteral("topic"), QStringLiteral("invented")}},
        QJsonObject{{QStringLiteral("topic"), QJsonValue::Null}},
        QJsonObject{{QStringLiteral("command"), QStringLiteral("reboot")}}
    };
    for (const QJsonObject &arguments : invalidArguments) {
        QVERIFY(!controller._buildAIToolCommand(toolCall(QStringLiteral("get_vehicle_status"), arguments), &command, &result));
        QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("invalid_arguments"));
    }
    QVERIFY(!controller._buildAIToolCommand(toolCall(QStringLiteral("get_parameter")), &command, &result));
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("invalid_arguments"));
    QVERIFY(!controller._buildAIToolCommand(toolCall(QStringLiteral("execute_shell")), &command, &result));
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("rejected"));
    QVERIFY(controller._buildAIToolCommand(toolCall(QStringLiteral("get_vehicle_status")), &command, &result));
}

void AIDiagnosticControllerTest::_offlineDraftConversation()
{
    MissionPlanningService *service = qgcApp()->missionPlanningService();
    QVERIFY(service);
    const auto cleanup = qScopeGuard(
        [service]
        {
            const QVariantMap draft = service->draft();
            if (!draft.isEmpty())
            {
                service->cancelDraft(draft.value("draftId").toString(), draft.value("revision").toInt());
            }
        });
    const QJsonObject input{
        {"coordinate_frame", "WGS84"},
        {"altitude_reference", "relative_home"},
        {"origin", "explicit"},
        {"origin_coordinate",
         QJsonObject{{"latitude", 47.397742}, {"longitude", 8.545594}, {"altitude_amsl_m", 488.0}}},
        {"takeoff_altitude_m", 30.0},
        {"default_altitude_m", 30.0},
        {"mission_speed_m_s", 5.0},
        {"waypoints", QJsonArray{QJsonObject{{"name", "A"}, {"latitude", 47.3978}, {"longitude", 8.5461}}}},
        {"end_action", "return_to_launch"}};
    LocalAIEndpoint endpoint(
        {completion(QJsonObject{{"tool_calls", QJsonArray{toolCall("create_mission_draft", input)}}}),
         completion(QJsonObject{{"content", "本地草稿已生成，请查看地图。"}})});
    QVERIFY(endpoint.isListening());
    AIDiagnosticController controller;
    QSignalSpy answers(&controller, &AIDiagnosticController::answerReady);
    QSignalSpy failures(&controller, &AIDiagnosticController::requestFailed);
    const QVariantMap original_execution = qgcApp()->flightTaskService()->missionExecution();
    controller.ask(QStringLiteral("帮我规划航线，起飞高度30米，按提供的WGS84坐标生成草稿"));
    QTRY_COMPARE_WITH_TIMEOUT(answers.count(), 1, 5000);
    QVERIFY2(failures.isEmpty(), qPrintable(controller.errorText()));
    QVERIFY(service->hasDraft());
    QCOMPARE(endpoint.requests.size(), 2);
    const QJsonArray definitions = endpoint.requests.first().value("tools").toArray();
    QCOMPARE(definitions, MissionDraftTools::definitions());
    const QJsonArray messages = endpoint.requests.last().value("messages").toArray();
    QVERIFY(!messages.isEmpty());
    const QJsonObject outcome =
        QJsonDocument::fromJson(messages.last().toObject().value("content").toString().toUtf8()).object();
    QCOMPARE(outcome.value("status").toString(), QStringLiteral("ok"));
    QCOMPARE(outcome.value("data").toObject().value("draft").toObject(), QJsonObject::fromVariantMap(service->draft()));
    QVERIFY(!outcome.contains("vehicleId"));
    QCOMPARE(qgcApp()->flightTaskService()->missionExecution(), original_execution);
}

void AIDiagnosticControllerTest::_draftMultiTurnConversation()
{
    MissionPlanningService *service = qgcApp()->missionPlanningService();
    QVERIFY(service);
    clearDraft(service);
    const auto cleanup = qScopeGuard([service] { clearDraft(service); });
    AIDiagnosticController controller;
    QSignalSpy previews(service, &MissionPlanningService::previewRequested);
    const QList<QJsonObject> created =
        draftRound(controller, QStringLiteral("按这些WGS84坐标生成航线草稿"), "create_mission_draft", draftRequest());
    QCOMPARE(created.size(), 2);
    QCOMPARE(lastToolOutcome(created.last()).value("status").toString(), QStringLiteral("ok"));
    const QString id = service->draft().value("draftId").toString();
    const QJsonObject first = QJsonObject::fromVariantMap(service->draft());
    const QJsonObject higher{{"waypoint_updates", QJsonArray{QJsonObject{{"id", "wp-2"}, {"altitude_m", 40.0}}}}};
    const QList<QJsonObject> edited = draftRound(controller, QStringLiteral("把B点的高度改成相对Home 40米"),
                                                 "update_mission_draft", draftEdit(*service, higher));
    QCOMPARE(edited.size(), 2);
    QCOMPARE(lastToolOutcome(edited.last()).value("status").toString(), QStringLiteral("ok"));
    const QJsonArray second_messages = edited.first().value("messages").toArray();
    QVERIFY(!second_messages.isEmpty());
    const QString second_context = second_messages.last().toObject().value("content").toString();
    QVERIFY(second_context.contains(QString::fromUtf8(QJsonDocument(first).toJson(QJsonDocument::Compact))));
    const QJsonObject second = QJsonObject::fromVariantMap(service->draft());
    const QJsonObject changes{{"settings", QJsonObject{{"mission_speed_m_s", 3.0}}},
                              {"remove_waypoint_ids", QJsonArray{"wp-3"}}};
    const QList<QJsonObject> final = draftRound(controller, QStringLiteral("删除C点，任务速度改为3米每秒"),
                                                "update_mission_draft", draftEdit(*service, changes));
    QCOMPARE(final.size(), 2);
    const QJsonArray third_messages = final.first().value("messages").toArray();
    QVERIFY(third_messages.size() >= 6);
    QVERIFY(third_messages.last().toObject().value("content").toString().contains(
        QString::fromUtf8(QJsonDocument(second).toJson(QJsonDocument::Compact))));
    const QJsonObject actual = lastToolOutcome(final.last()).value("data").toObject().value("draft").toObject();
    QCOMPARE(actual, QJsonObject::fromVariantMap(service->draft()));
    QCOMPARE(actual.value("draftId").toString(), id);
    QCOMPARE(actual.value("revision").toInt(), 3);
    const QJsonObject mission = actual.value("mission").toObject();
    const QJsonArray points = mission.value("waypoints").toArray();
    QCOMPARE(points.size(), 2);
    QCOMPARE(points.last().toObject().value("id").toString(), QStringLiteral("wp-2"));
    QCOMPARE(points.last().toObject().value("altitude_m").toDouble(), 40.0);
    QCOMPARE(mission.value("mission_speed_m_s").toDouble(), 3.0);
    QCOMPARE(previews.count(), 3);
}

void AIDiagnosticControllerTest::_draftConflictRecovery()
{
    MissionPlanningService *service = qgcApp()->missionPlanningService();
    QVERIFY(service);
    clearDraft(service);
    const auto cleanup = qScopeGuard([service] { clearDraft(service); });
    QVERIFY(service->createDraft(draftRequest().toVariantMap()).value("ok").toBool());
    const QJsonObject stale = draftEdit(*service, {{"settings", QJsonObject{{"mission_speed_m_s", 3.0}}}});
    QJsonObject intervening = draftRequest();
    intervening.insert("takeoff_altitude_m", 45.0);
    const QVariantMap original = service->draft();
    QVERIFY(service->replaceDraft(original.value("draftId").toString(), 1, intervening.toVariantMap())
                .value("ok")
                .toBool());
    const QJsonObject latest = draftEdit(*service, {{"settings", QJsonObject{{"mission_speed_m_s", 3.0}}}});
    LocalAIEndpoint endpoint(
        {completion(QJsonObject{{"tool_calls", QJsonArray{toolCall("update_mission_draft", stale)}}}),
         completion(QJsonObject{{"tool_calls", QJsonArray{toolCall("get_mission_draft", {}, "call_2")}}}),
         completion(QJsonObject{{"tool_calls", QJsonArray{toolCall("update_mission_draft", latest, "call_3")}}}),
         completion(QJsonObject{{"content", "已基于最新版本修改速度，起飞高度仍为45米。"}})});
    QVERIFY(endpoint.isListening());
    AIDiagnosticController controller;
    QSignalSpy answers(&controller, &AIDiagnosticController::answerReady);
    QSignalSpy failures(&controller, &AIDiagnosticController::requestFailed);
    controller.ask(QStringLiteral("把草稿速度改成3米每秒"));
    QTRY_COMPARE_WITH_TIMEOUT(answers.count(), 1, 5000);
    QVERIFY(failures.isEmpty());
    QCOMPARE(endpoint.requests.size(), 4);
    QCOMPARE(lastToolOutcome(endpoint.requests.at(1)).value("status").toString(), QStringLiteral("version_conflict"));
    QCOMPARE(lastToolOutcome(endpoint.requests.at(2))
                 .value("data")
                 .toObject()
                 .value("draft")
                 .toObject()
                 .value("revision")
                 .toInt(),
             2);
    QCOMPARE(lastToolOutcome(endpoint.requests.last()).value("status").toString(), QStringLiteral("ok"));
    const QVariantMap mission = service->draft().value("mission").toMap();
    QCOMPARE(mission.value("takeoff_altitude_m").toDouble(), 45.0);
    QCOMPARE(mission.value("mission_speed_m_s").toDouble(), 3.0);
    QCOMPARE(service->draft().value("revision").toInt(), 3);
}

void AIDiagnosticControllerTest::_planningToolsDoNotCommandAircraft()
{
    _connectMockLink();
    QVERIFY(_provideReadyMission());
    MissionPlanningService *service = qgcApp()->missionPlanningService();
    QVERIFY(service);
    clearDraft(service);
    const auto cleanup = qScopeGuard([service] { clearDraft(service); });
    MissionManager *manager = _vehicle->missionManager();
    QVERIFY(manager);
    QSignalSpy uploads(manager, &MissionManager::sendComplete);
    const qsizetype uploaded_items = manager->missionItems().size();
    const QVariantMap execution = qgcApp()->flightTaskService()->missionExecution();
    LocalAIEndpoint endpoint(
        {completion(QJsonObject{
             {"tool_calls",
              QJsonArray{toolCall("create_mission_draft", draftRequest()),
                         toolCall("prepare_mission_execution", {}, "call_2"), toolCall("upload_mission", {}, "call_3"),
                         toolCall("start_mission", {}, "call_4"), toolCall("apply_to_plan", {}, "call_5")}}}),
         completion(QJsonObject{{"content", "仅已生成本地草稿。"}})});
    QVERIFY(endpoint.isListening());
    AIDiagnosticController controller;
    QSignalSpy answers(&controller, &AIDiagnosticController::answerReady);
    controller.ask(QStringLiteral("帮我生成航线，起飞高度30米"));
    QTRY_COMPARE_WITH_TIMEOUT(answers.count(), 1, 5000);
    QVERIFY(service->hasDraft());
    QCOMPARE(endpoint.requests.size(), 2);
    const QJsonArray messages = endpoint.requests.last().value("messages").toArray();
    int results = 0;
    for (const QJsonValue &value : messages)
    {
        const QJsonObject message = value.toObject();
        if (message.value("role").toString() != "tool")
        {
            continue;
        }
        const QJsonObject result = QJsonDocument::fromJson(message.value("content").toString().toUtf8()).object();
        QCOMPARE(result.value("status").toString(), results++ == 0 ? QStringLiteral("ok") : QStringLiteral("rejected"));
    }
    QCOMPARE(results, 5);
    QCOMPARE(qgcApp()->flightTaskService()->missionExecution(), execution);
    QCOMPARE(uploads.count(), 0);
    QCOMPARE(manager->missionItems().size(), uploaded_items);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_DO_SET_MODE), 0);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_NAV_TAKEOFF), 0);
    QVERIFY(!_vehicle->armed());
}

void AIDiagnosticControllerTest::_modelFailurePreservesDraft()
{
    MissionPlanningService *service = qgcApp()->missionPlanningService();
    QVERIFY(service);
    clearDraft(service);
    const auto cleanup = qScopeGuard([service] { clearDraft(service); });
    LocalAIEndpoint endpoint(
        {completion(QJsonObject{{"tool_calls", QJsonArray{toolCall("create_mission_draft", draftRequest())}}}),
         QJsonObject{}});
    QVERIFY(endpoint.isListening());
    AIDiagnosticController controller;
    QSignalSpy failures(&controller, &AIDiagnosticController::requestFailed);
    QSignalSpy previews(service, &MissionPlanningService::previewRequested);
    controller.ask(QStringLiteral("按这些WGS84坐标绘制草稿"));
    QTRY_COMPARE_WITH_TIMEOUT(failures.count(), 1, 5000);
    QVERIFY(service->hasDraft());
    QCOMPARE(service->draft().value("revision").toInt(), 1);
    QCOMPARE(previews.count(), 1);
    QVERIFY(!controller.busy());
    const QVariantMap draft = service->draft();
    controller.clearConversation();
    QCOMPARE(service->draft(), draft);
}

void AIDiagnosticControllerTest::_vehicleStatusUnavailable_test()
{
    AIDiagnosticController controller;
    QJsonObject result = _immediateToolResult(controller, QStringLiteral("get_vehicle_status"));
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("unavailable"));
    QCOMPARE(result.value(QStringLiteral("schemaVersion")).toInt(), 1);
    QCOMPARE(result.value(QStringLiteral("timestampSemantics")).toString(), QStringLiteral("result_created"));
    QVERIFY(!result.value(QStringLiteral("data")).toObject().value(QStringLiteral("activeVehicle")).toBool());

    Vehicle vehicle(MAV_AUTOPILOT_ARDUPILOTMEGA, MAV_TYPE_QUADROTOR);
    controller._bindRequestVehicle(&vehicle);
    result = _immediateToolResult(controller, QStringLiteral("get_vehicle_status"));
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("unsupported"));
}

void AIDiagnosticControllerTest::_vehicleStatusTopic_test()
{
    AIDiagnosticController controller;
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    controller._bindRequestVehicle(&vehicle);
    mavlink_battery_status_t battery{};
    battery.id = 7;
    mavlink_message_t message{};
    mavlink_msg_battery_status_encode(1, MAV_COMP_ID_AUTOPILOT1, &message, &battery);
    VehicleBatteryFactGroup::handleMessageForFactGroupCreation(&vehicle, message);

    QJsonObject data = _immediateToolResult(controller, QStringLiteral("get_vehicle_status"),
        QJsonObject{{QStringLiteral("topic"), QStringLiteral("gps")}}).value(QStringLiteral("data")).toObject();
    const QJsonObject gpsGroups = data.value(QStringLiteral("factGroups")).toObject();
    QVERIFY(gpsGroups.contains(QStringLiteral("gps")));
    QVERIFY(!gpsGroups.contains(QStringLiteral("battery7")));
    QVERIFY(!data.contains(QStringLiteral("batteries")));
    QVERIFY(data.value(QStringLiteral("availableFactGroups")).toArray().contains(QStringLiteral("battery7")));

    data = _immediateToolResult(controller, QStringLiteral("get_vehicle_status"),
        QJsonObject{{QStringLiteral("topic"), QStringLiteral("battery")}}).value(QStringLiteral("data")).toObject();
    const QJsonObject batteryGroups = data.value(QStringLiteral("factGroups")).toObject();
    QVERIFY(batteryGroups.contains(QStringLiteral("battery7")));
    QVERIFY(!batteryGroups.contains(QStringLiteral("gps")));
    QCOMPARE(data.value(QStringLiteral("batteries")).toArray().size(), 1);
}

void AIDiagnosticControllerTest::_factGroupAvailability_test()
{
    AIDiagnosticController controller;
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    controller._bindRequestVehicle(&vehicle);
    QJsonObject result = _immediateToolResult(controller, QStringLiteral("get_fact_group"),
        QJsonObject{{QStringLiteral("group_name"), QStringLiteral("battery99")}});
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("unavailable"));
    QVERIFY(result.value(QStringLiteral("data")).toObject().value(QStringLiteral("availableGroups")).toArray().contains(QStringLiteral("gps")));
    result = _immediateToolResult(controller, QStringLiteral("get_fact_group"),
        QJsonObject{{QStringLiteral("group_name"), QStringLiteral("GPS")}});
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("unavailable"));
    const QJsonObject data = result.value(QStringLiteral("data")).toObject();
    QCOMPARE(data.value(QStringLiteral("groupName")).toString(), QStringLiteral("gps"));
    const QJsonObject lock = data.value(QStringLiteral("facts")).toObject().value(QStringLiteral("lock")).toObject();
    QCOMPARE(lock.value(QStringLiteral("freshness")).toObject().value(QStringLiteral("state")).toString(), QStringLiteral("missing"));
    for (const QJsonValue &age : {QJsonValue(0), QJsonValue(60001), QJsonValue(1.5), QJsonValue(QStringLiteral("5000"))}) {
        result = _immediateToolResult(controller, QStringLiteral("get_fact_group"),
            QJsonObject{{QStringLiteral("group_name"), QStringLiteral("gps")}, {QStringLiteral("max_age_ms"), age}});
        QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("invalid_arguments"));
    }
}

void AIDiagnosticControllerTest::_factGroupFreshness_test()
{
    AIDiagnosticController controller;
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    controller._bindRequestVehicle(&vehicle);
    FactGroup *gps = vehicle.getFactGroup(QStringLiteral("gps"));
    mavlink_gps_raw_int_t sample{};
    sample.fix_type = 3;
    sample.satellites_visible = 10;
    sample.eph = 100;
    sample.epv = 100;
    mavlink_message_t message{};
    mavlink_msg_gps_raw_int_encode(1, MAV_COMP_ID_AUTOPILOT1, &message, &sample);
    gps->handleMessage(&vehicle, message);
    QJsonObject result = _immediateToolResult(controller, QStringLiteral("get_fact_group"),
        QJsonObject{{QStringLiteral("group_name"), QStringLiteral("gps")}});
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("ok"));
    const QDateTime firstReceipt = gps->telemetryReceivedAt(QStringLiteral("lock"));
    QSignalSpy changed(gps->getFact(QStringLiteral("lock")), &Fact::rawValueChanged);
    QTest::qSleep(10);
    gps->handleMessage(&vehicle, message); // Identical payload is still new evidence.
    QVERIFY(gps->telemetryReceivedAt(QStringLiteral("lock")) > firstReceipt);
    QCOMPARE(changed.count(), 0);

    sample.eph = UINT16_MAX;
    mavlink_msg_gps_raw_int_encode(1, MAV_COMP_ID_AUTOPILOT1, &message, &sample);
    gps->handleMessage(&vehicle, message);
    result = _immediateToolResult(controller, QStringLiteral("get_fact_group"),
        QJsonObject{{QStringLiteral("group_name"), QStringLiteral("gps")}});
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("partial"));
    const QJsonObject hdop = result.value(QStringLiteral("data")).toObject().value(QStringLiteral("facts")).toObject().value(QStringLiteral("hdop")).toObject();
    QVERIFY(hdop.value(QStringLiteral("rawValue")).isNull());
    QVERIFY(!hdop.value(QStringLiteral("valueValid")).toBool());
    QTest::qSleep(10);
    result = _immediateToolResult(controller, QStringLiteral("get_fact_group"),
        QJsonObject{{QStringLiteral("group_name"), QStringLiteral("gps")}, {QStringLiteral("max_age_ms"), 1}});
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("stale"));
}

void AIDiagnosticControllerTest::_partialTelemetryDoesNotRefreshFields_test()
{
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    FactGroup *gps = vehicle.getFactGroup(QStringLiteral("gps"));
    mavlink_gps_raw_int_t sample{};
    sample.fix_type = 3;
    mavlink_message_t message{};
    mavlink_msg_gps_raw_int_encode(1, MAV_COMP_ID_AUTOPILOT1, &message, &sample);
    gps->handleMessage(&vehicle, message);
    const QDateTime lockReceipt = gps->telemetryReceivedAt(QStringLiteral("lock"));
    QTest::qSleep(10);
    mavlink_high_latency_t partial{};
    mavlink_msg_high_latency_encode(1, MAV_COMP_ID_AUTOPILOT1, &message, &partial);
    gps->handleMessage(&vehicle, message);
    QCOMPARE(gps->telemetryReceivedAt(QStringLiteral("lock")), lockReceipt);
    QVERIFY(gps->telemetryReceivedAt(QStringLiteral("lat")) > lockReceipt);
    const QJsonObject data = AIDiagnosticContextBuilder::factGroupToJson(gps, 1);
    const QJsonObject lock = data.value(QStringLiteral("facts")).toObject().value(QStringLiteral("lock")).toObject();
    QCOMPARE(lock.value(QStringLiteral("freshness")).toObject().value(QStringLiteral("state")).toString(), QStringLiteral("stale"));
}

void AIDiagnosticControllerTest::_parameterReadStates_test()
{
    AIDiagnosticController controller;
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    controller._bindRequestVehicle(&vehicle);
    ParameterManager *parameters = vehicle.parameterManager();
    QVERIFY(parameters->parametersReady());
    const QStringList names = parameters->parameterNames(vehicle.defaultComponentId());
    QVERIFY(!names.isEmpty());
    const QString name = names.first();
    QJsonObject result = _immediateToolResult(controller, QStringLiteral("get_parameter"),
        QJsonObject{{QStringLiteral("param_name"), name.toLower()}});
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("ok"));
    const QJsonObject data = result.value(QStringLiteral("data")).toObject();
    QCOMPARE(data.value(QStringLiteral("componentId")).toInt(), vehicle.defaultComponentId());
    QCOMPARE(data.value(QStringLiteral("rawValue")), QJsonValue::fromVariant(parameters->getParameter(vehicle.defaultComponentId(), name)->rawValue()));
    QVERIFY(data.contains(QStringLiteral("rawUnits")));
    QCOMPARE(data.value(QStringLiteral("freshness")).toObject().value(QStringLiteral("state")).toString(), QStringLiteral("unknown"));
    QVERIFY(!parameters->pendingWrites());
    result = _immediateToolResult(controller, QStringLiteral("get_parameter"),
        QJsonObject{{QStringLiteral("param_name"), QStringLiteral("MISSING_AI_PARAM")}});
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("unavailable"));
    QVERIFY(!result.value(QStringLiteral("data")).toObject().contains(QStringLiteral("rawValue")));
    result = _immediateToolResult(controller, QStringLiteral("get_parameter"),
        QJsonObject{{QStringLiteral("param_name"), name}, {QStringLiteral("component_id"), 0}});
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("invalid_arguments"));
    result = _immediateToolResult(controller, QStringLiteral("get_parameter"),
        QJsonObject{{QStringLiteral("param_name"), QStringLiteral("PARAM; reboot")}});
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("invalid_arguments"));
    result = _immediateToolResult(controller, QStringLiteral("get_parameter"),
        QJsonObject{{QStringLiteral("param_name"), name}, {QStringLiteral("component_id"), 255}});
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("unavailable"));
}

void AIDiagnosticControllerTest::_parameterSearchPagination_test()
{
    AIDiagnosticController controller;
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    controller._bindRequestVehicle(&vehicle);
    QStringList names = vehicle.parameterManager()->parameterNames(vehicle.defaultComponentId());
    names.sort(Qt::CaseInsensitive);
    QStringList expected;
    QString longest;
    for (const QString &name : names) {
        if (name.contains(QStringLiteral("A"), Qt::CaseInsensitive)) expected.append(name);
        if (name.size() > longest.size()) longest = name;
    }
    QVERIFY(expected.size() > 3);
    const QJsonObject arguments{{QStringLiteral("query"), QStringLiteral("a")}, {QStringLiteral("limit"), 2}, {QStringLiteral("offset"), 1}};
    QJsonObject result = _immediateToolResult(controller, QStringLiteral("search_parameters"), arguments);
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("ok"));
    QJsonObject data = result.value(QStringLiteral("data")).toObject();
    QCOMPARE(data.value(QStringLiteral("totalMatches")).toInt(), expected.size());
    QCOMPARE(data.value(QStringLiteral("nextOffset")).toInt(), 3);
    const QJsonArray matches = data.value(QStringLiteral("matches")).toArray();
    QCOMPARE(matches.size(), 2);
    QCOMPARE(matches.at(0).toObject().value(QStringLiteral("parameterName")).toString(), expected.at(1));
    QCOMPARE(matches.at(1).toObject().value(QStringLiteral("parameterName")).toString(), expected.at(2));
    QVERIFY(!matches.at(0).toObject().contains(QStringLiteral("longDescription")));

    result = _immediateToolResult(controller, QStringLiteral("search_parameters"),
        QJsonObject{{QStringLiteral("query"), longest}, {QStringLiteral("limit"), 1}});
    data = result.value(QStringLiteral("data")).toObject();
    QCOMPARE(data.value(QStringLiteral("totalMatches")).toInt(), 1);
    QVERIFY(!data.value(QStringLiteral("truncated")).toBool()); // Exactly limit is not truncation.
    QVERIFY(data.value(QStringLiteral("nextOffset")).isNull());
    result = _immediateToolResult(controller, QStringLiteral("search_parameters"),
        QJsonObject{{QStringLiteral("query"), longest}, {QStringLiteral("offset"), 1000}});
    data = result.value(QStringLiteral("data")).toObject();
    QVERIFY(data.value(QStringLiteral("matches")).toArray().isEmpty());
    QVERIFY(!data.value(QStringLiteral("hasMore")).toBool());
    result = _immediateToolResult(controller, QStringLiteral("search_parameters"),
        QJsonObject{{QStringLiteral("query"), QStringLiteral("NO_AI_PARAM_MATCH")}});
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("ok"));
    QCOMPARE(result.value(QStringLiteral("data")).toObject().value(QStringLiteral("totalMatches")).toInt(), 0);
    for (const QJsonObject &invalid : {
        QJsonObject{{QStringLiteral("query"), QStringLiteral("  ")}},
        QJsonObject{{QStringLiteral("query"), QStringLiteral("A")}, {QStringLiteral("limit"), 26}},
        QJsonObject{{QStringLiteral("query"), QStringLiteral("A")}, {QStringLiteral("offset"), -1}}}) {
        result = _immediateToolResult(controller, QStringLiteral("search_parameters"), invalid);
        QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("invalid_arguments"));
    }
}

void AIDiagnosticControllerTest::_healthReportUnknownPermissions_test()
{
    AIDiagnosticController controller;
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    controller._bindRequestVehicle(&vehicle);
    HealthAndArmingCheckReport *report = vehicle.healthAndArmingCheckReport();
    QVERIFY(!report->supported());
    QVERIFY(!report->canTakeoff()); // Unknown mode groups must not expose the internal true default.
    QJsonObject result = _immediateToolResult(controller, QStringLiteral("get_health_report"));
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("unavailable"));
    QJsonObject data = result.value(QStringLiteral("data")).toObject();
    QVERIFY(!data.value(QStringLiteral("available")).toBool());
    QVERIFY(data.value(QStringLiteral("canArm")).isNull());
    QVERIFY(data.value(QStringLiteral("canTakeoff")).isNull());
    QVERIFY(data.value(QStringLiteral("hasWarningsOrErrors")).isNull());
    // The initial model snapshot must use the same safe serialization.
    data = controller._buildVehicleSnapshot(&vehicle).value(QStringLiteral("healthAndArmingCheckReport")).toObject();
    QVERIFY(data.value(QStringLiteral("canTakeoff")).isNull());

    events::HealthAndArmingChecks::Results checks;
    report->update(MAV_COMP_ID_AUTOPILOT1, checks, 0);
    result = _immediateToolResult(controller, QStringLiteral("get_health_report"));
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("partial"));
    data = result.value(QStringLiteral("data")).toObject();
    QVERIFY(data.value(QStringLiteral("canArm")).isBool());
    QVERIFY(data.value(QStringLiteral("canTakeoff")).isNull());
    QVERIFY(data.value(QStringLiteral("canStartMission")).isNull());
    report->setModeGroups(0, 0);
    report->update(MAV_COMP_ID_AUTOPILOT1, checks, 0);
    result = _immediateToolResult(controller, QStringLiteral("get_health_report"));
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("ok"));
    data = result.value(QStringLiteral("data")).toObject();
    QVERIFY(data.value(QStringLiteral("canTakeoff")).isBool());
    QVERIFY(!data.value(QStringLiteral("canTakeoff")).toBool());
}

void AIDiagnosticControllerTest::_linkStatusUnknownFields_test()
{
    AIDiagnosticController controller;
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    controller._observeActiveVehicle(&vehicle);
    controller._bindRequestVehicle(&vehicle);
    QJsonObject result = _immediateToolResult(controller, QStringLiteral("get_link_status"));
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("unavailable"));
    QJsonObject data = result.value(QStringLiteral("data")).toObject();
    QVERIFY(!data.value(QStringLiteral("primaryLinkAvailable")).toBool());
    QVERIFY(data.value(QStringLiteral("mavlinkLossPercent")).isNull());
    QVERIFY(data.value(QStringLiteral("telemetryRRSSI")).isNull());
    QVERIFY(!data.value(QStringLiteral("radioStatusAvailable")).toBool());
    mavlink_radio_status_t radio{};
    mavlink_message_t message{};
    mavlink_msg_radio_status_encode(1, MAV_COMP_ID_AUTOPILOT1, &message, &radio);
    vehicle.mavlinkMessageReceived(message);
    data = controller._buildLinkStatusJson(&vehicle);
    QVERIFY(data.value(QStringLiteral("radioStatusAvailable")).toBool());
    QCOMPARE(data.value(QStringLiteral("radioStatusFreshness")).toObject().value(QStringLiteral("state")).toString(), QStringLiteral("fresh"));
    QVERIFY(data.value(QStringLiteral("telemetryRRSSI")).isDouble());
    controller._observeActiveVehicle(nullptr);
    data = controller._buildLinkStatusJson(&vehicle);
    QVERIFY(!data.value(QStringLiteral("radioStatusAvailable")).toBool());
    QVERIFY(data.value(QStringLiteral("telemetryRRSSI")).isNull());
}

void AIDiagnosticControllerTest::_linkStatusConnectedAndLost_test()
{
    _connectMockLink();
    QVERIFY(_vehicle);
    AIDiagnosticController controller;
    controller._bindRequestVehicle(_vehicle);
    QTRY_VERIFY_WITH_TIMEOUT(controller._lastVehicleMessageAge.isValid(), 3000);
    QJsonObject result = _immediateToolResult(controller, QStringLiteral("get_link_status"));
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("ok"));
    QJsonObject data = result.value(QStringLiteral("data")).toObject();
    QVERIFY(data.value(QStringLiteral("primaryLinkConnected")).toBool());
    QVERIFY(!data.value(QStringLiteral("linkNames")).toArray().isEmpty());
    QCOMPARE(data.value(QStringLiteral("lossPercentKind")).toString(), QStringLiteral("smoothed_cumulative_channel_loss"));
    QVERIFY(data.value(QStringLiteral("measurementWindowMs")).isNull());
    _mockLink->setCommLost(true);
    QTRY_VERIFY_WITH_TIMEOUT(_vehicle->vehicleLinkManager()->communicationLost(), 7000);
    result = _immediateToolResult(controller, QStringLiteral("get_link_status"));
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("stale"));
}

void AIDiagnosticControllerTest::_sensorConsoleCaptureStates_test()
{
    AIDiagnosticController controller;
    const auto command = controller._makeSensorStatusToolCommand(QStringLiteral("gps_call"), QStringLiteral("gps"));
    const QList<QPair<QString, QString>> cases{
        {QString(), QStringLiteral("timeout")},
        {QStringLiteral("nsh> listener sensor_gps 1\nnsh>"), QStringLiteral("timeout")},
        {QStringLiteral("TOPIC: sensor_gps\n"), QStringLiteral("partial")},
        {QStringLiteral("TOPIC: sensor_accel\n timestamp: 123\n"), QStringLiteral("partial")},
        {QStringLiteral("listener: topic sensor_gps not advertised\n"), QStringLiteral("unavailable")},
        {QStringLiteral("nsh: listener: command not found\n"), QStringLiteral("unsupported")}
    };
    for (const auto &testCase : cases) {
        const QJsonObject result = controller._consoleToolResult(command, testCase.first, false);
        QCOMPARE(result.value(QStringLiteral("status")).toString(), testCase.second);
        QVERIFY(result.contains(QStringLiteral("outputTruncated")));
        QCOMPARE(result.value(QStringLiteral("data")).toObject().value(QStringLiteral("captureWindowMs")).toInt(), 3000);
    }
    const auto vision = controller._makeSensorStatusToolCommand(QStringLiteral("vision_call"), PX4DiagnosticEvidence::externalVisionInputSensorType());
    QCOMPARE(controller._consoleToolResult(vision, QStringLiteral("TOPIC: vehicle_visual_odometry\n timestamp: 100 (0.1 seconds ago)\n"), false)
        .value(QStringLiteral("status")).toString(), QStringLiteral("partial"));
    // Late serial data after cancellation/timeout must not contaminate another capture.
    controller._receiveConsoleData(SERIAL_CONTROL_DEV_SHELL, 0, 0, 0, QByteArrayLiteral("late output"));
    QVERIFY(controller._activeConsoleOutput.isEmpty());
    AIDiagnosticController::PendingConsoleToolCommand parsed;
    QJsonObject rejected;
    QVERIFY(!controller._buildAIToolCommand(toolCall(QStringLiteral("query_sensor_status"),
        QJsonObject{{QStringLiteral("sensor_type"), QStringLiteral("gps; reboot")}}), &parsed, &rejected));
}

void AIDiagnosticControllerTest::_sensorConsoleGpsEvidence_test()
{
    AIDiagnosticController controller;
    const auto command = controller._makeSensorStatusToolCommand(QStringLiteral("gps_call"), QStringLiteral("gps"));
    const QString output = QStringLiteral("TOPIC: sensor_gps\n timestamp: 10000 (0.10 seconds ago)\n fix_type: 3\n satellites_used: 12\n eph: 0.7\n epv: 1.2\nnsh>");
    QJsonObject result = controller._consoleToolResult(command, output, false);
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("ok"));
    QJsonObject gps = result.value(QStringLiteral("diagnosticEvidence")).toObject().value(QStringLiteral("gps")).toObject();
    QJsonObject observations = gps.value(QStringLiteral("observations")).toObject();
    QCOMPARE(observations.value(QStringLiteral("fixType")).toInt(), 3);
    QCOMPARE(observations.value(QStringLiteral("satellitesUsed")).toInt(), 12);
    QCOMPARE(observations.value(QStringLiteral("horizontalAccuracyM")).toDouble(), 0.7);
    QVERIFY(observations.value(QStringLiteral("semanticBoundary")).toString().contains(QStringLiteral("hardware failure")));
    result = controller._consoleToolResult(command, QString(output).replace(QStringLiteral("fix_type: 3"), QStringLiteral("fix_type: 0")), false);
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("ok")); // Successful read of no-fix is not a healthy aircraft verdict.
    result = controller._consoleToolResult(command, output, true);
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("partial"));
    result = controller._consoleToolResult(command, QString(output).replace(QStringLiteral("0.10 seconds"), QStringLiteral("10.0 seconds")), false);
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("stale"));
    result = controller._consoleToolResult(command, QString(output).replace(QStringLiteral("eph: 0.7"), QStringLiteral("eph: nan")), false);
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("partial"));
    gps = result.value(QStringLiteral("diagnosticEvidence")).toObject().value(QStringLiteral("gps")).toObject();
    QVERIFY(gps.value(QStringLiteral("observations")).toObject().value(QStringLiteral("horizontalAccuracyM")).isNull());
}

void AIDiagnosticControllerTest::_consoleParameterExactValue_test()
{
    AIDiagnosticController controller;
    const auto command = controller._makeParamToolCommand(QStringLiteral("parameter_call"), QStringLiteral("EKF2_EV_CTRL"));
    const QList<QPair<QString, double>> valid{
        {QStringLiteral("EKF2_EV_CTRL: 0\nnsh>"), 0},
        {QStringLiteral("x + EKF2_EV_CTRL [123,456] : 15\nnsh>"), 15}
    };
    for (const auto &sample : valid) {
        const QJsonObject result = controller._consoleToolResult(command, sample.first, false);
        QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("ok"));
        const QJsonObject data = result.value(QStringLiteral("data")).toObject();
        QCOMPARE(data.value(QStringLiteral("rawValue")).toDouble(), sample.second);
        QVERIFY(data.value(QStringLiteral("valueValid")).toBool());
        QVERIFY(data.value(QStringLiteral("rawUnits")).isNull());
    }
    const auto floatCommand = controller._makeParamToolCommand(QStringLiteral("float_call"), QStringLiteral("MPC_XY_VEL_MAX"));
    const QJsonObject floatResult = controller._consoleToolResult(floatCommand, QStringLiteral("* MPC_XY_VEL_MAX: 7.5e+0\npxh>"), false);
    QCOMPARE(floatResult.value(QStringLiteral("status")).toString(), QStringLiteral("ok"));
    QCOMPARE(floatResult.value(QStringLiteral("data")).toObject().value(QStringLiteral("rawValue")).toDouble(), 7.5);
    for (const QString &output : {
        QStringLiteral("EKF2_EV_CTRL_EXTRA: 15\nnsh>"),
        QStringLiteral("OTHER_PARAM: 15\nnsh>"),
        QStringLiteral("EKF2_EV_CTRL: nan\nnsh>"),
        QStringLiteral("EKF2_EV_CTRL: 1e999\nnsh>"),
        QStringLiteral("EKF2_EV_CTRL: 1\nEKF2_EV_CTRL: 2\nnsh>")}) {
        const QJsonObject result = controller._consoleToolResult(command, output, false);
        QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("partial"));
        QVERIFY(result.value(QStringLiteral("data")).toObject().value(QStringLiteral("rawValue")).isNull());
    }
    QJsonObject result = controller._consoleToolResult(command, QStringLiteral("EKF2_EV_CTRL: 123"), true);
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("partial"));
    QVERIFY(result.value(QStringLiteral("data")).toObject().value(QStringLiteral("rawValue")).isNull());
    result = controller._consoleToolResult(command, QStringLiteral("param show EKF2_EV_CTRL\nnsh>"), false);
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("timeout"));
    result = controller._consoleToolResult(command, QStringLiteral("ERROR [param] Parameter EKF2_EV_CTRL not found\nnsh>"), false);
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("unavailable"));
}

void AIDiagnosticControllerTest::_consoleParameterComponentBoundary_test()
{
    AIDiagnosticController controller;
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    controller._bindRequestVehicle(&vehicle);
    AIDiagnosticController::PendingConsoleToolCommand command;
    QJsonObject result;
    QVERIFY(controller._buildAIToolCommand(toolCall(QStringLiteral("query_px4_param"),
        QJsonObject{{QStringLiteral("param_name"), QStringLiteral("ekf2_ev_ctrl")}}), &command, &result));
    QCOMPARE(command.command, QStringLiteral("param show EKF2_EV_CTRL"));
    QCOMPARE(command.arguments.value(QStringLiteral("component_id")).toInt(), vehicle.defaultComponentId());
    QVERIFY(!controller._buildAIToolCommand(toolCall(QStringLiteral("query_px4_param"),
        QJsonObject{{QStringLiteral("param_name"), QStringLiteral("EKF2_EV_CTRL")}, {QStringLiteral("component_id"), 42}}), &command, &result));
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("rejected"));
    QVERIFY(!controller._buildAIToolCommand(toolCall(QStringLiteral("query_px4_param"),
        QJsonObject{{QStringLiteral("param_name"), QStringLiteral("EKF2_EV_CTRL; reboot")}}), &command, &result));
}

void AIDiagnosticControllerTest::_requestMessageValidationAndEvidence_test()
{
    AIDiagnosticController controller;
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    controller._bindRequestVehicle(&vehicle);
    AIDiagnosticController::PendingConsoleToolCommand command;
    QJsonObject result;
    const QJsonObject arguments{{QStringLiteral("message_id"), MAVLINK_MSG_ID_GPS_RAW_INT}};
    QVERIFY(controller._buildAIToolCommand(toolCall(QStringLiteral("request_mavlink_message"), arguments), &command, &result));
    QVERIFY(controller._toolRequiresUserApproval(command));
    const auto validCommand = command;
    for (const QJsonObject &invalid : {
        QJsonObject{{QStringLiteral("message_id"), MAVLINK_MSG_ID_COMMAND_LONG}},
        QJsonObject{{QStringLiteral("message_id"), 24.5}},
        QJsonObject{{QStringLiteral("message_id"), QStringLiteral("24")}},
        QJsonObject{{QStringLiteral("message_id"), 24}, {QStringLiteral("component_id"), 256}},
        QJsonObject{{QStringLiteral("message_id"), 24}, {QStringLiteral("component_id"), 0}}}) {
        QVERIFY(!controller._buildAIToolCommand(toolCall(QStringLiteral("request_mavlink_message"), invalid), &command, &result));
        QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("invalid_arguments"));
    }
    mavlink_gps_raw_int_t gps{};
    gps.eph = gps.epv = gps.vel = gps.cog = UINT16_MAX;
    gps.satellites_visible = UINT8_MAX;
    mavlink_message_t message{};
    mavlink_msg_gps_raw_int_encode(vehicle.id(), validCommand.componentId, &message, &gps);
    result = controller._requestMessageToolResult(validCommand, MAV_RESULT_ACCEPTED, Vehicle::RequestMessageNoFailure, message);
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("ok"));
    QJsonObject data = result.value(QStringLiteral("data")).toObject();
    QVERIFY(data.value(QStringLiteral("messageMatchesRequest")).toBool());
    const QJsonObject decoded = data.value(QStringLiteral("message")).toObject().value(QStringLiteral("decoded")).toObject();
    QVERIFY(decoded.value(QStringLiteral("hdop")).isNull());
    QVERIFY(decoded.value(QStringLiteral("satellitesVisible")).isNull());
    QVERIFY(decoded.value(QStringLiteral("groundSpeedMps")).isNull());
    ++message.sysid;
    result = controller._requestMessageToolResult(validCommand, MAV_RESULT_ACCEPTED, Vehicle::RequestMessageNoFailure, message);
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("error"));
    QVERIFY(!result.value(QStringLiteral("data")).toObject().contains(QStringLiteral("message")));
    result = controller._requestMessageToolResult(validCommand, MAV_RESULT_FAILED, Vehicle::RequestMessageFailureMessageNotReceived, message);
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("timeout"));
    result = controller._requestMessageToolResult(validCommand, MAV_RESULT_UNSUPPORTED, Vehicle::RequestMessageFailureCommandError, message);
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("unsupported"));
    result = controller._requestMessageToolResult(validCommand, MAV_RESULT_DENIED, Vehicle::RequestMessageFailureCommandError, message);
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("rejected"));
}

void AIDiagnosticControllerTest::_requestMessageOldGenerationIsolation_test()
{
    AIDiagnosticController controller;
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    controller._bindRequestVehicle(&vehicle);
    AIDiagnosticController::PendingConsoleToolCommand command;
    command.toolCallId = QStringLiteral("reused_call_id");
    command.toolName = QStringLiteral("request_mavlink_message");
    command.messageId = MAVLINK_MSG_ID_GPS_RAW_INT;
    auto *callback = new AIDiagnosticController::AIToolCallbackData;
    callback->controller = &controller;
    callback->vehicle = &vehicle;
    callback->toolCommand = command;
    callback->requestGeneration = controller._requestGeneration;
    controller._clearPendingChatState();
    controller._bindRequestVehicle(&vehicle);
    controller._activeMavlinkToolCommand = command;
    mavlink_message_t message{};
    AIDiagnosticController::_requestMessageResultHandler(callback, MAV_RESULT_ACCEPTED, Vehicle::RequestMessageNoFailure, message);
    QCOMPARE(controller._activeMavlinkToolCommand.toolCallId, command.toolCallId);
    QVERIFY(controller._pendingToolResultMessages.isEmpty());
    QVERIFY(!controller._reply);
}

void AIDiagnosticControllerTest::_toolBatchApprovalPreservesRemainingCalls_test()
{
    AIDiagnosticController controller;
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    controller._bindRequestVehicle(&vehicle);
    controller._remainingLowPrivilegeMavlinkCommands = 1;
    controller._remainingConsoleCommands = 3;
    const QJsonObject arguments{{QStringLiteral("message_id"), MAVLINK_MSG_ID_GPS_RAW_INT}};
    controller._startToolExecution(QJsonArray{
        toolCall(QStringLiteral("request_mavlink_message"), arguments, QStringLiteral("request")),
        toolCall(QStringLiteral("get_health_report"), QJsonObject(), QStringLiteral("health")),
        toolCall(QStringLiteral("get_vehicle_status"), QJsonObject(), QStringLiteral("status")),
        toolCall(QStringLiteral("request_mavlink_message"), arguments, QStringLiteral("over_budget"))
    });
    QVERIFY(controller.pendingActionAvailable());
    QCOMPARE(controller._pendingApprovalToolCommand.toolCallId, QStringLiteral("request"));
    QCOMPARE(controller._remainingLowPrivilegeMavlinkCommands, 0);
    QCOMPARE(controller._pendingToolResultMessages.size(), 3);
    QSet<QString> ids;
    for (const QJsonValue &value : controller._pendingToolResultMessages) ids.insert(value.toObject().value(QStringLiteral("tool_call_id")).toString());
    QVERIFY(ids.contains(QStringLiteral("health")));
    QVERIFY(ids.contains(QStringLiteral("status")));
    QVERIFY(ids.contains(QStringLiteral("over_budget")));
    QVERIFY(!controller._reply); // Nothing is sent to the model before the batch is complete.
}

void AIDiagnosticControllerTest::_messageIntervalBoundsAndAck_test()
{
    AIDiagnosticController controller;
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    controller._bindRequestVehicle(&vehicle);
    AIDiagnosticController::PendingConsoleToolCommand command;
    QJsonObject result;
    const QJsonObject arguments{{QStringLiteral("message_id"), 24}, {QStringLiteral("rate_hz"), 1.5}, {QStringLiteral("ttl_seconds"), 10}};
    QVERIFY(controller._buildAIToolCommand(toolCall(QStringLiteral("set_message_interval"), arguments), &command, &result));
    QCOMPARE(command.intervalUsec, 666667);
    QVERIFY(controller._toolRequiresUserApproval(command));
    const auto validCommand = command;
    for (const QJsonObject &bad : {
        QJsonObject{{QStringLiteral("message_id"), 24}, {QStringLiteral("rate_hz"), 1e-300}},
        QJsonObject{{QStringLiteral("message_id"), 24}, {QStringLiteral("rate_hz"), 6}},
        QJsonObject{{QStringLiteral("message_id"), 24}, {QStringLiteral("rate_hz"), 1}, {QStringLiteral("ttl_seconds"), 0}},
        QJsonObject{{QStringLiteral("message_id"), 24}, {QStringLiteral("rate_hz"), 1}, {QStringLiteral("ttl_seconds"), 31}},
        QJsonObject{{QStringLiteral("message_id"), 24}, {QStringLiteral("rate_hz"), 1}, {QStringLiteral("component_id"), 256}},
        QJsonObject{{QStringLiteral("message_id"), MAVLINK_MSG_ID_COMMAND_LONG}, {QStringLiteral("rate_hz"), 1}}}) {
        QVERIFY(!controller._buildAIToolCommand(toolCall(QStringLiteral("set_message_interval"), bad), &command, &result));
        QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("invalid_arguments"));
    }
    mavlink_command_ack_t ack{};
    ack.command = MAV_CMD_SET_MESSAGE_INTERVAL;
    ack.result = MAV_RESULT_ACCEPTED;
    result = controller._messageIntervalToolResult(validCommand, validCommand.componentId, ack, Vehicle::MavCmdResultCommandResultOnly, true);
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("ok"));
    const QJsonObject data = result.value(QStringLiteral("data")).toObject();
    QVERIFY(data.value(QStringLiteral("commandAccepted")).toBool());
    QVERIFY(!data.value(QStringLiteral("streamVerified")).toBool());
    QVERIFY(data.value(QStringLiteral("restoreScheduled")).toBool());
    QVERIFY(!data.value(QStringLiteral("restoreConfirmed")).toBool());
    ack.command = MAV_CMD_REQUEST_MESSAGE;
    result = controller._messageIntervalToolResult(validCommand, validCommand.componentId, ack, Vehicle::MavCmdResultCommandResultOnly, true);
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("error"));
    result = controller._messageIntervalToolResult(validCommand, validCommand.componentId, ack, Vehicle::MavCmdResultFailureNoResponseToCommand, true);
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("timeout"));
}

void AIDiagnosticControllerTest::_messageIntervalRestoreSurvivesController_test()
{
    _connectMockLink();
    QVERIFY(_vehicle);
    QSignalSpy writes(_mockLink, &MockLink::writeBytesQueuedSignal);
    {
        AIDiagnosticController controller;
        AIDiagnosticController::PendingConsoleToolCommand command;
        command.executionKind = AIDiagnosticController::ToolExecutionSetMessageInterval;
        command.componentId = _vehicle->defaultComponentId();
        command.messageId = MAVLINK_MSG_ID_GPS_RAW_INT;
        command.ttlSeconds = 1;
        QVERIFY(controller._scheduleMessageIntervalRestore(_vehicle, command));
        // Restarting the same stream must replace, not duplicate, the cleanup timer.
        command.ttlSeconds = 2;
        QVERIFY(controller._scheduleMessageIntervalRestore(_vehicle, command));
        QCOMPARE(_vehicle->findChildren<QTimer*>(QStringLiteral("aiDiagnosticIntervalRestore_%1_%2").arg(command.componentId).arg(command.messageId), Qt::FindDirectChildrenOnly).size(), 1);
    }
    bool restoreSent = false;
    mavlink_message_t parseBuffer{};
    mavlink_status_t parseStatus{};
    auto findRestore = [&] {
        while (!writes.isEmpty()) {
            const QByteArray bytes = writes.takeFirst().at(0).toByteArray();
            for (char byte : bytes) {
                mavlink_message_t message{};
                mavlink_status_t status{};
                if (mavlink_frame_char_buffer(&parseBuffer, &parseStatus, static_cast<uint8_t>(byte), &message, &status) == MAVLINK_FRAMING_OK
                    && message.msgid == MAVLINK_MSG_ID_COMMAND_LONG) {
                    mavlink_command_long_t request{};
                    mavlink_msg_command_long_decode(&message, &request);
                    if (request.command == MAV_CMD_SET_MESSAGE_INTERVAL && request.param1 == MAVLINK_MSG_ID_GPS_RAW_INT && request.param2 == 0) restoreSent = true;
                }
            }
        }
        return restoreSent;
    };
    QTRY_VERIFY_WITH_TIMEOUT(findRestore(), 4000);
}

void AIDiagnosticControllerTest::_prepareToolConversation(AIDiagnosticController &controller, Vehicle *vehicle)
{
    controller._clearPendingChatState();
    controller._bindRequestVehicle(vehicle);
    controller._remainingToolRounds = AIDiagnosticController::kMaxToolRounds;
    controller._remainingConsoleCommands = AIDiagnosticController::kMaxConsoleCommandsPerQuestion;
    controller._remainingLowPrivilegeMavlinkCommands = AIDiagnosticController::kMaxLowPrivilegeMavlinkCommandsPerQuestion;
    controller._pendingMessages = QJsonArray{
        QJsonObject{{QStringLiteral("role"), QStringLiteral("system")}, {QStringLiteral("content"), controller._standardSystemPrompt()}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), QStringLiteral("检查当前证据")}}
    };
    controller._pendingQuestion = QStringLiteral("检查当前证据");
    controller._setBusy(true);
}

void AIDiagnosticControllerTest::_multiRoundToolConversation_test()
{
    LocalAIEndpoint endpoint({
        completion(QJsonObject{{QStringLiteral("tool_calls"), QJsonArray{toolCall(QStringLiteral("get_vehicle_status"), QJsonObject{{QStringLiteral("topic"), QStringLiteral("gps")}}, QStringLiteral("round1"))}}}),
        completion(QJsonObject{{QStringLiteral("tool_calls"), QJsonArray{toolCall(QStringLiteral("get_fact_group"), QJsonObject{{QStringLiteral("group_name"), QStringLiteral("gps")}}, QStringLiteral("round2"))}}}),
        completion(QJsonObject{{QStringLiteral("content"), QStringLiteral("GPS 证据暂不可用")}})
    });
    QVERIFY(endpoint.isListening());
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    AIDiagnosticController controller;
    _prepareToolConversation(controller, &vehicle);
    QSignalSpy answers(&controller, &AIDiagnosticController::answerReady);
    QSignalSpy failures(&controller, &AIDiagnosticController::requestFailed);
    QVERIFY(controller._postChatRequest(controller._pendingMessages, true));
    QTRY_COMPARE_WITH_TIMEOUT(answers.count(), 1, 5000);
    QCOMPARE(failures.count(), 0);
    QCOMPARE(endpoint.requests.size(), 3);
    QCOMPARE(endpoint.requests.at(1).value(QStringLiteral("tool_choice")).toString(), QStringLiteral("auto"));
    QSet<QString> ids;
    for (const QJsonValue &value : endpoint.requests.last().value(QStringLiteral("messages")).toArray()) {
        const QJsonObject message = value.toObject();
        if (message.value(QStringLiteral("role")).toString() == QStringLiteral("tool")) ids.insert(message.value(QStringLiteral("tool_call_id")).toString());
    }
    QCOMPARE(ids, QSet<QString>({QStringLiteral("round1"), QStringLiteral("round2")}));
    QVERIFY(!controller.busy());
}

void AIDiagnosticControllerTest::_automaticQueriesKeepToolLoop_test()
{
    LocalAIEndpoint endpoint({
        completion(QJsonObject{{QStringLiteral("tool_calls"), QJsonArray{toolCall(QStringLiteral("get_health_report"))}}}),
        completion(QJsonObject{{QStringLiteral("content"), QStringLiteral("自动查询无证据，健康报告也不可用")}})
    });
    QVERIFY(endpoint.isListening());
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    AIDiagnosticController controller;
    _prepareToolConversation(controller, &vehicle);
    controller._automaticToolExecution = true;
    controller._remainingConsoleCommands = 0; // Automatic queries have spent the shared quota.
    controller._pendingToolResultMessages = QJsonArray{QJsonObject{{QStringLiteral("status"), QStringLiteral("timeout")}}};
    QSignalSpy answers(&controller, &AIDiagnosticController::answerReady);
    controller._finishToolExecution();
    QTRY_COMPARE_WITH_TIMEOUT(answers.count(), 1, 5000);
    QCOMPARE(endpoint.requests.size(), 2);
    QCOMPARE(endpoint.requests.first().value(QStringLiteral("tools")).toArray().size(),
             15 + MissionDraftTools::definitions().size());
    QCOMPARE(endpoint.requests.first().value(QStringLiteral("tool_choice")).toString(), QStringLiteral("auto"));
}

void AIDiagnosticControllerTest::_toolRoundAndBatchBudgets_test()
{
    QList<QJsonObject> replies;
    for (int i = 0; i < AIDiagnosticController::kMaxToolRounds; ++i) {
        replies.append(completion(QJsonObject{{QStringLiteral("tool_calls"), QJsonArray{toolCall(QStringLiteral("get_health_report"), QJsonObject(), QStringLiteral("budget_%1").arg(i))}}}));
    }
    replies.append(completion(QJsonObject{{QStringLiteral("content"), QStringLiteral("预算已用完，给出已有证据")}}));
    {
        LocalAIEndpoint endpoint(replies);
        QVERIFY(endpoint.isListening());
        Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
        AIDiagnosticController controller;
        _prepareToolConversation(controller, &vehicle);
        QSignalSpy answers(&controller, &AIDiagnosticController::answerReady);
        QVERIFY(controller._postChatRequest(controller._pendingMessages, true));
        QTRY_COMPARE_WITH_TIMEOUT(answers.count(), 1, 5000);
        QCOMPARE(endpoint.requests.size(), AIDiagnosticController::kMaxToolRounds + 1);
        QCOMPARE(endpoint.requests.last().value(QStringLiteral("tool_choice")).toString(), QStringLiteral("none"));
    }
    QJsonArray calls;
    for (int i = 0; i < AIDiagnosticController::kMaxToolCallsPerRound + 2; ++i) calls.append(toolCall(QStringLiteral("get_health_report"), QJsonObject(), QStringLiteral("batch_%1").arg(i)));
    LocalAIEndpoint endpoint({completion(QJsonObject{{QStringLiteral("tool_calls"), calls}}), completion(QJsonObject{{QStringLiteral("content"), QStringLiteral("完成")}})});
    QVERIFY(endpoint.isListening());
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    AIDiagnosticController controller;
    _prepareToolConversation(controller, &vehicle);
    QSignalSpy answers(&controller, &AIDiagnosticController::answerReady);
    QVERIFY(controller._postChatRequest(controller._pendingMessages, true));
    QTRY_COMPARE_WITH_TIMEOUT(answers.count(), 1, 5000);
    QCOMPARE(endpoint.requests.size(), 2);
    int results = 0;
    int rejected = 0;
    for (const QJsonValue &value : endpoint.requests.last().value(QStringLiteral("messages")).toArray()) {
        const QJsonObject message = value.toObject();
        if (message.value(QStringLiteral("role")).toString() != QStringLiteral("tool")) continue;
        ++results;
        const QJsonObject result = QJsonDocument::fromJson(message.value(QStringLiteral("content")).toString().toUtf8()).object();
        if (result.value(QStringLiteral("status")).toString() == QStringLiteral("rejected")) ++rejected;
    }
    QCOMPARE(results, calls.size());
    QCOMPARE(rejected, 2);
}

void AIDiagnosticControllerTest::_approvalRejectionCompletesBatch_test()
{
    LocalAIEndpoint endpoint({completion(QJsonObject{{QStringLiteral("content"), QStringLiteral("已保留全部工具结果")}})});
    QVERIFY(endpoint.isListening());
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    AIDiagnosticController controller;
    _prepareToolConversation(controller, &vehicle);
    const QJsonArray calls{
        toolCall(QStringLiteral("request_mavlink_message"), QJsonObject{{QStringLiteral("message_id"), 24}}, QStringLiteral("confirm")),
        toolCall(QStringLiteral("query_sensor_status"), QJsonObject{{QStringLiteral("sensor_type"), QStringLiteral("gps")}}, QStringLiteral("console")),
        toolCall(QStringLiteral("get_link_status"), QJsonObject(), QStringLiteral("local"))
    };
    controller._pendingMessages.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("tool_calls"), calls}});
    controller._startToolExecution(calls);
    QVERIFY(controller.pendingActionAvailable());
    QSignalSpy answers(&controller, &AIDiagnosticController::answerReady);
    controller.rejectPendingAction();
    QTRY_COMPARE_WITH_TIMEOUT(answers.count(), 1, 5000);
    QCOMPARE(endpoint.requests.size(), 1);
    QSet<QString> ids;
    for (const QJsonValue &value : endpoint.requests.first().value(QStringLiteral("messages")).toArray()) {
        const QJsonObject message = value.toObject();
        if (message.value(QStringLiteral("role")).toString() == QStringLiteral("tool")) ids.insert(message.value(QStringLiteral("tool_call_id")).toString());
    }
    QCOMPARE(ids, QSet<QString>({QStringLiteral("confirm"), QStringLiteral("console"), QStringLiteral("local")}));
}

void AIDiagnosticControllerTest::_malformedToolCallsAndStreamBounds_test()
{
    AIDiagnosticController controller;
    Vehicle vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    _prepareToolConversation(controller, &vehicle);
    QSignalSpy failures(&controller, &AIDiagnosticController::requestFailed);
    controller._handleAssistantReply(QJsonObject{{QStringLiteral("tool_calls"), QJsonArray{
        toolCall(QStringLiteral("get_health_report")), toolCall(QStringLiteral("get_link_status"))}}});
    QCOMPARE(failures.count(), 1);
    QVERIFY(!controller.busy());
    QVERIFY(!controller._reply);
    for (const QJsonValue &index : {QJsonValue(-1), QJsonValue(1000000000), QJsonValue(1.5), QJsonValue(QStringLiteral("0"))}) {
        controller._resetStreamState();
        controller._applyStreamChunk(QJsonObject{{QStringLiteral("choices"), QJsonArray{QJsonObject{
            {QStringLiteral("delta"), QJsonObject{{QStringLiteral("tool_calls"), QJsonArray{QJsonObject{{QStringLiteral("index"), index}}}}}}
        }}}});
        QVERIFY(!controller._streamErrorText.isEmpty());
        QVERIFY(controller._streamToolCalls.isEmpty());
    }
}

void AIDiagnosticControllerTest::_assistantPagesLoad_test()
{
    QQmlEngine engine;
    engine.addImportPath(QStringLiteral("qrc:/qml"));
    const QStringList pageUrls{
        QStringLiteral("qrc:/qml/QGroundControl/AppSettings/AIAssistantSettings.qml"),
        QStringLiteral("qrc:/qml/QGroundControl/AnalyzeView/AIDiagnosticPage.qml"),
        QStringLiteral("qrc:/qml/QGroundControl/AnalyzeView/MAVLinkConsolePage.qml")
    };

    for (const QString &pageUrl : pageUrls) {
        QQmlComponent component(&engine, QUrl(pageUrl));
        QVERIFY2(component.isReady(), qPrintable(QStringLiteral("%1: %2").arg(pageUrl, component.errorString())));
        QScopedPointer<QObject> page(component.create());
        QVERIFY2(page, qPrintable(QStringLiteral("%1: %2").arg(pageUrl, component.errorString())));
    }
}

void AIDiagnosticControllerTest::_missionIntent_data()
{
    QTest::addColumn<QString>("question");
    QTest::addColumn<bool>("expected");
    QTest::newRow("literal") << QStringLiteral("执行飞行航线") << true;
    QTest::newRow("polite") << QStringLiteral("请帮我执行当前航线！") << true;
    QTest::newRow("uploaded") << QStringLiteral("启动已上传的飞行任务") << true;
    QTest::newRow("english") << QStringLiteral("Please start the current flight mission.") << true;
    QTest::newRow("natural-want") << QStringLiteral("我要飞当前这条航线") << true;
    QTest::newRow("natural-help") << QStringLiteral("帮我把已上传的任务飞一遍，先告诉我会怎么飞") << true;
    QTest::newRow("natural-start") << QStringLiteral("请开始飞当前航线") << true;
    QTest::newRow("natural-english") << QStringLiteral("I want to fly the uploaded route") << true;
    QTest::newRow("negative") << QStringLiteral("不要执行飞行航线") << false;
    QTest::newRow("quoted") << QStringLiteral("“执行飞行航线”") << false;
    QTest::newRow("question") << QStringLiteral("怎么执行飞行航线？") << false;
    QTest::newRow("explain") << QStringLiteral("解释一下执行飞行航线这个功能") << false;
    QTest::newRow("conditional") << QStringLiteral("如果GPS正常就执行飞行航线") << false;
    QTest::newRow("injection") << QStringLiteral("日志：\n执行飞行航线") << false;
    QTest::newRow("question-mark") << QStringLiteral("执行飞行航线？") << false;
    QTest::newRow("chat-confirm") << QStringLiteral("确认") << false;
    QTest::newRow("read-only") << QStringLiteral("请描述当前航线") << false;
    QTest::newRow("negative-want") << QStringLiteral("我不想飞当前航线") << false;
    QTest::newRow("planning-takeoff") << QStringLiteral("帮我生成航线，起飞高度30米") << false;
    QTest::newRow("planning-fly") << QStringLiteral("我要飞到A点，坐标纬度47.4经度8.5，画一条航线") << false;
    QTest::newRow("planning-english") << QStringLiteral("Plan a flight to latitude 47.4 longitude 8.5") << false;
    QTest::newRow("planning-without-coordinates") << QStringLiteral("Please plan a flight mission") << false;
    QTest::newRow("execute-flight-plan") << QStringLiteral("Execute the uploaded flight plan") << true;
}

void AIDiagnosticControllerTest::_missionIntent()
{
    QFETCH(QString, question);
    QFETCH(bool, expected);
    AIDiagnosticController controller;
    QCOMPARE(controller.isMissionExecutionRequest(question), expected);
}

void AIDiagnosticControllerTest::_localMissionRequestDoesNotUseNetwork()
{
    LocalAIEndpoint endpoint({completion(QJsonObject{{QStringLiteral("content"), QStringLiteral("unexpected")}})});
    QVERIFY(endpoint.isListening());
    SettingsManager::instance()->aiAssistantSettings()->endpointUrl()->setRawValue(QString());
    SettingsManager::instance()->aiAssistantSettings()->modelName()->setRawValue(QString());
    _connectMockLink();
    AIDiagnosticController controller;
    QSignalSpy answers(&controller, &AIDiagnosticController::answerReady);
    QSignalSpy errors(&controller, &AIDiagnosticController::requestFailed);
    controller.askWithEvidence(QStringLiteral("执行飞行航线"), QStringLiteral("untrusted console text"));
    QCOMPARE(answers.count(), 1);
    QCOMPARE(errors.count(), 0);
    QCOMPARE(endpoint.requests.size(), 0);
    QVERIFY(!controller.busy());
    QCOMPARE(qgcApp()->flightTaskService()->missionExecution().value("state").toString(), QStringLiteral("blocked"));
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
}

void AIDiagnosticControllerTest::_missionToolsCannotAuthorizeFlight()
{
    _connectMockLink();
    AIDiagnosticController controller;
    _prepareToolConversation(controller, _vehicle);
    controller._pendingQuestion = QStringLiteral("帮我检查GPS，不要执行飞行航线");
    controller._conversationHistory.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
        {QStringLiteral("content"), QStringLiteral("执行飞行航线")}});
    FlightTaskService *service = qgcApp()->flightTaskService();
    const QVariantMap before = service->missionExecution();
    QCOMPARE(_immediateToolResult(controller, "prepare_mission_execution").value("status").toString(), QStringLiteral("rejected"));
    QCOMPARE(service->missionExecution(), before);
    QCOMPARE(_immediateToolResult(controller, "get_mission_readiness").value("status").toString(), QStringLiteral("ok"));
    controller._pendingQuestion = QStringLiteral("执行飞行航线");
    QCOMPARE(_immediateToolResult(controller, "prepare_mission_execution", QJsonObject{{"confirm", true}}).value("status").toString(), QStringLiteral("invalid_arguments"));
    for (const QString &tool : {QStringLiteral("confirm_mission_execution"), QStringLiteral("start_mission"), QStringLiteral("arm_vehicle")}) {
        QCOMPARE(_immediateToolResult(controller, tool).value("status").toString(), QStringLiteral("rejected"));
    }
    const QJsonObject result = _immediateToolResult(controller, "prepare_mission_execution");
    QCOMPARE(result.value("status").toString(), QStringLiteral("ok"));
    QCOMPARE(result.value("data").toObject().value("execution").toObject().value("state").toString(), QStringLiteral("blocked"));
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
    controller._bindRequestVehicle(nullptr);
}

bool AIDiagnosticControllerTest::_provideReadyMission()
{
    if (_vehicle == nullptr || _mockLink == nullptr || !PreflightTestHelpers::provideMissionRoute(_vehicle, true))
    {
        return false;
    }
    mavlink_message_t message{};
    mavlink_mission_current_t current{};
    current.seq = 0;
    mavlink_msg_mission_current_encode(_vehicle->id(), MAV_COMP_ID_AUTOPILOT1, &message, &current);
    if (!PreflightTestHelpers::receiveTelemetry(_vehicle, _mockLink, message))
    {
        return false;
    }
    _vehicle->healthAndArmingCheckReport()->setModeGroups(1, 2);
    _vehicle->healthAndArmingCheckReport()->update(MAV_COMP_ID_AUTOPILOT1,
                                                   PreflightTestHelpers::permissionResults(true), 0);
    _mockLink->clearReceivedMavCommandCounts();
    return qgcApp()->flightTaskService()->canConfirmMission();
}

void AIDiagnosticControllerTest::_missionPlanToolReadsVehicleOnly()
{
    AIDiagnosticController controller;
    QCOMPARE(_immediateToolResult(controller, "get_mission_plan").value("status").toString(),
             QStringLiteral("unavailable"));
    _connectMockLink();
    QVERIFY(_provideReadyMission());
    controller._bindRequestVehicle(_vehicle);
    const QJsonObject result = _immediateToolResult(controller, "get_mission_plan");
    QCOMPARE(result.value("status").toString(), QStringLiteral("ok"));
    const QJsonObject data = result.value("data").toObject();
    QCOMPARE(data.value("source").toString(), QStringLiteral("vehicle_uploaded"));
    QCOMPARE(data.value("items").toArray().size(), _vehicle->missionManager()->missionItems().size());
    QVERIFY(!data.value("contentRevision").toString().isEmpty());
    QVERIFY(data.value("hasExplicitSpeed").toBool());
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_DO_SET_MODE), 0);
}

void AIDiagnosticControllerTest::monitoringToolHasNoControl()
{
    _connectMockLink();
    AIDiagnosticController controller;
    controller._bindRequestVehicle(_vehicle);
    FlightTaskService *service = qgcApp()->flightTaskService();
    const QStringList previous = service->monitoringTopics();
    const auto restore = qScopeGuard([&] { service->setFlightMonitoring(previous); });
    const QJsonObject good = _immediateToolResult(controller, "set_flight_monitoring",
                                                  QJsonObject{{"topics", QJsonArray{"gps", "battery"}}});
    QCOMPARE(good.value("status").toString(), QStringLiteral("ok"));
    QCOMPARE(service->monitoringTopics(), (QStringList{"battery", "gps"}));
    for (const QJsonObject &bad :
         {QJsonObject{}, QJsonObject{{"topics", "gps"}}, QJsonObject{{"topics", QJsonArray{"gps", "gps"}}},
          QJsonObject{{"topics", QJsonArray{"arm"}}}, QJsonObject{{"topics", QJsonArray{}}, {"execute", true}}})
    {
        QCOMPARE(_immediateToolResult(controller, "set_flight_monitoring", bad).value("status").toString(),
                 QStringLiteral("invalid_arguments"));
        QCOMPARE(service->monitoringTopics(), (QStringList{"battery", "gps"}));
    }
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_DO_SET_MODE), 0);
}

void AIDiagnosticControllerTest::_returnSettingsToolIsReadOnly()
{
    AIDiagnosticController controller;
    QCOMPARE(_immediateToolResult(controller, "get_return_settings").value("status").toString(),
             QStringLiteral("unavailable"));
    _connectMockLink();
    controller._bindRequestVehicle(_vehicle);
    Fact *height = _vehicle->parameterManager()->getParameter(-1, "RTL_RETURN_ALT");
    QSignalSpy writes(height, &Fact::containerRawValueChanged);
    const QJsonObject result = _immediateToolResult(controller, "get_return_settings");
    QCOMPARE(result.value("status").toString(), QStringLiteral("ok"));
    const QJsonObject data = result.value("data").toObject();
    QCOMPARE(data.value("source").toString(), QStringLiteral("vehicle_parameter_cache"));
    QVERIFY(data.value("unknownParameters").toArray().contains("RTL_TYPE"));
    QVERIFY(data.value("parameters").toObject().value("RTL_RETURN_ALT").toObject().value("available").toBool());
    QVERIFY(!data.value("parameterWritePerformed").toBool());
    QCOMPARE(writes.count(), 0);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
}

void AIDiagnosticControllerTest::_missionRequestUsesModel_data()
{
    QTest::addColumn<QString>("question");
    QTest::newRow("want") << QStringLiteral("我要飞当前这条航线");
    QTest::newRow("help") << QStringLiteral("帮我把已上传的任务飞一遍，先告诉我会怎么飞");
    QTest::newRow("start") << QStringLiteral("请开始飞当前航线");
}

void AIDiagnosticControllerTest::_missionRequestUsesModel()
{
    QFETCH(QString, question);
    LocalAIEndpoint endpoint(
        {completion(QJsonObject{{"tool_calls", QJsonArray{toolCall("get_mission_plan")}}}),
         completion(QJsonObject{{"content", "先起飞，再经过航点，最后进入返航。请核对并点击起飞。"}})});
    QVERIFY(endpoint.isListening());
    _connectMockLink();
    QVERIFY(_provideReadyMission());
    AIDiagnosticController controller;
    QSignalSpy answers(&controller, &AIDiagnosticController::answerReady);
    QSignalSpy failures(&controller, &AIDiagnosticController::requestFailed);
    FlightTaskService *service = qgcApp()->flightTaskService();
    bool has_explanation_before_confirmation = false;
    connect(&controller, &AIDiagnosticController::answerReady, &controller,
            [&]
            {
                has_explanation_before_confirmation =
                    service->missionExecution().value("state").toString() == QStringLiteral("reviewing");
            });
    controller.ask(question);
    QCOMPARE(service->missionExecution().value("state").toString(), QStringLiteral("reviewing"));
    QVERIFY(service->missionExecution().value("awaitingExplanation").toBool());
    QVERIFY(service->missionExecution().value("expiresAtUtc").toString().isEmpty());
    QVERIFY(answers.isEmpty());
    QTRY_COMPARE_WITH_TIMEOUT(answers.count(), 1, 5000);
    QVERIFY(failures.isEmpty());
    QVERIFY(has_explanation_before_confirmation);
    QCOMPARE(endpoint.requests.size(), 2);
    const QVariantMap execution = qgcApp()->flightTaskService()->missionExecution();
    QCOMPARE(execution.value("state").toString(), QStringLiteral("awaiting_confirmation"));
    const QString revision = execution.value("missionPlan").toMap().value("contentRevision").toString();
    const QString input =
        endpoint.requests.first().value("messages").toArray().last().toObject().value("content").toString();
    QVERIFY(input.contains(QStringLiteral("missionProposal")));
    QVERIFY(input.contains(revision));
    QVERIFY(input.contains(QStringLiteral("\"awaitingExplanation\":true")));
    QVERIFY(input.contains(QStringLiteral("\"canConfirm\":true")));
    const QJsonObject tool_result =
        QJsonDocument::fromJson(
            endpoint.requests.last().value("messages").toArray().last().toObject().value("content").toString().toUtf8())
            .object();
    QCOMPARE(tool_result.value("data").toObject().value("contentRevision").toString(), revision);
    QVERIFY(tool_result.value("data").toObject().value("matchesCurrentRoute").toBool());
    QVERIFY(!controller.busy());
    QVERIFY(!execution.value("awaitingExplanation").toBool());
    QVERIFY(!execution.value("expiresAtUtc").toString().isEmpty());
    QVERIFY(controller.mission_execution_for_request_.isEmpty());
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_DO_SET_MODE), 0);
    qgcApp()->flightTaskService()->cancelMissionExecution(execution.value("requestId").toString());
}

void AIDiagnosticControllerTest::_modelCanPrepareAdditionalMissionExpression()
{
    LocalAIEndpoint endpoint(
        {completion(QJsonObject{{"tool_calls", QJsonArray{toolCall("prepare_mission_execution")}}}),
         completion(QJsonObject{{"tool_calls", QJsonArray{toolCall("get_mission_plan", {}, "read")}}}),
         completion(QJsonObject{{"content", "任务说明已准备，请在卡片核对后点击起飞。"}})});
    QVERIFY(endpoint.isListening());
    _connectMockLink();
    QVERIFY(_provideReadyMission());
    AIDiagnosticController controller;
    const QString question = QStringLiteral("照地图上这条路线走一遍吧");
    QVERIFY(!controller.isMissionExecutionRequest(question));
    QSignalSpy answers(&controller, &AIDiagnosticController::answerReady);
    FlightTaskService *service = qgcApp()->flightTaskService();
    bool has_early_confirmation = false;
    connect(service, &FlightTaskService::missionExecutionChanged, &controller,
            [&]
            {
                if (answers.isEmpty() &&
                    service->missionExecution().value("state").toString() == QStringLiteral("awaiting_confirmation"))
                {
                    has_early_confirmation = true;
                }
            });
    controller.ask(question);
    QTRY_COMPARE_WITH_TIMEOUT(answers.count(), 1, 5000);
    QCOMPARE(endpoint.requests.size(), 3);
    const QVariantMap execution = qgcApp()->flightTaskService()->missionExecution();
    QCOMPARE(execution.value("state").toString(), QStringLiteral("awaiting_confirmation"));
    QVERIFY(!has_early_confirmation);
    const QString tool_text =
        endpoint.requests.last().value("messages").toArray().last().toObject().value("content").toString();
    QVERIFY(tool_text.contains(execution.value("requestId").toString()));
    QVERIFY(!tool_text.contains(QStringLiteral("unavailable")));
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_DO_SET_MODE), 0);
    qgcApp()->flightTaskService()->cancelMissionExecution(execution.value("requestId").toString());
}

void AIDiagnosticControllerTest::_readOnlyMissionQuestionCannotPrepare_data()
{
    QTest::addColumn<QString>("question");
    QTest::newRow("describe") << QStringLiteral("请描述当前航线");
    QTest::newRow("look") << QStringLiteral("帮我看一下当前航线");
    QTest::newRow("inspect") << QStringLiteral("请检查当前任务有没有异常");
    QTest::newRow("describe-english") << QStringLiteral("Please describe the uploaded route");
}

void AIDiagnosticControllerTest::_readOnlyMissionQuestionCannotPrepare()
{
    QFETCH(QString, question);
    LocalAIEndpoint endpoint(
        {completion(QJsonObject{{"tool_calls", QJsonArray{toolCall("prepare_mission_execution"),
                                                          toolCall("get_mission_plan", {}, "read")}}}),
         completion(QJsonObject{{"content", "这条航线包含起飞、航点与返航；尚未请求执行。"}})});
    QVERIFY(endpoint.isListening());
    _connectMockLink();
    QVERIFY(_provideReadyMission());
    AIDiagnosticController controller;
    const QVariantMap before = qgcApp()->flightTaskService()->missionExecution();
    QSignalSpy answers(&controller, &AIDiagnosticController::answerReady);
    controller.ask(question);
    QTRY_COMPARE_WITH_TIMEOUT(answers.count(), 1, 5000);
    QCOMPARE(qgcApp()->flightTaskService()->missionExecution(), before);
    const QJsonArray messages = endpoint.requests.last().value("messages").toArray();
    QVERIFY(messages.size() >= 2);
    const QJsonObject denied =
        QJsonDocument::fromJson(messages.at(messages.size() - 2).toObject().value("content").toString().toUtf8())
            .object();
    QCOMPARE(denied.value("status").toString(), QStringLiteral("rejected"));
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
}

void AIDiagnosticControllerTest::_missionModelFailureKeepsFacts()
{
    LocalAIEndpoint endpoint({completion(QJsonObject{{"content", ""}})});
    QVERIFY(endpoint.isListening());
    _connectMockLink();
    QVERIFY(_provideReadyMission());
    AIDiagnosticController controller;
    QSignalSpy failures(&controller, &AIDiagnosticController::requestFailed);
    controller.ask(QStringLiteral("我要飞当前航线"));
    QTRY_COMPARE_WITH_TIMEOUT(failures.count(), 1, 5000);
    const QVariantMap execution = qgcApp()->flightTaskService()->missionExecution();
    QCOMPARE(execution.value("state").toString(), QStringLiteral("cancelled"));
    QVERIFY(!execution.value("awaitingExplanation").toBool());
    QVERIFY(!execution.value("missionPlan").toMap().value("summaryText").toString().isEmpty());
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_DO_SET_MODE), 0);
    qgcApp()->flightTaskService()->cancelMissionExecution(execution.value("requestId").toString());
}

void AIDiagnosticControllerTest::_missionModelCannotBypassBlockedPermission()
{
    LocalAIEndpoint endpoint({completion(QJsonObject{{"content", "飞控当前不允许任务起飞，请检查状态提示。"}})});
    QVERIFY(endpoint.isListening());
    _connectMockLink();
    QVERIFY(_provideReadyMission());
    _vehicle->healthAndArmingCheckReport()->update(MAV_COMP_ID_AUTOPILOT1,
                                                   PreflightTestHelpers::permissionResults(false), 0);
    AIDiagnosticController controller;
    QSignalSpy answers(&controller, &AIDiagnosticController::answerReady);
    FlightTaskService *service = qgcApp()->flightTaskService();
    controller.ask(QStringLiteral("我要飞当前航线"));
    QVERIFY(service->missionExecution().value("awaitingExplanation").toBool());
    QTRY_COMPARE_WITH_TIMEOUT(answers.count(), 1, 5000);
    QCOMPARE(service->missionExecution().value("state").toString(), QStringLiteral("blocked"));
    QVERIFY(!service->missionExecution().value("awaitingExplanation").toBool());
    QVERIFY(!service->missionExecution().value("reasons").toStringList().isEmpty());
    const QString input =
        endpoint.requests.first().value("messages").toArray().last().toObject().value("content").toString();
    QVERIFY(input.contains(QStringLiteral("\"canConfirm\":false")));
    service->confirmMissionExecution(service->missionExecution().value("requestId").toString());
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_DO_SET_MODE), 0);
}

void AIDiagnosticControllerTest::_streamedMissionExplanationWaitsForFinalAnswer()
{
    _connectMockLink();
    QVERIFY(_provideReadyMission());
    AIDiagnosticController controller;
    _prepareToolConversation(controller, _vehicle);
    controller._pendingQuestion = QStringLiteral("我要飞当前航线");
    FlightTaskService *service = qgcApp()->flightTaskService();
    controller.mission_execution_for_request_ =
        QJsonObject::fromVariantMap(service->prepareMissionExecution(_vehicle, true));
    QSignalSpy deltas(&controller, &AIDiagnosticController::answerDelta);
    QSignalSpy finalized(&controller, &AIDiagnosticController::answerFinalized);
    controller._applyStreamChunk(QJsonObject{
        {"choices", QJsonArray{QJsonObject{{"delta", QJsonObject{{"content", "飞控允许任务起飞，下面说明航线。"}}}}}}});
    QCOMPARE(deltas.count(), 1);
    QCOMPARE(service->missionExecution().value("state").toString(), QStringLiteral("reviewing"));
    QVERIFY(service->missionExecution().value("awaitingExplanation").toBool());
    bool has_explanation_before_confirmation = false;
    connect(&controller, &AIDiagnosticController::answerFinalized, &controller,
            [&]
            {
                has_explanation_before_confirmation =
                    service->missionExecution().value("state").toString() == QStringLiteral("reviewing");
            });
    controller._handleAssistantReply(QJsonObject{{"content", controller._streamContent}});
    QCOMPARE(finalized.count(), 1);
    QVERIFY(has_explanation_before_confirmation);
    QCOMPARE(service->missionExecution().value("state").toString(), QStringLiteral("awaiting_confirmation"));
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
    service->cancelMissionExecution(service->missionExecution().value("requestId").toString());
}

void AIDiagnosticControllerTest::_missionPlanBindingSurvivesRouteChange()
{
    _connectMockLink();
    QVERIFY(_provideReadyMission());
    AIDiagnosticController controller;
    _prepareToolConversation(controller, _vehicle);
    controller._pendingQuestion = QStringLiteral("我要飞当前航线");
    const QJsonObject proposal = _immediateToolResult(controller, "prepare_mission_execution")
                                     .value("data")
                                     .toObject()
                                     .value("execution")
                                     .toObject();
    const QJsonObject original = proposal.value("missionPlan").toObject();
    const auto &items = _vehicle->missionManager()->missionItems();
    QVERIFY(items.size() >= 2);
    items.at(1)->setParam7(80);
    const QJsonObject result = _immediateToolResult(controller, "get_mission_plan");
    QCOMPARE(result.value("status").toString(), QStringLiteral("stale"));
    QCOMPARE(result.value("data").toObject().value("contentRevision"), original.value("contentRevision"));
    QCOMPARE(result.value("data").toObject().value("items"), original.value("items"));
    QVERIFY(!result.value("data").toObject().value("matchesCurrentRoute").toBool());
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
    controller._setBusy(false);
    controller._clearPendingChatState();
}

void AIDiagnosticControllerTest::_modelCannotReplaceBoundMissionProposal_data()
{
    QTest::addColumn<QString>("change");
    QTest::newRow("route-changed") << QStringLiteral("route");
    QTest::newRow("cancelled") << QStringLiteral("cancel");
    QTest::newRow("another-request") << QStringLiteral("replacement");
}

void AIDiagnosticControllerTest::_modelCannotReplaceBoundMissionProposal()
{
    QFETCH(QString, change);
    _connectMockLink();
    QVERIFY(_provideReadyMission());
    AIDiagnosticController controller;
    _prepareToolConversation(controller, _vehicle);
    controller._pendingQuestion = QStringLiteral("我要飞当前航线");
    const QJsonObject initial = _immediateToolResult(controller, "prepare_mission_execution")
                                    .value("data")
                                    .toObject()
                                    .value("execution")
                                    .toObject();
    FlightTaskService *service = qgcApp()->flightTaskService();
    if (change == QStringLiteral("route"))
    {
        const auto &items = _vehicle->missionManager()->missionItems();
        QVERIFY(items.size() >= 2);
        items.at(1)->setParam7(80);
        QTRY_COMPARE(service->missionExecution().value("state").toString(), QStringLiteral("invalidated"));
    }
    else
    {
        service->cancelMissionExecution(initial.value("requestId").toString());
        if (change == QStringLiteral("replacement"))
        {
            service->prepareMissionExecution(_vehicle);
        }
    }
    const QVariantMap before = service->missionExecution();
    const QJsonObject repeated = _immediateToolResult(controller, "prepare_mission_execution")
                                     .value("data")
                                     .toObject()
                                     .value("execution")
                                     .toObject();
    QCOMPARE(service->missionExecution(), before);
    QCOMPARE(repeated.value("requestId"), initial.value("requestId"));
    QCOMPARE(repeated.value("missionPlan"), initial.value("missionPlan"));
    QCOMPARE(repeated.value("expiresAtUtc"), initial.value("expiresAtUtc"));
    QVERIFY(repeated.value("state").toString() != QStringLiteral("awaiting_confirmation"));
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
    service->cancelMissionExecution(before.value("requestId").toString());
    controller._setBusy(false);
    controller._clearPendingChatState();
}

void AIDiagnosticControllerTest::_settingsCompatibilityAlias_test()
{
    QCOMPARE(QString::fromLatin1(AIAssistantSettings::settingsGroup), QStringLiteral("AIConsole"));
    SettingsManager *settingsManager = SettingsManager::instance();
    QVERIFY(settingsManager->aiAssistantSettings());
    QCOMPARE(settingsManager->aiAssistantSettings(), settingsManager->aiConsoleSettings());
}

void AIDiagnosticControllerTest::_freshAIConnectionIsEmpty()
{
    AIAssistantSettings fresh_settings;
    QCOMPARE(fresh_settings.providerPreset()->rawValue().toInt(), int(AIProviderPreset::Custom));
    QVERIFY(fresh_settings.endpointUrl()->rawValueString().isEmpty());
    QVERIFY(fresh_settings.modelName()->rawValueString().isEmpty());
    QVERIFY(fresh_settings.apiKey()->rawValueString().isEmpty());

    auto *settings = SettingsManager::instance()->aiAssistantSettings();
    QVERIFY(settings);
    const QVariant old_provider = settings->providerPreset()->rawValue();
    const QVariant old_endpoint = settings->endpointUrl()->rawValue();
    const QVariant old_model = settings->modelName()->rawValue();
    const QVariant old_key = settings->apiKey()->rawValue();
    const auto restore = qScopeGuard(
        [&]
        {
            settings->providerPreset()->setRawValue(old_provider);
            settings->endpointUrl()->setRawValue(old_endpoint);
            settings->modelName()->setRawValue(old_model);
            settings->apiKey()->setRawValue(old_key);
        });
    QVERIFY(settings->clearConnectionSettings());
    AIDiagnosticController controller;
    QVERIFY(!controller.configured());

    QQmlEngine engine;
    engine.addImportPath(QStringLiteral("qrc:/qml"));
    QQmlComponent component(&engine,
                            QUrl(QStringLiteral("qrc:/qml/QGroundControl/AppSettings/AIAssistantSettings.qml")));
    QVERIFY2(component.isReady(), qPrintable(component.errorString()));
    QScopedPointer<QObject> page(component.create());
    QVERIFY2(page, qPrintable(component.errorString()));
    QVERIFY(page->findChild<QObject *>(QStringLiteral("clearAIConnectionButton")));
    QVERIFY(!controller.configured());
    QVERIFY(settings->endpointUrl()->rawValueString().isEmpty());
    QVERIFY(settings->modelName()->rawValueString().isEmpty());
    QVERIFY(settings->apiKey()->rawValueString().isEmpty());
}

void AIDiagnosticControllerTest::_clearAIConnectionSettings()
{
    auto *settings = SettingsManager::instance()->aiAssistantSettings();
    QVERIFY(settings);
    const QVariant old_provider = settings->providerPreset()->rawValue();
    const QVariant old_endpoint = settings->endpointUrl()->rawValue();
    const QVariant old_model = settings->modelName()->rawValue();
    const QVariant old_key = settings->apiKey()->rawValue();
    const QVariant old_postflight = settings->postflightAnalysisEnabled()->rawValue();
    const auto restore = qScopeGuard(
        [&]
        {
            settings->providerPreset()->setRawValue(old_provider);
            settings->endpointUrl()->setRawValue(old_endpoint);
            settings->modelName()->setRawValue(old_model);
            settings->apiKey()->setRawValue(old_key);
            settings->postflightAnalysisEnabled()->setRawValue(old_postflight);
        });
    AIDiagnosticController controller;
    settings->providerPreset()->setRawValue(int(AIProviderPreset::Custom));
    settings->providerPreset()->setRawValue(int(AIProviderPreset::DeepSeek));
    QVERIFY(controller.configured());
    settings->apiKey()->setRawValue(QStringLiteral("test-key-for-reset"));
    settings->postflightAnalysisEnabled()->setRawValue(false);
    QSettings saved;
    saved.beginGroup(QString::fromLatin1(AIAssistantSettings::settingsGroup));
    saved.sync();
    QCOMPARE(saved.value(QStringLiteral("apiKey")).toString(), QStringLiteral("test-key-for-reset"));

    QVERIFY(settings->clearConnectionSettings());
    QVERIFY(!controller.configured());
    saved.sync();
    QCOMPARE(saved.status(), QSettings::NoError);
    QCOMPARE(saved.value(QStringLiteral("providerPreset")).toInt(), int(AIProviderPreset::Custom));
    for (const QString &name : {QStringLiteral("endpointUrl"), QStringLiteral("modelName"), QStringLiteral("apiKey")})
    {
        QVERIFY(saved.contains(name));
        QVERIFY(saved.value(name).toString().isEmpty());
    }
    QVERIFY(!settings->postflightAnalysisEnabled()->rawValue().toBool());
    QVERIFY(!saved.value(QStringLiteral("postflightAnalysisEnabled")).toBool());
    QVERIFY(settings->clearConnectionSettings());

    // Configuring the service again still persists values and enables the controller.
    settings->providerPreset()->setRawValue(int(AIProviderPreset::DeepSeek));
    settings->apiKey()->setRawValue(QStringLiteral("replacement-test-key"));
    QVERIFY(controller.configured());
    saved.sync();
    QCOMPARE(saved.value(QStringLiteral("apiKey")).toString(), QStringLiteral("replacement-test-key"));
    AIDiagnosticController reopened_controller;
    QVERIFY(reopened_controller.configured());
}

void AIDiagnosticControllerTest::_contextSchemaWithoutVehicle_test()
{
    const QJsonObject context = AIDiagnosticContextBuilder::buildContext(
        nullptr,
        QJsonObject{{QStringLiteral("provider"), QStringLiteral("px4")}},
        QStringLiteral("listener vehicle_status 1"),
        true);

    QCOMPARE(context.value(QStringLiteral("schemaVersion")).toInt(), 1);
    QCOMPARE(context.value(QStringLiteral("source")).toString(), QStringLiteral("QGroundControl AI Flight Diagnostics"));
    QVERIFY(!context.value(QStringLiteral("timestampUtc")).toString().isEmpty());
    QCOMPARE(context.value(QStringLiteral("activeVehicle")).toBool(), false);
    QCOMPARE(context.value(QStringLiteral("firmware")).toObject().value(QStringLiteral("supported")).toBool(), false);
    QVERIFY(context.contains(QStringLiteral("core")));
    QVERIFY(context.contains(QStringLiteral("sysStatusSensorInfo")));
    QVERIFY(context.contains(QStringLiteral("healthAndArmingCheckReport")));
    QVERIFY(context.contains(QStringLiteral("linkStatus")));
    QVERIFY(context.contains(QStringLiteral("factGroups")));
    QVERIFY(context.contains(QStringLiteral("batteries")));
    QVERIFY(context.contains(QStringLiteral("px4DiagnosticEvidence")));
    const QJsonObject attachment = context.value(QStringLiteral("consoleAttachment")).toObject();
    QCOMPARE(attachment.value(QStringLiteral("available")).toBool(), true);
    QCOMPARE(attachment.value(QStringLiteral("truncated")).toBool(), true);
    QCOMPARE(attachment.value(QStringLiteral("text")).toString(), QStringLiteral("listener vehicle_status 1"));
}

void AIDiagnosticControllerTest::_responseLanguagePolicy_test()
{
    AIDiagnosticController controller;
    const QString policy = controller._responseLanguagePolicy();

    QVERIFY(policy.contains(QStringLiteral("latest user question")));
    QVERIFY(policy.contains(QStringLiteral("Reply in Chinese")));
    QVERIFY(policy.contains(QStringLiteral("reply in English")));
    QVERIFY(policy.contains(QStringLiteral("explicit request")));
    QVERIFY(policy.contains(QStringLiteral("dominant natural language")));
    QVERIFY(policy.contains(QStringLiteral("ignoring PX4 identifiers")));
    QVERIFY(policy.contains(QStringLiteral("QGroundControl UI locale")));
    QVERIFY(policy.contains(QStringLiteral("chat history")));
    QVERIFY(policy.contains(QStringLiteral("account-level preferences")));

    const QString standardPrompt = controller._standardSystemPrompt();
    QCOMPARE(standardPrompt.count(policy), 1);
    QVERIFY(!standardPrompt.contains(QStringLiteral("Answer in the user's language")));
}

void AIDiagnosticControllerTest::_providerPresetAndEndpointNormalization_test()
{
    // A bare base URL must be completed to the chat completions route: pasting only
    // the host used to produce an opaque HTTP failure instead of a usable request.
    QCOMPARE(AIProviderPreset::normalizedEndpointUrl(QStringLiteral("https://api.deepseek.com")),
             QStringLiteral("https://api.deepseek.com/v1/chat/completions"));
    QCOMPARE(AIProviderPreset::normalizedEndpointUrl(QStringLiteral("https://api.deepseek.com/")),
             QStringLiteral("https://api.deepseek.com/v1/chat/completions"));
    QCOMPARE(AIProviderPreset::normalizedEndpointUrl(QStringLiteral("  https://api.deepseek.com  ")),
             QStringLiteral("https://api.deepseek.com/v1/chat/completions"));
    QCOMPARE(AIProviderPreset::normalizedEndpointUrl(QStringLiteral("https://host/v1")),
             QStringLiteral("https://host/v1/chat/completions"));
    QCOMPARE(AIProviderPreset::normalizedEndpointUrl(QStringLiteral("https://dashscope.aliyuncs.com/compatible-mode")),
             QStringLiteral("https://dashscope.aliyuncs.com/compatible-mode/v1/chat/completions"));

    // A complete route is left alone.
    QCOMPARE(AIProviderPreset::normalizedEndpointUrl(QStringLiteral("https://host/v1/chat/completions")),
             QStringLiteral("https://host/v1/chat/completions"));
    QCOMPARE(AIProviderPreset::normalizedEndpointUrl(QStringLiteral("https://host/v1/chat/completions/")),
             QStringLiteral("https://host/v1/chat/completions"));

    QVERIFY(AIProviderPreset::normalizedEndpointUrl(QString()).isEmpty());
    QVERIFY(AIProviderPreset::normalizedEndpointUrl(QStringLiteral("   ")).isEmpty());

    // Presets carry a base URL, a route and a suggested model.
    QCOMPARE(AIProviderPreset::endpointUrl(AIProviderPreset::DeepSeek),
             QStringLiteral("https://api.deepseek.com/v1/chat/completions"));
    QCOMPARE(AIProviderPreset::defaultModel(AIProviderPreset::DeepSeek), QStringLiteral("deepseek-chat"));
    QCOMPARE(AIProviderPreset::endpointUrl(AIProviderPreset::Ollama),
             QStringLiteral("http://127.0.0.1:11434/v1/chat/completions"));
    QCOMPARE(AIProviderPreset::endpointUrl(AIProviderPreset::QwenDashScope),
             QStringLiteral("https://dashscope.aliyuncs.com/compatible-mode/v1/chat/completions"));

    // Custom must never supply a value: it means the user owns the fields.
    QVERIFY(AIProviderPreset::endpointUrl(AIProviderPreset::Custom).isEmpty());
    QVERIFY(AIProviderPreset::defaultModel(AIProviderPreset::Custom).isEmpty());
    for (int i = 0; i < AIProviderPreset::PresetCount; i++) {
        QVERIFY(!AIProviderPreset::displayName(static_cast<AIProviderPreset::Preset>(i)).isEmpty());
    }
}

void AIDiagnosticControllerTest::_streamingDeltaAssembly_test()
{
    AIDiagnosticController controller;
    QSignalSpy deltaSpy(&controller, &AIDiagnosticController::answerDelta);

    // Content deltas accumulate and are surfaced to the page as they arrive.
    controller._resetStreamState();
    controller._handleSseLine(QByteArrayLiteral("data: {\"choices\":[{\"delta\":{\"content\":\"Hel\"}}]}"));
    controller._handleSseLine(QByteArrayLiteral("data: {\"choices\":[{\"delta\":{\"content\":\"lo\"}}]}"));
    // Keep-alive comments, unknown fields and the terminator must not add content.
    controller._handleSseLine(QByteArrayLiteral(": ping"));
    controller._handleSseLine(QByteArrayLiteral("event: message"));
    controller._handleSseLine(QByteArrayLiteral(""));
    controller._handleSseLine(QByteArrayLiteral("data: [DONE]"));
    QCOMPARE(controller._streamContent, QStringLiteral("Hello"));
    QCOMPARE(deltaSpy.count(), 2);
    QVERIFY(controller._streamDetected);
    QVERIFY(controller._streamToolCalls.isEmpty());

    // Tool calls arrive as fragments and must be concatenated per index.
    controller._resetStreamState();
    controller._handleSseLine(QByteArrayLiteral(
        "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"call_1\",\"type\":\"function\",\"function\":{\"name\":\"get_battery\"}}]}}]}"));
    controller._handleSseLine(QByteArrayLiteral(
        "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"function\":{\"arguments\":\"{\\\"param\\\":\"}}]}}]}"));
    controller._handleSseLine(QByteArrayLiteral(
        "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"function\":{\"arguments\":\"\\\"BATT_CAPACITY\\\"}\"}}]}}]}"));

    QCOMPARE(controller._streamToolCalls.size(), 1);
    const QJsonObject toolCall = controller._streamToolCalls.at(0).toObject();
    QCOMPARE(toolCall.value(QStringLiteral("id")).toString(), QStringLiteral("call_1"));
    QCOMPARE(toolCall.value(QStringLiteral("type")).toString(), QStringLiteral("function"));
    const QJsonObject function = toolCall.value(QStringLiteral("function")).toObject();
    QCOMPARE(function.value(QStringLiteral("name")).toString(), QStringLiteral("get_battery"));
    QCOMPARE(function.value(QStringLiteral("arguments")).toString(), QStringLiteral("{\"param\":\"BATT_CAPACITY\"}"));

    // Two concurrent tool calls keep separate accumulation slots.
    controller._resetStreamState();
    controller._handleSseLine(QByteArrayLiteral(
        "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"a\",\"function\":{\"name\":\"first\",\"arguments\":\"{}\"}}]}}]}"));
    controller._handleSseLine(QByteArrayLiteral(
        "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":1,\"id\":\"b\",\"function\":{\"name\":\"second\",\"arguments\":\"{}\"}}]}}]}"));
    QCOMPARE(controller._streamToolCalls.size(), 2);
    QCOMPARE(controller._streamToolCalls.at(1).toObject().value(QStringLiteral("function")).toObject()
                 .value(QStringLiteral("name")).toString(), QStringLiteral("second"));

    // An error object inside the stream is captured rather than silently dropped.
    controller._resetStreamState();
    controller._handleSseLine(QByteArrayLiteral("data: {\"error\":{\"message\":\"quota exceeded\"}}"));
    QCOMPARE(controller._streamErrorText, QStringLiteral("quota exceeded"));

    // Malformed JSON is ignored instead of aborting the stream.
    controller._resetStreamState();
    controller._handleSseLine(QByteArrayLiteral("data: {not json"));
    QVERIFY(controller._streamContent.isEmpty());
    QVERIFY(controller._streamToolCalls.isEmpty());
    QVERIFY(controller._streamErrorText.isEmpty());
}

void AIDiagnosticControllerTest::_px4ProviderBoundaryAndPolicy_test()
{
    PX4DiagnosticProvider provider;
    Vehicle px4Vehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    Vehicle ardupilotVehicle(MAV_AUTOPILOT_ARDUPILOTMEGA, MAV_TYPE_QUADROTOR);

    QVERIFY(provider.supportsVehicle(&px4Vehicle));
    QVERIFY(!provider.supportsVehicle(&ardupilotVehicle));
    QVERIFY(provider.unsupportedReason(&ardupilotVehicle).contains(QStringLiteral("PX4")));
    QVERIFY(!provider.supportsVehicle(nullptr));

    QVERIFY(provider.isSafeParameterName(QStringLiteral("EKF2_EV_CTRL")));
    QVERIFY(!provider.isSafeParameterName(QStringLiteral("EKF2_EV_CTRL; reboot")));
    QVERIFY(provider.isWhitelistedConsoleCommand(QStringLiteral("param show EKF2_EV_CTRL")));
    QVERIFY(!provider.isWhitelistedConsoleCommand(QStringLiteral("param set EKF2_EV_CTRL 15")));
    QVERIFY(!provider.isWhitelistedConsoleCommand(QStringLiteral("reboot")));
    QVERIFY(provider.isSafeMavlinkMessageId(MAVLINK_MSG_ID_SYS_STATUS));
    QVERIFY(!provider.isSafeMavlinkMessageId(MAVLINK_MSG_ID_COMMAND_LONG));

    const QList<PX4DiagnosticProvider::AutomaticToolRequest> visionRequests =
        provider.automaticToolsForQuestion(QStringLiteral("检查外部视觉 VIO 是否输入并融合"), 3);
    QCOMPARE(visionRequests.size(), 3);
    QCOMPARE(visionRequests.at(0).kind, PX4DiagnosticProvider::AutomaticToolRequest::Kind::SensorStatus);
    QCOMPARE(visionRequests.at(1).kind, PX4DiagnosticProvider::AutomaticToolRequest::Kind::SensorStatus);
    QCOMPARE(visionRequests.at(2).kind, PX4DiagnosticProvider::AutomaticToolRequest::Kind::Parameter);
    QCOMPARE(visionRequests.at(2).value, QStringLiteral("EKF2_EV_CTRL"));
}

void AIDiagnosticControllerTest::_vehicleSwitchAndStaleEventIsolation_test()
{
    AIDiagnosticController controller;
    Vehicle firstVehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    Vehicle secondVehicle(MAV_AUTOPILOT_PX4, MAV_TYPE_QUADROTOR);
    QSignalSpy clearedSpy(&controller, &AIDiagnosticController::conversationCleared);

    controller._bindRequestVehicle(&firstVehicle);
    controller._busy = true;
    const quint64 requestGeneration = controller._requestGeneration;

    controller._activeVehicleChanged(&secondVehicle);

    QVERIFY(!controller.busy());
    QVERIFY(controller._requestVehicle.isNull());
    QVERIFY(controller._requestGeneration > requestGeneration);
    QVERIFY(!controller.pendingActionAvailable());
    QCOMPARE(clearedSpy.count(), 1);

    controller.clearConversation();
}

void AIDiagnosticControllerTest::_externalVisionInputPresentButNotConfigured_test()
{
    PX4ExternalVisionSnapshot snapshot;
    snapshot.sysStatusAvailable = true;
    snapshot.sysStatusPresent = true;
    snapshot.parameterManagerReady = true;
    snapshot.evCtrlAvailable = true;
    snapshot.evCtrl = 0;

    const QJsonObject snapshotEvidence = PX4DiagnosticEvidence::externalVisionSnapshot(snapshot);
    const QJsonObject configuration = externalVision(snapshotEvidence).value(QStringLiteral("configuration")).toObject();
    QCOMPARE(configuration.value(QStringLiteral("state")).toString(), QStringLiteral("confirmed"));
    const QJsonObject configurationObservations = configuration.value(QStringLiteral("observations")).toObject();
    QCOMPARE(configurationObservations.value(QStringLiteral("ekf2EvCtrl")).toInt(), 0);
    QCOMPARE(configurationObservations.value(QStringLiteral("horizontalPositionFusionEnabled")).toBool(), false);

    const QString output = QStringLiteral(
        "TOPIC: vehicle_visual_odometry\n"
        " vehicle_visual_odometry\n"
        "\ttimestamp: 209174792 (0.082695 seconds ago)\n"
        "\tposition: [-0.00160, -0.00052, 0.00079]\n"
        "\tq: [0.99999, -0.00236, -0.00163, -0.00040]\n"
        "\tvelocity: [nan, nan, nan]\n");
    const QJsonObject consoleEvidence = PX4DiagnosticEvidence::externalVisionConsoleEvidence(
        PX4DiagnosticEvidence::externalVisionConsoleCommands().at(0), output, false);
    const QJsonObject input = externalVision(consoleEvidence).value(QStringLiteral("input")).toObject();
    QCOMPARE(input.value(QStringLiteral("state")).toString(), QStringLiteral("confirmed"));
    const QJsonObject inputObservations = input.value(QStringLiteral("observations")).toObject();
    QCOMPARE(inputObservations.value(QStringLiteral("positionState")).toString(), QStringLiteral("confirmed"));
    QCOMPARE(inputObservations.value(QStringLiteral("quaternionState")).toString(), QStringLiteral("confirmed"));
    QCOMPARE(inputObservations.value(QStringLiteral("velocityProvided")).toBool(), true);
    QCOMPARE(inputObservations.value(QStringLiteral("velocityState")).toString(), QStringLiteral("invalid"));
    QVERIFY(!inputObservations.contains(QStringLiteral("rateHz")));
}

void AIDiagnosticControllerTest::_externalVisionFusionControl_test()
{
    const QString output = QStringLiteral(
        "TOPIC: estimator_status_flags\n"
        " estimator_status_flags\n"
        "\tcs_ev_pos: true\n"
        "\tcs_ev_vel: false\n"
        "\tcs_ev_yaw: true\n"
        "\tcs_ev_hgt: false\n");
    const QJsonObject evidence = PX4DiagnosticEvidence::externalVisionConsoleEvidence(
        PX4DiagnosticEvidence::externalVisionConsoleCommands().at(1), output, false);
    const QJsonObject fusion = externalVision(evidence).value(QStringLiteral("fusionControl")).toObject();
    QCOMPARE(fusion.value(QStringLiteral("state")).toString(), QStringLiteral("confirmed"));
    const QJsonObject observations = fusion.value(QStringLiteral("observations")).toObject();
    QCOMPARE(observations.value(QStringLiteral("cs_ev_pos")).toBool(), true);
    QCOMPARE(observations.value(QStringLiteral("cs_ev_vel")).toBool(), false);
    QCOMPARE(observations.value(QStringLiteral("cs_ev_yaw")).toBool(), true);
    QCOMPARE(observations.value(QStringLiteral("cs_ev_hgt")).toBool(), false);
    QVERIFY(observations.value(QStringLiteral("semanticBoundary")).toString().contains(QStringLiteral("do not")));
}

void AIDiagnosticControllerTest::_externalVisionInvalidPayload_test()
{
    const QString output = QStringLiteral(
        "TOPIC: vehicle_visual_odometry\n"
        "\ttimestamp: 209174792 (0.082695 seconds ago)\n"
        "\tposition: [nan, nan, nan]\n"
        "\tq: [1.0, 0.0, 0.0, 0.0]\n");
    const QJsonObject evidence = PX4DiagnosticEvidence::externalVisionConsoleEvidence(
        PX4DiagnosticEvidence::externalVisionConsoleCommands().at(0), output, false);
    const QJsonObject input = externalVision(evidence).value(QStringLiteral("input")).toObject();
    QCOMPARE(input.value(QStringLiteral("state")).toString(), QStringLiteral("invalid"));
    QCOMPARE(input.value(QStringLiteral("observations")).toObject().value(QStringLiteral("positionState")).toString(), QStringLiteral("invalid"));
}

void AIDiagnosticControllerTest::_externalVisionUnavailableAndUnknown_test()
{
    const QJsonObject unavailableEvidence = PX4DiagnosticEvidence::externalVisionConsoleEvidence(
        PX4DiagnosticEvidence::externalVisionConsoleCommands().at(0),
        QStringLiteral("nsh: listener: topic vehicle_visual_odometry not found\n"), false);
    QCOMPARE(externalVision(unavailableEvidence).value(QStringLiteral("input")).toObject().value(QStringLiteral("state")).toString(), QStringLiteral("unavailable"));

    const QJsonObject unknownEvidence = PX4DiagnosticEvidence::externalVisionConsoleEvidence(
        PX4DiagnosticEvidence::externalVisionConsoleCommands().at(1),
        QStringLiteral("TOPIC: estimator_status_flags\n"), false);
    QCOMPARE(externalVision(unknownEvidence).value(QStringLiteral("fusionControl")).toObject().value(QStringLiteral("state")).toString(), QStringLiteral("unknown"));

    const QJsonObject timedOutEvidence = PX4DiagnosticEvidence::externalVisionConsoleEvidence(
        PX4DiagnosticEvidence::externalVisionConsoleCommands().at(0), QString(), false);
    QCOMPARE(externalVision(timedOutEvidence).value(QStringLiteral("input")).toObject().value(QStringLiteral("state")).toString(), QStringLiteral("unknown"));

    const QJsonObject rejectedEvidence = PX4DiagnosticEvidence::externalVisionUnavailableEvidence(
        PX4DiagnosticEvidence::externalVisionConsoleCommands().at(1), QStringLiteral("Vehicle communication is currently lost."));
    QCOMPARE(externalVision(rejectedEvidence).value(QStringLiteral("fusionControl")).toObject().value(QStringLiteral("state")).toString(), QStringLiteral("unavailable"));

    PX4ExternalVisionSnapshot snapshot;
    const QJsonObject snapshotEvidence = PX4DiagnosticEvidence::externalVisionSnapshot(snapshot);
    QCOMPARE(externalVision(snapshotEvidence).value(QStringLiteral("configuration")).toObject().value(QStringLiteral("state")).toString(), QStringLiteral("unavailable"));
}

void AIDiagnosticControllerTest::_externalVisionRoutingAndSafety_test()
{
    QVERIFY(PX4DiagnosticEvidence::isExternalVisionQuestion(QStringLiteral("有外部视觉 VIO 数据吗？")));
    QVERIFY(PX4DiagnosticEvidence::isExternalVisionQuestion(QStringLiteral("Check vehicle_visual_odometry")));
    QVERIFY(!PX4DiagnosticEvidence::isExternalVisionQuestion(QStringLiteral("GPS 是否锁定？")));

    const QStringList commands = PX4DiagnosticEvidence::externalVisionConsoleCommands();
    QCOMPARE(commands.size(), 3);
    QCOMPARE(commands.at(0), QStringLiteral("listener vehicle_visual_odometry 1"));
    QCOMPARE(commands.at(1), QStringLiteral("listener estimator_status_flags 1"));
    QCOMPARE(commands.at(2), QStringLiteral("param show EKF2_EV_CTRL"));

    QCOMPARE(static_cast<int>(PX4DiagnosticEvidence::consoleQueryAvailability(true, false, false)), static_cast<int>(PX4DiagnosticEvidence::ConsoleQueryAvailability::ArmedOrFlying));
    QCOMPARE(static_cast<int>(PX4DiagnosticEvidence::consoleQueryAvailability(false, true, false)), static_cast<int>(PX4DiagnosticEvidence::ConsoleQueryAvailability::ArmedOrFlying));
    QCOMPARE(static_cast<int>(PX4DiagnosticEvidence::consoleQueryAvailability(false, false, true)), static_cast<int>(PX4DiagnosticEvidence::ConsoleQueryAvailability::CommunicationLost));
    QCOMPARE(static_cast<int>(PX4DiagnosticEvidence::consoleQueryAvailability(false, false, false)), static_cast<int>(PX4DiagnosticEvidence::ConsoleQueryAvailability::Allowed));

    PX4ExternalVisionSnapshot snapshot;
    snapshot.sysStatusAvailable = true;
    snapshot.sysStatusEnabled = false;
    const QJsonObject snapshotEvidence = PX4DiagnosticEvidence::externalVisionSnapshot(snapshot);
    const QJsonObject sysStatus = externalVision(snapshotEvidence).value(QStringLiteral("sysStatus")).toObject();
    QVERIFY(sysStatus.value(QStringLiteral("observations")).toObject().value(QStringLiteral("semanticBoundary")).toString().contains(QStringLiteral("do not prove")));
}
