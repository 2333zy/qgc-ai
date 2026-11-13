/**
 * @file AIAssistantDockTest.cc
 * @brief Verify the retained AI side panel across resizing, collapse and flight/plan views.
 * @author Codex
 * @date 2026-11-11
 * @ingroup AnalyzeViewTest
 */
#include "AIAssistantDockTest.h"

#include "AIDiagnosticController.h"
#include "AppSettings.h"
#include "Fact.h"
#include "QGCCorePlugin.h"
#include "SettingsManager.h"
#include <QtCore/QDir>
#include <QtCore/QScopeGuard>
#include <QtCore/QPointer>
#include <QtGui/QImage>
#include <QtQml/QQmlApplicationEngine>
#include <QtQml/QQmlComponent>
#include <QtQml/QQmlEngine>
#include <QtQuick/QQuickItem>
#include <QtQuick/QQuickWindow>
#include <QtTest/QSignalSpy>
#include <QtTest/QTest>

namespace {
const QByteArray hostQml = R"(
import QtQuick
import QGroundControl.MainWindow
Item {
    width: 1280; height: 800
    Rectangle {
        objectName: "testWorkspace"
        anchors.left: parent.left; anchors.top: parent.top; anchors.bottom: parent.bottom
        anchors.right: dock.opened && !dock.overlayMode ? dock.left : parent.right
        color: "#24323d"
        Text { anchors.centerIn: parent; text: "Flight / Plan workspace"; color: "white" }
    }
    AIAssistantDock {
        id: dock
        anchors.right: parent.right; anchors.top: parent.top; anchors.bottom: parent.bottom
    }
}
)";

void saveScreenshot(QQuickWindow &window, const QString &name)
{
    const QString output = qEnvironmentVariable("QGC_UNITTEST_OUTPUT");
    if (!output.isEmpty()) QVERIFY(window.grabWindow().save(QDir(output).filePath(name)));
}
}

