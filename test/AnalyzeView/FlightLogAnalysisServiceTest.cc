/**
 * @file FlightLogAnalysisServiceTest.cc
 * @brief Verify log association, isolated model inputs and frozen mission provenance.
 * @author Original contributors: see Git history; Codex (M6 provenance assertions)
 * @date 2026-11-13 (M6 provenance assertions)
 * @ingroup AnalyzeViewTest
 */
#include "FlightLogAnalysisServiceTest.h"
#include "FlightLogAnalysisService.h"
#include "AIAssistantSettings.h"
#include "Fact.h"
#include "SettingsManager.h"
#include <QtCore/QFile>
#include <QtCore/QDir>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QScopeGuard>
#include <QtCore/QScopedPointer>
#include <QtCore/QTemporaryDir>
#include <QtCore/QRegularExpression>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QTcpSocket>
#include <QtNetwork/QHostAddress>
#include <QtQml/QQmlComponent>
#include <QtQml/QQmlEngine>
#include <QtGui/QImage>
#include <QtQuick/QQuickItem>
#include <QtQuick/QQuickWindow>
#include <QtTest/QTest>

namespace {
QVariantMap flight()
{
    return {{"createdAtUtc", "2026-11-10T01:00:00.000Z"}, {"endedAtUtc", "2026-11-10T01:03:00.000Z"}};
}
QVariantMap log(uint id, uint size, const QString &time = "2026-11-10T01:02:00.000Z")
{
    return {{"id", id}, {"size", size}, {"timeUtc", time}};
}
}

void FlightLogAnalysisServiceTest::_logMatchingUsesChangesAndFlightWindow()
{
    const QVariantList before{log(1, 100)};
    const QVariantList after{log(1, 100), log(2, 1000), log(3, 2000, "2026-11-09T01:02:00.000Z")};
    const auto candidates = FlightLogAnalysisService::matchingLogs(before, true, after, flight());
    QCOMPARE(candidates.size(), 1);
    QCOMPARE(candidates.first().toMap().value("id").toUInt(), 2u);
    const auto growing = FlightLogAnalysisService::matchingLogs(before, true, {log(1, 200)}, flight());
    QCOMPARE(growing.size(), 1);
}

void FlightLogAnalysisServiceTest::_ambiguousLogsAreNotResolvedByNewestId()
{
    const auto candidates = FlightLogAnalysisService::matchingLogs({}, true, {log(5, 1000), log(6, 1000)}, flight());
    QCOMPARE(candidates.size(), 2);
    const auto noBaseline = FlightLogAnalysisService::matchingLogs({}, false, {log(5, 1000), log(6, 1000)}, flight());
    QCOMPARE(noBaseline.size(), 2);
}

void FlightLogAnalysisServiceTest::_unmatchedClockNeedsSelection()
{
    const QVariantList logs{log(1, 2000, "1970-01-01T00:00:00.000Z")};
    QVERIFY(FlightLogAnalysisService::matchingLogs({}, false, logs, flight()).isEmpty());
    QCOMPARE(FlightLogAnalysisService::matchingLogs({}, true, logs, flight()).size(), 1);
    QVERIFY(FlightLogAnalysisService::matchingLogs({}, true, {log(1, 0)}, flight()).isEmpty());
}

void FlightLogAnalysisServiceTest::_panelLoads()
{
    FlightLogAnalysisService service(nullptr);
    QQmlEngine engine;
    engine.addImportPath(QStringLiteral("qrc:/qml"));
    QQmlComponent component(&engine, QUrl("qrc:/qml/QGroundControl/AnalyzeView/AIFlightLogAnalysisPanel.qml"));
    QTRY_VERIFY_WITH_TIMEOUT(component.status() != QQmlComponent::Loading, 5000);
    QVERIFY2(component.isReady(), qPrintable(component.errorString()));
    QScopedPointer<QObject> panel(component.create());
    QVERIFY2(panel, qPrintable(component.errorString()));
    service._current = {{"state", "completed"}, {"flightId", "flight-postflight-ui-test"},
        {"statusText", "飞后日志分析完成，AI 报告已保存到本地。"},
        {"flightReviewUrl", "http://127.0.0.1:12345/plot_app?log=test"},
        {"directoryUrl", "file:///C:/FlightReports/test"}, {"analysisFileUrl", "file:///C:/FlightReports/test/analysis.json"},
        {"reportText", "飞行报告（界面测试数据）\n电池电压最低 14.8 V，日志中未观察到电池 warning。\n航线最近线段距离最大 3.2 m。此处为二维几何对比，未匹配当前执行航段。\nGPS 数据缺失，无法判断本次定位质量。"}};
    panel->setProperty("service", QVariant::fromValue(&service));
    auto *visual = qobject_cast<QQuickItem*>(panel.data());
    QVERIFY(visual);
    QQuickWindow window;
    visual->setParentItem(window.contentItem());
    window.resize(360, 850);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    for (int width : {360, 640}) {
        window.resize(width, 850);
        visual->setWidth(width);
        QTest::qWait(100);
        visual->setHeight(visual->implicitHeight());
        QVERIFY(visual->height() > 200 && visual->height() <= window.height());
        auto *report = visual->findChild<QQuickItem*>("postflightAIReport");
        QVERIFY(report && report->isVisible());
        QVERIFY(report->width() < width);
        const QString output = qEnvironmentVariable("QGC_UNITTEST_OUTPUT");
        if (!output.isEmpty()) {
            QTest::qWait(50);
            QVERIFY(window.grabWindow().save(QDir(output).filePath(QStringLiteral("postflight-report-%1.png").arg(width))));
        }
    }
}

void FlightLogAnalysisServiceTest::_analysisToAIAndLocalReport()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString logPath = directory.filePath("sample.ulg");
    QFile logFile(logPath);
    QVERIFY(logFile.open(QIODevice::WriteOnly));
    logFile.write("ULog-upload-test");
    logFile.close();
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    auto *settings = SettingsManager::instance()->aiAssistantSettings();
    const QVariant oldUrl = settings->endpointUrl()->rawValue(), oldModel = settings->modelName()->rawValue(), oldKey = settings->apiKey()->rawValue();
    const auto restore = qScopeGuard([&] {
        settings->endpointUrl()->setRawValue(oldUrl);
        settings->modelName()->setRawValue(oldModel);
        settings->apiKey()->setRawValue(oldKey);
    });
    const QString base = QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort());
    settings->endpointUrl()->setRawValue(base+"/v1/chat/completions");
    settings->modelName()->setRawValue("local-test");
    settings->apiKey()->setRawValue(QString());
    QMap<QTcpSocket*, QByteArray> buffers;
    QJsonObject modelRequest;
    QByteArray analysisRequest;
    QString responseFlightId = QStringLiteral("pipeline-test");
    int analysisCalls = 0;
    connect(&server, &QTcpServer::newConnection, &server, [&] {
        auto *socket = server.nextPendingConnection();
        connect(socket, &QTcpSocket::readyRead, &server, [&, socket] {
            auto &buffer = buffers[socket];
            buffer += socket->readAll();
            const qsizetype headerEnd = buffer.indexOf("\r\n\r\n");
            if (headerEnd < 0) return;
            const auto match = QRegularExpression("(?im)^Content-Length:\\s*(\\d+)").match(QString::fromLatin1(buffer.left(headerEnd)));
            if (!match.hasMatch()) return;
            const int length = match.captured(1).toInt();
            if (buffer.size() < headerEnd+4+length) return;
            const QByteArray body = buffer.mid(headerEnd+4, length);
            QJsonObject response;
            if (buffer.startsWith("POST /api/v1/analyze ")) {
                ++analysisCalls;
                analysisRequest = body;
                response = {{"format", "qgc-ulog-analysis"}, {"schemaVersion", 1}, {"flightId", responseFlightId},
                    {"source", QJsonObject{{"logId", "test-log"}}},
                    {"flightReview", QJsonObject{{"plotUrl", "/plot_app?log=test-log"}}},
                    {"parameters", QJsonObject{{"initialValues", QJsonObject{{"EXAMPLE", 1}}}}},
                    {"metrics", QJsonObject{{"batteryVoltage", 15.5}}}};
            } else {
                modelRequest = QJsonDocument::fromJson(body).object();
                response = {{"choices", QJsonArray{QJsonObject{{"message", QJsonObject{{"content", "已基于 ULog 数值生成测试报告。"}}}}}}};
            }
            const QByteArray payload = QJsonDocument(response).toJson(QJsonDocument::Compact);
            socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: "
                          + QByteArray::number(payload.size())+"\r\n\r\n"+payload);
            socket->disconnectFromHost();
            buffers.remove(socket);
        });
    });
    FlightLogAnalysisService service(nullptr);
    QJsonArray many_items;
    for (int index = 0; index < 50; ++index)
    {
        many_items.append(QJsonObject{{"sequenceNumber", index}, {"command", 16}});
    }
    service._job.session = {
        {"flightId", "pipeline-test"},
        {"requestId", "human-confirmed-request"},
        {"monitoringTopics", QStringList{"gps", "route"}},
        {"routeContentHash", "frozen-route-test"},
        {"routeReferenceValid", true},
        {"mission", QJsonObject{{"items", many_items}}.toVariantMap()},
        {"missionUpload", QVariantMap{{"uploadId", "verified-upload-test"},
                                      {"draftId", "frozen-draft"},
                                      {"revision", 3},
                                      {"verified", true},
                                      {"readbackComplete", true}}},
        {"returnSetting", QVariantMap{{"parameterName", "RTL_RETURN_ALT"}, {"requestedValue", 10.0}}},
        {"followup", QVariantMap{{"aiState", "ended"},
                                 {"events", QVariantList{}},
                                 {"explanations", QVariantList{QVariantMap{{"text", "UNVERIFIED_MODEL_CLAIM"}}}}}}};
    service._current = {{"flightId", "pipeline-test"}, {"directory", directory.path()}, {"logPath", logPath}};
    service._backendUrl = QUrl(base);
    service._backendStorage = directory.path();
    service._upload();
    QTRY_COMPARE_WITH_TIMEOUT(service.current().value("state").toString(), QStringLiteral("completed"), 10000);
    QCOMPARE(analysisCalls, 1);
    QVERIFY(analysisRequest.contains("ULog-upload-test"));
    QVERIFY(analysisRequest.contains("pipeline-test"));
    QVERIFY(analysisRequest.contains("frozen-route-test"));
    QVERIFY(!modelRequest.contains("tools"));
    const QString evidence = modelRequest.value("messages").toArray().last().toObject().value("content").toString();
    QVERIFY(evidence.contains("15.5"));
    QVERIFY(!evidence.contains("initialValues"));
    QVERIFY(evidence.contains("qgc-frozen-flight-task-context"));
    QVERIFY(evidence.contains("frozen-route-test"));
    QVERIFY(evidence.contains("frozen-draft"));
    QVERIFY(evidence.contains("RTL_RETURN_ALT"));
    QVERIFY(!evidence.contains("UNVERIFIED_MODEL_CLAIM"));
    QFile ai_input(directory.filePath("ai_input.json"));
    QVERIFY(ai_input.open(QIODevice::ReadOnly));
    const QJsonObject task_context =
        QJsonDocument::fromJson(ai_input.readAll()).object().value("taskContext").toObject();
    QCOMPARE(task_context.value("flightId").toString(), QStringLiteral("pipeline-test"));
    QCOMPARE(task_context.value("monitoringTopics").toArray(), (QJsonArray{"gps", "route"}));
    QCOMPARE(task_context.value("mission").toObject().value("items").toArray().size(), 40);
    QCOMPARE(task_context.value("mission").toObject().value("omittedItems").toInt(), 10);
    QVERIFY(task_context.value("missionUpload").toObject().value("verified").toBool());
    QVERIFY(task_context.value("hasConfirmedTask").toBool());
    QCOMPARE(task_context.value("returnSetting").toObject().value("requestedValue").toDouble(), 10.0);
    QFile report(directory.filePath("report.md"));
    QVERIFY(report.open(QIODevice::ReadOnly));
    QCOMPARE(QString::fromUtf8(report.readAll()), QStringLiteral("已基于 ULog 数值生成测试报告。"));
    QFile saved(directory.filePath("analysis.json"));
    QVERIFY(saved.open(QIODevice::ReadOnly));
    QCOMPARE(QJsonDocument::fromJson(saved.readAll()).object().value("flightId").toString(), QStringLiteral("pipeline-test"));
    responseFlightId = QStringLiteral("different-flight");
    service._analysis = {};
    modelRequest = {};
    service._upload();
    QTRY_COMPARE_WITH_TIMEOUT(service.current().value("state").toString(), QStringLiteral("error"), 5000);
    QCOMPARE(analysisCalls, 2);
    QVERIFY(service._analysis.isEmpty());
    QVERIFY(modelRequest.isEmpty());
    // A later manual import must not inherit the preceding confirmed route or topic focus.
    QTemporaryDir imported_directory;
    QVERIFY(imported_directory.isValid());
    service._job.session = {{"flightId", "manual-import-test"}};
    service._current = {{"flightId", "manual-import-test"}, {"directory", imported_directory.path()}};
    service._analysis = {{"format", "qgc-ulog-analysis"}, {"flightId", "manual-import-test"}};
    service.generateAIReport();
    QTRY_COMPARE_WITH_TIMEOUT(service.current().value("state").toString(), QStringLiteral("completed"), 5000);
    QFile imported_input(imported_directory.filePath("ai_input.json"));
    QVERIFY(imported_input.open(QIODevice::ReadOnly));
    const QJsonObject imported_context =
        QJsonDocument::fromJson(imported_input.readAll()).object().value("taskContext").toObject();
    QVERIFY(!imported_context.value("hasConfirmedTask").toBool());
    QVERIFY(!imported_context.contains("monitoringTopics"));
    QVERIFY(imported_context.value("missionUpload").toObject().isEmpty());
    QVERIFY(!QJsonDocument(imported_context).toJson().contains("frozen-draft"));
}