void AIAssistantDockTest::_resizeAndRetainConversation()
{
    QQmlEngine engine;
    engine.addImportPath(QStringLiteral("qrc:/qml"));
    QSignalSpy warnings(&engine, &QQmlEngine::warnings);
    QQmlComponent component(&engine);
    component.setData(hostQml, QUrl(QStringLiteral("qrc:/test/AIAssistantDockHost.qml")));
    QVERIFY2(component.isReady(), qPrintable(component.errorString()));
    QScopedPointer<QObject> host(component.create());
    QVERIFY2(host, qPrintable(component.errorString()));
    QQuickItem *visual = qobject_cast<QQuickItem*>(host.data());
    QVERIFY(visual);
    QQuickWindow window;
    visual->setParentItem(window.contentItem());
    window.resize(1280, 800);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto *dock = host->findChild<QQuickItem*>(QStringLiteral("aiAssistantDock"));
    auto *workspace = host->findChild<QQuickItem*>(QStringLiteral("testWorkspace"));
    QVERIFY(dock && workspace);
    QCOMPARE(dock->width(), 0.0);
    QVERIFY(!dock->property("assistant").value<QObject*>());
    dock->setProperty("preferredWidth", 500.0);
    dock->setProperty("opened", true);
    QTRY_VERIFY(dock->property("assistant").value<QObject*>());
    QPointer<QObject> assistant = dock->property("assistant").value<QObject*>();
    QCOMPARE(workspace->width() + dock->width(), visual->width());
    QVERIFY(workspace->width() >= dock->property("minimumWorkspaceWidth").toDouble());
    QObject *input = dock->findChild<QObject*>(QStringLiteral("aiQuestionInput"));
    QObject *transcript = dock->findChild<QObject*>(QStringLiteral("aiTranscript"));
    auto *controller = dock->findChild<AIDiagnosticController*>();
    QVERIFY(input && transcript && controller);
    const QString draft = QStringLiteral("帮我检查 GPS 是否异常");
    const QString answer = QStringLiteral("测试回复 <b>原文</b>，收起后继续保留。");
    input->setProperty("text", draft);
    emit controller->answerReady(answer);
    QVERIFY(transcript->property("text").toString().contains(answer));
    const QString transcriptBefore = transcript->property("text").toString();
    QTest::qWait(80);
    auto *handle = dock->findChild<QQuickItem*>(QStringLiteral("aiAssistantResizeHandle"));
    QVERIFY(handle);
    const QPoint start = handle->mapToScene(QPointF(handle->width() / 2, 200)).toPoint();
    const qreal widthBefore = dock->width();
    QTest::mousePress(&window, Qt::LeftButton, Qt::NoModifier, start);
    QTest::mouseMove(&window, start - QPoint(70, 0), 40);
    QTest::mouseRelease(&window, Qt::LeftButton, Qt::NoModifier, start - QPoint(70, 0));
    QTRY_VERIFY(dock->width() > widthBefore + 50);
    QCOMPARE(workspace->width() + dock->width(), visual->width());
    const qreal resizedWidth = dock->width();
    QObject *task_card = dock->findChild<QObject *>(QStringLiteral("aiCurrentTaskCard"));
    QVERIFY(task_card);
    QVERIFY(dock->findChild<QObject*>(QStringLiteral("missionReadinessStatus")));
    QVERIFY(!dock->findChild<QObject*>(QStringLiteral("runLocalPreflightButton")));
    QVERIFY(!dock->findChild<QObject*>(QStringLiteral("preflightCheckItem")));
    QVERIFY(!dock->findChild<QObject *>(QStringLiteral("aiFlightSessionPanel")));
    QVERIFY(!dock->findChild<QObject *>(QStringLiteral("aiFlightReportPanel")));
    const QVariantMap mission_execution = task_card->property("execution").toMap();
    QObject *close = dock->findChild<QObject*>(QStringLiteral("closeAIAssistantButton"));
    QVERIFY(close);
    QVERIFY(QMetaObject::invokeMethod(close, "clicked"));
    QCOMPARE(dock->width(), 0.0);
    QCOMPARE(workspace->width(), visual->width());
    QCOMPARE(dock->property("assistant").value<QObject*>(), assistant.data());
    QCOMPARE(task_card->property("execution").toMap(), mission_execution);
    // A streamed answer can continue while the retained panel is collapsed.
    emit controller->answerReady(QStringLiteral("隐藏期间收到的回复"));
    dock->setProperty("opened", true);
    QCOMPARE(dock->width(), resizedWidth);
    QCOMPARE(input->property("text").toString(), draft);
    QVERIFY(transcript->property("text").toString().startsWith(transcriptBefore));
    QVERIFY(transcript->property("text").toString().contains(QStringLiteral("隐藏期间收到的回复")));
    QTest::qWait(100);
    saveScreenshot(window, QStringLiteral("ai-dock-wide.png"));
    for (const auto &notification : warnings) {
        for (const auto &error : notification.first().value<QList<QQmlError>>()) {
            QVERIFY2(!error.url().fileName().startsWith(QStringLiteral("AI")), qPrintable(error.toString()));
        }
    }
}

void AIAssistantDockTest::_narrowLayoutAndWidthPersistence()
{
    QQmlEngine engine;
    engine.addImportPath(QStringLiteral("qrc:/qml"));
    QQmlComponent component(&engine);
    component.setData(hostQml, QUrl(QStringLiteral("qrc:/test/AIAssistantDockHost.qml")));
    QVERIFY2(component.isReady(), qPrintable(component.errorString()));
    QScopedPointer<QObject> host(component.create());
    QVERIFY2(host, qPrintable(component.errorString()));
    auto *visual = qobject_cast<QQuickItem *>(host.data());
    auto *dock = host->findChild<QQuickItem *>(QStringLiteral("aiAssistantDock"));
    QVERIFY(visual && dock);
    dock->setProperty("preferredWidth", 535.0);
    dock->setProperty("opened", true);
    QTRY_VERIFY(dock->property("assistant").value<QObject *>());
    auto *task_card = dock->findChild<QObject *>(QStringLiteral("aiCurrentTaskCard"));
    auto *conversation = dock->findChild<QQuickItem *>(QStringLiteral("aiConversationArea"));
    QVERIFY(task_card && conversation);
    task_card->setProperty(
        "execution",
        QVariantMap{
            {"requestId", "layout-test"},
            {"state", "blocked"},
            {"missionPlan",
             QVariantMap{{"summaryText", QStringLiteral("起飞后依次经过航点，完成任务后返航降落。\n").repeated(20)}}},
            {"reasons", QStringList{QStringLiteral("尚未连接飞机，请在任务详情中核对许可。\n").repeated(20)}}});
    QQuickWindow window;
    visual->setParentItem(window.contentItem());
    window.show();
    for (int width : {1280, 960, 640, 360})
    {
        visual->setWidth(width);
        window.resize(width, 800);
        QTest::qWait(120);
        QVERIFY(dock->width() <= width);
        const qreal MINIMUM_COMBINED_WIDTH =
            dock->property("minimumPanelWidth").toReal() + dock->property("minimumWorkspaceWidth").toReal();
        if (width < MINIMUM_COMBINED_WIDTH)
        {
            QVERIFY(dock->property("overlayMode").toBool());
            QCOMPARE(dock->width(), qreal(width));
        }
        else
        {
            QVERIFY(!dock->property("overlayMode").toBool());
            QVERIFY(width - dock->width() >= dock->property("minimumWorkspaceWidth").toDouble());
        }
        QObject *input = dock->findChild<QObject *>(QStringLiteral("aiQuestionInput"));
        QVERIFY(input);
        auto *item = qobject_cast<QQuickItem *>(input);
        QVERIFY(item);
        const QRectF inputRect(item->mapToScene(QPointF(0, 0)), item->size());
        QVERIFY2(inputRect.top() >= 0 && inputRect.bottom() <= visual->height() + 1,
                 qPrintable(QString::number(inputRect.bottom())));
        QVERIFY2(conversation->height() > visual->height() * 0.4, qPrintable(QString::number(conversation->height())));
        saveScreenshot(window, QStringLiteral("ai-dock-%1.png").arg(width));
    }
    // Resizing the main window and collapsing must not overwrite the user's width.
    QCOMPARE(dock->property("preferredWidth").toDouble(), 535.0);
    host.reset();
    QCoreApplication::processEvents();
    QScopedPointer<QObject> reopened(component.create());
    QVERIFY(reopened);
    auto *newDock = reopened->findChild<QObject *>(QStringLiteral("aiAssistantDock"));
    QVERIFY(newDock);
    QCOMPARE(newDock->property("preferredWidth").toDouble(), 535.0);
    QVERIFY(!newDock->property("opened").toBool());
}

void AIAssistantDockTest::_compactTaskStages()
{
    QQmlEngine engine;
    engine.addImportPath(QStringLiteral("qrc:/qml"));
    QSignalSpy warnings(&engine, &QQmlEngine::warnings);
    QQmlComponent component(&engine, QUrl("qrc:/qml/QGroundControl/AnalyzeView/AICurrentTaskCard.qml"));
    QVERIFY2(component.isReady(), qPrintable(component.errorString()));
    const QVariantMap EMPTY_MAP;
    QScopedPointer<QObject> object(component.createWithInitialProperties({{"execution", EMPTY_MAP},
                                                                          {"session", EMPTY_MAP},
                                                                          {"followup", EMPTY_MAP},
                                                                          {"draft", EMPTY_MAP},
                                                                          {"upload", EMPTY_MAP},
                                                                          {"analysis", EMPTY_MAP}}));
    QVERIFY2(object, qPrintable(component.errorString()));
    auto *card = qobject_cast<QQuickItem *>(object.data());
    QVERIFY(card);
    QQuickWindow window;
    card->setParentItem(window.contentItem());
    card->setWidth(360);
    window.resize(360, 600);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QCOMPARE(card->property("phase").toString(), QStringLiteral("idle"));
    QVERIFY(!card->isVisible());

    const QVariantMap DRAFT_DATA{{"draftId", "draft-test"},
                                 {"revision", 2},
                                 {"mission", QVariantMap{{"waypoints", QVariantList{EMPTY_MAP, EMPTY_MAP, EMPTY_MAP}},
                                                         {"default_altitude_m", 10},
                                                         {"mission_speed_m_s", 5}}}};
    card->setProperty("draft", DRAFT_DATA);
    QTRY_COMPARE(card->property("phase").toString(), QStringLiteral("draft"));
    QVERIFY(card->isVisible());
    auto *preview = card->findChild<QQuickItem *>(QStringLiteral("aiPreviewMissionDraftButton"));
    auto *takeoff = card->findChild<QQuickItem *>(QStringLiteral("aiTaskTakeoffButton"));
    QVERIFY(preview && takeoff);
    QVERIFY(preview->isVisible() && !takeoff->isVisible());
    const QVariantMap UPLOAD_DATA{{"uploadId", "upload-test"},
                                  {"draftId", "draft-test"},
                                  {"revision", 2},
                                  {"state", "uploading"},
                                  {"statusText", QStringLiteral("正在上传并核对航线…")}};
    card->setProperty("upload", UPLOAD_DATA);
    QTRY_COMPARE(card->property("phase").toString(), QStringLiteral("upload"));
    QVariantMap execution{
        {"requestId", "human-test"},
        {"state", "awaiting_confirmation"},
        {"awaitingExplanation", true},
        {"missionUpload", UPLOAD_DATA},
        {"missionPlan", QVariantMap{{"summaryText", QStringLiteral("起飞后依次经过三个航点，最后返航降落。")}}}};
    card->setProperty("draft", EMPTY_MAP);
    card->setProperty("execution", execution);
    QTRY_COMPARE(card->property("phase").toString(), QStringLiteral("execution"));
    QVERIFY(!takeoff->isVisible());
    execution.insert("awaitingExplanation", false);
    card->setProperty("execution", execution);
    QTRY_VERIFY(takeoff->isVisible());
    // This isolated card has no FlightTaskService connections: a click only requests human authorization.
    QSignalSpy requested(card, SIGNAL(takeoffRequested(QString)));
    QVERIFY(requested.isValid());
    QVERIFY(QMetaObject::invokeMethod(takeoff, "clicked"));
    QCOMPARE(requested.count(), 1);
    QCOMPARE(requested.first().first().toString(), QStringLiteral("human-test"));
    QTest::qWait(80);
    saveScreenshot(window, QStringLiteral("ai-compact-takeoff-card.png"));

    QVariantMap session{{"flightId", "flight-test"},
                        {"requestId", "human-test"},
                        {"observing", true},
                        {"missionUpload", UPLOAD_DATA},
                        {"statusText", QStringLiteral("正在执行航线。")}};
    card->setProperty("session", session);
    card->setProperty("draft", DRAFT_DATA);
    card->setProperty("analysis", QVariantMap{{"flightId", "old-flight"}, {"state", "completed"}});
    QTRY_COMPARE(card->property("phase").toString(), QStringLiteral("flight"));
    QVERIFY(!takeoff->isVisible() && !preview->isVisible());
    card->setProperty("followup",
                      QVariantMap{{"flightId", "old-flight"},
                                  {"events", QVariantList{QVariantMap{{"text", "OLD FLIGHT MUST NOT APPEAR"}}}}});
    QVERIFY(!card->property("summary").toString().contains("OLD FLIGHT"));

    session.insert("observing", false);
    card->setProperty("session", session);
    card->setProperty("draft", EMPTY_MAP);
    QVariantMap invalid_upload = UPLOAD_DATA;
    invalid_upload.insert("state", "invalidated");
    card->setProperty("upload", invalid_upload);
    card->setProperty("analysis", QVariantMap{{"flightId", "flight-test"},
                                              {"state", "analyzing"},
                                              {"statusText", QStringLiteral("日志已下载，正在生成飞后报告。")}});
    QTRY_COMPARE(card->property("phase").toString(), QStringLiteral("report"));
    QVERIFY(card->property("isReportForSession").toBool());
    card->setProperty("analysis", QVariantMap{{"flightId", "manual-test"}, {"state", "completed"}});
    QVERIFY(card->property("isImportedReport").toBool());
    QVERIFY(!card->property("notice").toString().isEmpty());
    card->setProperty("analysis", QVariantMap{{"flightId", "other-flight"}, {"state", "completed"}});
    QVERIFY(!card->property("isReportForSession").toBool());
    QVERIFY(!card->property("notice").toString().isEmpty());

    execution.insert("flightId", "flight-test");
    execution.insert("state", "expired");
    card->setProperty("execution", execution);
    card->setProperty("draft", DRAFT_DATA);
    QTRY_COMPARE(card->property("phase").toString(), QStringLiteral("draft"));
    card->setProperty("draft", EMPTY_MAP);
    card->setProperty("analysis", EMPTY_MAP);
    QTRY_COMPARE(card->property("phase").toString(), QStringLiteral("ended"));
    card->setProperty("session", EMPTY_MAP);
    card->setProperty("upload", EMPTY_MAP);
    card->setProperty(
        "execution",
        QVariantMap{{"requestId", "blocked-test"},
                    {"state", "blocked"},
                    {"missionPlan",
                     QVariantMap{{"summaryText", QStringLiteral("较长的任务说明，用来检查换行。\n").repeated(20)}}},
                    {"reasons", QStringList{QStringLiteral("飞控许可尚不满足，请查看完整原因。\n").repeated(20)}}});
    for (int width : {360, 640})
    {
        card->setWidth(width);
        window.resize(width, 600);
        QTest::qWait(80);
        auto *content = card->findChild<QQuickItem *>(QStringLiteral("aiCurrentTaskContent"));
        QVERIFY(content);
        QVERIFY(content->height() <= card->height());
        QVERIFY2(card->height() < 330, qPrintable(QString::number(card->height())));
        saveScreenshot(window, QStringLiteral("ai-compact-card-%1.png").arg(width));
    }
    for (const auto &notification : warnings)
    {
        for (const auto &error : notification.first().value<QList<QQmlError>>())
        {
            QVERIFY2(!error.url().fileName().startsWith(QStringLiteral("AI")), qPrintable(error.toString()));
        }
    }
}

void AIAssistantDockTest::_mainWindowIntegration()
{
    // Unit-test boot never starts LinkManager's real automatic connections.
    Fact *prompts = SettingsManager::instance()->appSettings()->firstRunPromptIdsShown();
    const QVariant previousPrompts = prompts->rawValue();
    const auto restorePrompts = qScopeGuard([&] { prompts->setRawValue(previousPrompts); });
    prompts->setRawValue(QStringLiteral("1,2"));
    auto *core = QGCCorePlugin::instance();
    QScopedPointer<QQmlApplicationEngine> engine(core->createQmlApplicationEngine(nullptr));
    QSignalSpy warnings(engine.data(), &QQmlEngine::warnings);
    core->createRootWindow(engine.data());
    QCOMPARE(engine->rootObjects().size(), 1);
    auto *window = qobject_cast<QQuickWindow*>(engine->rootObjects().first());
    QVERIFY(window);
    window->resize(1440, 900);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    auto *dock = window->findChild<QQuickItem*>(QStringLiteral("aiAssistantDock"));
    auto *workspace = window->findChild<QQuickItem*>(QStringLiteral("mainWorkspace"));
    auto *flyButton = window->findChild<QQuickItem*>(QStringLiteral("flyAIAssistantButton"));
    auto *planButton = window->findChild<QQuickItem*>(QStringLiteral("planAIAssistantButton"));
    auto *toolDrawer = window->findChild<QQuickItem*>(QStringLiteral("toolDrawer"));
    QVERIFY(dock && workspace && flyButton && planButton && toolDrawer);
    QVERIFY(flyButton->isVisible());
    QVERIFY(!planButton->isVisible());
    QVERIFY(QMetaObject::invokeMethod(flyButton, "clicked"));
    QTRY_VERIFY(window->property("aiAssistantOpen").toBool());
    QTRY_VERIFY(dock->property("assistant").value<QObject*>());
    QPointer<QObject> assistant = dock->property("assistant").value<QObject*>();
    QCOMPARE(workspace->width() + dock->width(), window->contentItem()->width());
    QVERIFY(QMetaObject::invokeMethod(window, "showPlanView"));
    QVERIFY(planButton->isVisible());
    QVERIFY(!flyButton->isVisible());
    QVERIFY(planButton->property("checked").toBool());
    QTest::qWait(150);
    saveScreenshot(*window, QStringLiteral("ai-dock-plan-main-window.png"));

    QObject *input = dock->findChild<QObject*>(QStringLiteral("aiQuestionInput"));
    QObject *settingsButton = dock->findChild<QObject*>(QStringLiteral("aiSettingsButton"));
    QObject *more_button = dock->findChild<QObject *>(QStringLiteral("aiMoreButton"));
    QObject *more_menu = dock->findChild<QObject *>(QStringLiteral("aiMoreMenu"));
    QObject *report_button = dock->findChild<QObject *>(QStringLiteral("aiOpenLogReportButton"));
    QObject *details = dock->findChild<QObject *>(QStringLiteral("aiTaskDetailsPopup"));
    QVERIFY(input && settingsButton && more_button && more_menu && report_button && details);
    input->setProperty("text", QStringLiteral("保留输入草稿"));
    QVERIFY(QMetaObject::invokeMethod(more_button, "clicked"));
    QTRY_VERIFY(more_menu->property("opened").toBool());
    QTest::qWait(80);
    saveScreenshot(*window, QStringLiteral("ai-compact-more-menu.png"));
    auto *report_item = qobject_cast<QQuickItem *>(report_button);
    QVERIFY(report_item && report_item->isVisible() && report_item->window() == window);
    QVERIFY(report_item->width() > 0 && report_item->height() > 0);
    const QPoint REPORT_CENTER = report_item->mapToScene(
        QPointF(report_item->width() / 2, report_item->height() / 2)).toPoint();
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, REPORT_CENTER);
    QTRY_VERIFY(details->property("opened").toBool());
    QCOMPARE(details->property("section").toString(), QStringLiteral("report"));
    auto *report_panel = dock->findChild<QQuickItem *>(QStringLiteral("aiFlightLogAnalysisPanel"));
    QVERIFY(report_panel && report_panel->isVisible());
    QVERIFY(!report_panel->property("showPreferences").toBool());
    QTest::qWait(80);
    saveScreenshot(*window, QStringLiteral("ai-compact-ulog-details.png"));
    QVERIFY(QMetaObject::invokeMethod(details, "close"));
    QTRY_VERIFY(!details->property("opened").toBool());
    QCOMPARE(input->property("text").toString(), QStringLiteral("保留输入草稿"));
    QVERIFY(QMetaObject::invokeMethod(more_button, "clicked"));
    QTRY_VERIFY(more_menu->property("opened").toBool());
    QVERIFY(QMetaObject::invokeMethod(settingsButton, "triggered"));
    QVERIFY(toolDrawer->isVisible());
    QVERIFY(dock->isVisible());
    QObject *toolAIButton = window->findChild<QObject*>(QStringLiteral("toolDrawerAIAssistantButton"));
    QVERIFY(toolAIButton);
    QVERIFY(QMetaObject::invokeMethod(toolAIButton, "clicked"));
    QVERIFY(!dock->isVisible());
    QVERIFY(toolDrawer->isVisible());
    QVERIFY(QMetaObject::invokeMethod(toolAIButton, "clicked"));
    QVERIFY(dock->isVisible());
    QVERIFY(toolDrawer->isVisible());
    QCOMPARE(dock->property("assistant").value<QObject*>(), assistant.data());
    QCOMPARE(input->property("text").toString(), QStringLiteral("保留输入草稿"));
    QTest::qWait(150);
    saveScreenshot(*window, QStringLiteral("ai-dock-settings-main-window.png"));

    // The old Analyze menu entry returns to the flight/plan workspace.
    QVERIFY(QMetaObject::invokeMethod(window, "showAIAssistant", Q_ARG(QVariant, QVariant(true))));
    QVERIFY(!toolDrawer->isVisible());
    QVERIFY(QMetaObject::invokeMethod(window, "showFlyView"));
    QVERIFY(flyButton->isVisible());
    QVERIFY(window->property("aiAssistantOpen").toBool());
    QTest::qWait(150);
    saveScreenshot(*window, QStringLiteral("ai-dock-flight-main-window.png"));
    window->requestActivate();
    QTRY_VERIFY(window->isActive());
    QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier | Qt::ShiftModifier);
    QTRY_VERIFY(!window->property("aiAssistantOpen").toBool());
    QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier | Qt::ShiftModifier);
    QTRY_VERIFY(window->property("aiAssistantOpen").toBool());
    QCOMPARE(dock->property("assistant").value<QObject*>(), assistant.data());
    for (const auto &notification : warnings) {
        for (const auto &error : notification.first().value<QList<QQmlError>>()) {
            const QString file = error.url().fileName();
            QVERIFY2(!file.startsWith(QStringLiteral("AI")) && file != QStringLiteral("MainWindow.qml")
                && file != QStringLiteral("FlyViewToolBar.qml") && file != QStringLiteral("PlanViewToolBar.qml"),
                qPrintable(error.toString()));
        }
    }
}
