/**
 * @file MissionDraftUiTest.cc
 * @brief Exercise the actual draft form and map in a displayed Qt Quick window.
 * @author Codex
 * @date 2026-11-12
 * @ingroup MissionManagerTest
 */
#include "MissionDraftUiTest.h"

#include <QtCore/QDir>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QScopeGuard>
#include <QtCore/QScopedPointer>
#include <QtGui/QImage>
#include <QtQml/QQmlApplicationEngine>
#include <QtQml/QQmlComponent>
#include <QtQml/QQmlEngine>
#include <QtQml/QQmlExpression>
#include <QtQml/QQmlIncubationController>
#include <QtQuick/QQuickItem>
#include <QtQuick/QQuickWindow>
#include <QtTest/QSignalSpy>
#include <QtTest/QTest>

#include "AIAssistantSettings.h"
#include "AppSettings.h"
#include "FlightTaskService.h"
#include "MissionDraftTools.h"
#include "MissionManager.h"
#include "MissionPlanningService.h"
#include "PlanMasterController.h"
#include "QGCApplication.h"
#include "QGCCorePlugin.h"
#include "SettingsManager.h"
#include "Vehicle.h"

namespace
{
const QByteArray HOST_QML = R"(
import QtQuick
import QtLocation
import QtPositioning
import QGroundControl.Controls
Item {
    id: host
    width: 1280
    height: 900
    property var planningService
    property var targetPlan
    Map {
        id: previewMap
        objectName: "draftTestMap"
        width: parent.width - 420
        height: parent.height
        // Test real map items without depending on asynchronous network tile downloads.
        plugin: Plugin { name: "itemsoverlay" }
        center: QtPositioning.coordinate(47.3978, 8.5461)
        zoomLevel: 17
    }
    MissionDraftMapVisual {
        objectName: "draftTestMapVisual"
        map: previewMap
        missionController: host.planningService ? host.planningService.previewController : null
        waypointNames: ["A", "B", "C"]
    }
    MissionDraftPanel {
        objectName: "draftTestPanel"
        anchors.right: parent.right
        width: 420
        height: parent.height
        service: host.planningService
        planController: host.targetPlan
    }
}
)";

QVariantMap uiRequest()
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

QQuickItem *findVisualItem(QQuickItem *root, const QString &name)
{
    if (!root)
    {
        return nullptr;
    }
    if (root->objectName() == name)
    {
        return root;
    }
    for (QQuickItem *child : root->childItems())
    {
        if (QQuickItem *found = findVisualItem(child, name))
        {
            return found;
        }
    }
    return nullptr;
}

bool editText(QObject &host, const QString &name, const QString &text)
{
    QObject *field = host.findChild<QObject *>(name);
    if (!field)
    {
        // Repeater delegates belong to the visual tree and need not be QObject descendants.
        field = findVisualItem(qobject_cast<QQuickItem *>(&host), name);
    }
    return field && field->setProperty("text", text) && QMetaObject::invokeMethod(field, "textEdited");
}

int mapItemCount(QQmlEngine &engine, QObject &overlay, const QString &objectName)
{
    const QString expression =
        QStringLiteral("map.mapItems.filter(item => item.objectName === '%1').length").arg(objectName);
    QQmlExpression query(engine.rootContext(), &overlay, expression);
    const QVariant value = query.evaluate();
    return query.hasError() ? -1 : value.toInt();
}

QJsonObject editArguments(const MissionPlanningService &service, const QJsonObject &changes)
{
    const QVariantMap draft = service.draft();
    return {{"draft_id", draft.value("draftId").toString()},
            {"expected_revision", draft.value("revision").toInt()},
            {"changes", changes}};
}

void verifyDraftWarnings(const QSignalSpy &warnings)
{
    for (const QList<QVariant> &notification : warnings)
    {
        if (notification.isEmpty())
        {
            continue;
        }
        for (const QQmlError &error : notification.first().value<QList<QQmlError>>())
        {
            const QString file = error.url().fileName();
            QVERIFY2(!file.startsWith(QStringLiteral("MissionDraft")) && file != QStringLiteral("PlanView.qml") &&
                         file != QStringLiteral("QGCFlickable.qml") && file != QStringLiteral("AIAssistantView.qml") &&
                         file != QStringLiteral("MainWindow.qml"),
                     qPrintable(error.toString()));
        }
    }
}
}  // namespace

void MissionDraftUiTest::inputPreviewAndCancel()
{
    MissionPlanningService service;
    PlanMasterController editor;
    editor.setFlyView(false);
    editor.start();
    editor.missionController()->insertSimpleMissionItem(QGeoCoordinate(31.2, 121.5), -1);
    const QJsonDocument original = editor.saveToJson();
    QQmlEngine engine;
    engine.addImportPath(QStringLiteral("qrc:/qml"));
    QSignalSpy warnings(&engine, &QQmlEngine::warnings);
    QQmlComponent component(&engine);
    component.setData(HOST_QML, QUrl(QStringLiteral("qrc:/test/MissionDraftHost.qml")));
    QVERIFY2(component.isReady(), qPrintable(component.errorString()));
    QScopedPointer<QObject> host(component.createWithInitialProperties(
        {{"planningService", QVariant::fromValue(&service)}, {"targetPlan", QVariant::fromValue(&editor)}}));
    QVERIFY2(host, qPrintable(component.errorString()));
    auto *visual = qobject_cast<QQuickItem *>(host.data());
    QVERIFY(visual);
    QQuickWindow window;
    visual->setParentItem(window.contentItem());
    window.resize(1280, 900);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QObject *panel = host->findChild<QObject *>(QStringLiteral("draftTestPanel"));
    QVERIFY(panel);
    QVERIFY(editText(*host, "draftOriginLatitude", "47.397742"));
    QVERIFY(editText(*host, "draftOriginLongitude", "8.545594"));
    QVERIFY(editText(*host, "draftOriginAltitude", "488"));
    QVERIFY(editText(*host, "draftWaypointName-0", "A"));
    QVERIFY(editText(*host, "draftWaypointLatitude-0", "47.3978"));
    QVERIFY(editText(*host, "draftWaypointLongitude-0", "8.5461"));
    QVERIFY(QMetaObject::invokeMethod(panel, "addPoint"));
    QTRY_VERIFY(findVisualItem(visual, QStringLiteral("draftWaypointName-1")));
    QVERIFY(editText(*host, "draftWaypointName-1", "B"));
    QVERIFY(editText(*host, "draftWaypointLatitude-1", "47.3980"));
    QVERIFY(editText(*host, "draftWaypointLongitude-1", "8.5465"));
    QSignalSpy previews(panel, SIGNAL(previewRequested()));
    QVERIFY(QMetaObject::invokeMethod(panel, "generateDraft"));
    QVERIFY(service.hasDraft());
    QCOMPARE(previews.count(), 1);
    const QString id = service.draft().value("draftId").toString();
    QCOMPARE(editor.saveToJson(), original);
    QObject *apply = host->findChild<QObject *>(QStringLiteral("applyMissionDraftButton"));
    QVERIFY(apply && apply->property("enabled").toBool());
    QVERIFY(editText(*host, "draftMissionSpeed", "3"));
    QVERIFY(!apply->property("enabled").toBool());
    QVERIFY(QMetaObject::invokeMethod(panel, "generateDraft"));
    QCOMPARE(service.draft().value("draftId").toString(), id);
    QCOMPARE(service.draft().value("revision").toInt(), 2);
    const QVariantMap valid_draft = service.draft();
    QVERIFY(editText(*host, "draftWaypointLatitude-1", "181"));
    QVERIFY(QMetaObject::invokeMethod(panel, "generateDraft"));
    QCOMPARE(service.draft(), valid_draft);
    QVERIFY(!apply->property("enabled").toBool());
    QCOMPARE(editor.saveToJson(), original);
    QVERIFY(QMetaObject::invokeMethod(panel, "discardDraft"));
    QVERIFY(!service.hasDraft());
    QCOMPARE(editor.saveToJson(), original);
    verifyDraftWarnings(warnings);
}

void MissionDraftUiTest::confirmedUploadAndAutomaticExplanation()
{
    Fact *prompts = SettingsManager::instance()->appSettings()->firstRunPromptIdsShown();
    Fact *endpoint = SettingsManager::instance()->aiAssistantSettings()->endpointUrl();
    QVERIFY(prompts && endpoint);
    const QVariant previous_prompts = prompts->rawValue();
    const QVariant previous_endpoint = endpoint->rawValue();
    const auto restore = qScopeGuard(
        [&]()
        {
            prompts->setRawValue(previous_prompts);
            endpoint->setRawValue(previous_endpoint);
        });
    prompts->setRawValue(QStringLiteral("1,2"));
    endpoint->setRawValue(QString());
    _connectMockLink();
    MissionPlanningService *service = qgcApp()->missionPlanningService();
    QVERIFY(service);
    QVERIFY(service->createDraft(uiRequest()).value("ok").toBool());
    QGCCorePlugin *core = QGCCorePlugin::instance();
    QScopedPointer<QQmlApplicationEngine> engine(core->createQmlApplicationEngine(nullptr));
    QSignalSpy warnings(engine.data(), &QQmlEngine::warnings);
    core->createRootWindow(engine.data());
    QCOMPARE(engine->rootObjects().size(), 1);
    auto *window = qobject_cast<QQuickWindow *>(engine->rootObjects().first());
    QVERIFY(window);
    window->resize(1600, 1000);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    QVERIFY(QMetaObject::invokeMethod(window, "showAIAssistant", Q_ARG(QVariant, false)));
    service->requestPreview();
    auto *panel = window->findChild<QQuickItem *>(QStringLiteral("missionDraftPanel"));
    QVERIFY(panel);
    QTRY_VERIFY(panel->isVisible());
    auto *upload = panel->findChild<QObject *>(QStringLiteral("uploadMissionDraftButton"));
    QVERIFY(upload);
    QTRY_VERIFY(upload->property("enabled").toBool());
    QSignalSpy sent(_vehicle->missionManager(), &MissionManager::sendComplete);
    QVERIFY(QMetaObject::invokeMethod(upload, "clicked"));
    QTRY_VERIFY(window->findChild<QObject *>(QStringLiteral("missionDraftApplicationDialog")));
    QObject *dialog = window->findChild<QObject *>(QStringLiteral("missionDraftApplicationDialog"));
    QTRY_VERIFY(dialog->property("opened").toBool());
    QVERIFY(dialog->property("proposal").toMap().value("shouldUpload").toBool());
    QCOMPARE(sent.count(), 0);
    const QString output = qEnvironmentVariable("QGC_UNITTEST_OUTPUT");
    if (!output.isEmpty())
    {
        QVERIFY(window->grabWindow().save(QDir(output).filePath("m4-upload-confirmation.png")));
    }
    QVERIFY(QMetaObject::invokeMethod(dialog, "_accept"));
    QTRY_COMPARE_WITH_TIMEOUT(service->uploadState().value("state").toString(), QString("verified"), 15000);
    QCOMPARE(sent.count(), 1);
    const QString upload_id = service->uploadState().value("uploadId").toString();
    // MockLink does not provide the real PX4 health report: explanation must still arrive with blocked takeoff.
    QTRY_COMPARE_WITH_TIMEOUT(
        qgcApp()->flightTaskService()->missionExecution().value("missionUpload").toMap().value("uploadId").toString(),
        upload_id, 10000);
    QVERIFY(!qgcApp()->flightTaskService()->missionExecution().value("awaitingExplanation").toBool());
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_DO_SET_MODE), 0);
    QObject *status = window->findChild<QObject *>(QStringLiteral("missionUploadEvidence"));
    QVERIFY(status);
    QVERIFY(status->property("text").toString().contains(QStringLiteral("已通过")));
    if (!output.isEmpty())
    {
        QVERIFY(window->grabWindow().save(QDir(output).filePath("m4-upload-verified.png")));
    }
    verifyDraftWarnings(warnings);
}

void MissionDraftUiTest::pendingRequirementsAndApplySignal()
{
    MissionPlanningService service;
    QVariantMap input = uiRequest();
    input.insert("requested_return_altitude_m", 50.0);
    QVERIFY(service.createDraft(input).value("ok").toBool());
    PlanMasterController editor;
    editor.setFlyView(false);
    editor.start();
    QQmlEngine engine;
    engine.addImportPath(QStringLiteral("qrc:/qml"));
    QQmlComponent component(&engine);
    component.setData(HOST_QML, QUrl(QStringLiteral("qrc:/test/MissionDraftHost.qml")));
    QVERIFY2(component.isReady(), qPrintable(component.errorString()));
    QScopedPointer<QObject> host(component.createWithInitialProperties(
        {{"planningService", QVariant::fromValue(&service)}, {"targetPlan", QVariant::fromValue(&editor)}}));
    QVERIFY2(host, qPrintable(component.errorString()));
    QObject *panel = host->findChild<QObject *>(QStringLiteral("draftTestPanel"));
    QObject *apply = host->findChild<QObject *>(QStringLiteral("applyMissionDraftButton"));
    QVERIFY(panel && apply);
    QVERIFY(!apply->property("enabled").toBool());
    QVERIFY(editText(*host, "draftReturnAltitude", ""));
    QVERIFY(QMetaObject::invokeMethod(panel, "generateDraft"));
    QVERIFY(apply->property("enabled").toBool());
    QSignalSpy requests(panel, SIGNAL(applyRequested(QString, int)));
    QVERIFY(QMetaObject::invokeMethod(apply, "clicked"));
    QCOMPARE(requests.count(), 1);
    const QList<QVariant> arguments = requests.first();
    QCOMPARE(arguments.size(), 2);
    QCOMPARE(arguments.at(0).toString(), service.draft().value("draftId").toString());
    QCOMPARE(arguments.at(1).toInt(), service.draft().value("revision").toInt());
    QVERIFY(!editor.containsItems());
}

void MissionDraftUiTest::mapMatchesNativeDraft()
{
    MissionPlanningService service;
    QVERIFY(service.createDraft(uiRequest()).value("ok").toBool());
    PlanMasterController editor;
    editor.setFlyView(false);
    editor.start();
    QQmlEngine engine;
    engine.addImportPath(QStringLiteral("qrc:/qml"));
    QSignalSpy warnings(&engine, &QQmlEngine::warnings);
    QQmlComponent component(&engine);
    component.setData(HOST_QML, QUrl(QStringLiteral("qrc:/test/MissionDraftHost.qml")));
    QVERIFY2(component.isReady(), qPrintable(component.errorString()));
    QScopedPointer<QObject> host(component.createWithInitialProperties(
        {{"planningService", QVariant::fromValue(&service)}, {"targetPlan", QVariant::fromValue(&editor)}}));
    QVERIFY2(host, qPrintable(component.errorString()));
    auto *visual = qobject_cast<QQuickItem *>(host.data());
    QVERIFY(visual);
    QQuickWindow window;
    visual->setParentItem(window.contentItem());
    window.resize(1280, 900);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QObject *map = host->findChild<QObject *>(QStringLiteral("draftTestMap"));
    QObject *overlay = host->findChild<QObject *>(QStringLiteral("draftTestMapVisual"));
    QVERIFY(map && overlay);
    QTRY_VERIFY(map->property("mapReady").toBool());
    QTRY_COMPARE(overlay->property("draftPoints").toList().size(), 4);
    QTRY_VERIFY(service.previewController()->simpleFlightPathSegments()->count() >= 3);
    QTRY_COMPARE(mapItemCount(engine, *overlay, "missionDraftMarker"), 4);
    QTRY_VERIFY(mapItemCount(engine, *overlay, "missionDraftSegment") >= 3);
    QTest::qWait(200);
    const QVariantList points = overlay->property("draftPoints").toList();
    QCOMPARE(points.size(), 4);
    QVERIFY(points.last().toMap().value("label").toString().contains("C"));
    const QString output = qEnvironmentVariable("QGC_UNITTEST_OUTPUT");
    if (!output.isEmpty())
    {
        QVERIFY(window.grabWindow().save(QDir(output).filePath(QStringLiteral("m2-draft-map.png"))));
    }
    const QVariantMap draft = service.draft();
    QVERIFY(
        service.cancelDraft(draft.value("draftId").toString(), draft.value("revision").toInt()).value("ok").toBool());
    QTRY_COMPARE(mapItemCount(engine, *overlay, "missionDraftMarker"), 0);
    QTRY_COMPARE(mapItemCount(engine, *overlay, "missionDraftSegment"), 0);
    verifyDraftWarnings(warnings);
}

void MissionDraftUiTest::externalDraftUpdates()
{
    MissionPlanningService service;
    PlanMasterController editor;
    editor.setFlyView(false);
    editor.start();
    const QJsonDocument original_plan = editor.saveToJson();
    QQmlEngine engine;
    engine.addImportPath(QStringLiteral("qrc:/qml"));
    QSignalSpy warnings(&engine, &QQmlEngine::warnings);
    QQmlComponent component(&engine);
    component.setData(HOST_QML, QUrl(QStringLiteral("qrc:/test/MissionDraftHost.qml")));
    QVERIFY2(component.isReady(), qPrintable(component.errorString()));
    QScopedPointer<QObject> host(component.createWithInitialProperties(
        {{"planningService", QVariant::fromValue(&service)}, {"targetPlan", QVariant::fromValue(&editor)}}));
    QVERIFY2(host, qPrintable(component.errorString()));
    QObject *panel = host->findChild<QObject *>(QStringLiteral("draftTestPanel"));
    QObject *speed = host->findChild<QObject *>(QStringLiteral("draftMissionSpeed"));
    QObject *apply = host->findChild<QObject *>(QStringLiteral("applyMissionDraftButton"));
    QObject *reload = host->findChild<QObject *>(QStringLiteral("loadLatestMissionDraftButton"));
    QVERIFY(panel && speed && apply && reload);
    QVERIFY(!panel->property("hasPendingEdits").toBool());
    QCOMPARE(MissionDraftTools::execute("create_mission_draft", QJsonObject::fromVariantMap(uiRequest()), &service)
                 .value("status")
                 .toString(),
             QStringLiteral("ok"));
    QTRY_COMPARE(panel->property("loadedRevision").toInt(), 1);
    QCOMPARE(speed->property("text").toString(), QStringLiteral("5"));
    const QJsonObject slower{{"settings", QJsonObject{{"mission_speed_m_s", 3.0}}}};
    QCOMPARE(MissionDraftTools::execute("update_mission_draft", editArguments(service, slower), &service)
                 .value("status")
                 .toString(),
             QStringLiteral("ok"));
    QTRY_COMPARE(panel->property("loadedRevision").toInt(), 2);
    QCOMPARE(speed->property("text").toString(), QStringLiteral("3"));
    QVERIFY(editText(*host, "draftMissionSpeed", "4"));
    const QJsonObject higher{{"waypoint_updates", QJsonArray{QJsonObject{{"id", "wp-2"}, {"altitude_m", 40.0}}}}};
    QCOMPARE(MissionDraftTools::execute("update_mission_draft", editArguments(service, higher), &service)
                 .value("status")
                 .toString(),
             QStringLiteral("ok"));
    QTRY_VERIFY(panel->property("hasExternalChanges").toBool());
    QCOMPARE(speed->property("text").toString(), QStringLiteral("4"));
    QVERIFY(!apply->property("enabled").toBool());
    const QVariantMap latest = service.draft();
    QVERIFY(QMetaObject::invokeMethod(panel, "generateDraft"));
    QCOMPARE(service.draft(), latest);
    QVERIFY(QMetaObject::invokeMethod(reload, "clicked"));
    QTRY_VERIFY(!panel->property("hasExternalChanges").toBool());
    QCOMPARE(panel->property("loadedRevision").toInt(), 3);
    QCOMPARE(speed->property("text").toString(), QStringLiteral("3"));
    QVERIFY(apply->property("enabled").toBool());
    QVERIFY(editText(*host, "draftMissionSpeed", "4"));
    QVERIFY(QMetaObject::invokeMethod(panel, "generateDraft"));
    QCOMPARE(service.draft().value("revision").toInt(), 4);
    QCOMPARE(service.draft().value("mission").toMap().value("mission_speed_m_s").toDouble(), 4.0);
    QCOMPARE(editor.saveToJson(), original_plan);
    verifyDraftWarnings(warnings);
}

void MissionDraftUiTest::aiPreviewNavigation()
{
    Fact *prompts = SettingsManager::instance()->appSettings()->firstRunPromptIdsShown();
    QVERIFY(prompts);
    const QVariant previous_prompts = prompts->rawValue();
    const auto restore_prompts = qScopeGuard([&] { prompts->setRawValue(previous_prompts); });
    prompts->setRawValue(QStringLiteral("1,2"));
    MissionPlanningService *service = qgcApp()->missionPlanningService();
    QVERIFY(service);
    const auto discard = qScopeGuard(
        [service]
        {
            const QVariantMap draft = service->draft();
            if (!draft.isEmpty())
            {
                QVERIFY(service->cancelDraft(draft.value("draftId").toString(), draft.value("revision").toInt())
                            .value("ok")
                            .toBool());
            }
        });
    QGCCorePlugin *core = QGCCorePlugin::instance();
    QScopedPointer<QQmlApplicationEngine> engine(core->createQmlApplicationEngine(nullptr));
    QSignalSpy warnings(engine.data(), &QQmlEngine::warnings);
    core->createRootWindow(engine.data());
    QCOMPARE(engine->rootObjects().size(), 1);
    auto *window = qobject_cast<QQuickWindow *>(engine->rootObjects().first());
    QVERIFY(window);
    window->resize(1600, 1000);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    QVERIFY(QMetaObject::invokeMethod(window, "showAIAssistant", Q_ARG(QVariant, QVariant(true))));
    auto *dock = window->findChild<QQuickItem *>(QStringLiteral("aiAssistantDock"));
    auto *panel = window->findChild<QQuickItem *>(QStringLiteral("missionDraftPanel"));
    QVERIFY(dock && panel);
    QTRY_VERIFY(dock->property("assistant").value<QObject *>());
    QObject *assistant = dock->property("assistant").value<QObject *>();
    QVERIFY(assistant);
    PlanMasterController *editor = panel->property("planController").value<PlanMasterController *>();
    QVERIFY(editor);
    const QJsonDocument original_plan = editor->saveToJson();
    QCOMPARE(MissionDraftTools::execute("create_mission_draft", QJsonObject::fromVariantMap(uiRequest()), service)
                 .value("status")
                 .toString(),
             QStringLiteral("ok"));
    QTRY_VERIFY(panel->isVisible());
    auto *status = dock->findChild<QObject *>(QStringLiteral("aiCurrentTaskSummary"));
    auto *task_card = dock->findChild<QObject *>(QStringLiteral("aiCurrentTaskCard"));
    auto *preview = dock->findChild<QObject *>(QStringLiteral("aiPreviewMissionDraftButton"));
    auto *overlay = window->findChild<QObject *>(QStringLiteral("missionDraftMapVisual"));
    QVERIFY(status && task_card && preview && overlay);
    QTRY_COMPARE(task_card->property("phase").toString(), QStringLiteral("draft"));
    QTRY_VERIFY(status->property("text").toString().contains(QStringLiteral("3 个航点")));
    QTRY_COMPARE(mapItemCount(*engine, *overlay, "missionDraftMarker"), 4);
    const QJsonObject higher{{"waypoint_updates", QJsonArray{QJsonObject{{"id", "wp-2"}, {"altitude_m", 40.0}}}}};
    QCOMPARE(MissionDraftTools::execute("update_mission_draft", editArguments(*service, higher), service)
                 .value("status")
                 .toString(),
             QStringLiteral("ok"));
    const QJsonObject changed{{"settings", QJsonObject{{"mission_speed_m_s", 3.0}}},
                              {"remove_waypoint_ids", QJsonArray{"wp-3"}}};
    QCOMPARE(MissionDraftTools::execute("update_mission_draft", editArguments(*service, changed), service)
                 .value("status")
                 .toString(),
             QStringLiteral("ok"));
    QTRY_VERIFY(status->property("text").toString().contains(QStringLiteral("2 个航点")));
    QTRY_COMPARE(panel->property("loadedRevision").toInt(), 3);
    QTRY_COMPARE(mapItemCount(*engine, *overlay, "missionDraftMarker"), 3);
    QCOMPARE(editor->saveToJson(), original_plan);
    QVERIFY(QMetaObject::invokeMethod(window, "showFlyView"));
    QVERIFY(!panel->isVisible());
    QVERIFY(QMetaObject::invokeMethod(preview, "clicked"));
    QTRY_VERIFY(panel->isVisible());
    auto *question = dock->findChild<QQuickItem *>(QStringLiteral("aiQuestionInput"));
    auto *send = dock->findChild<QQuickItem *>(QStringLiteral("aiSendQuestionButton"));
    QVERIFY(question && send);
    QVERIFY(question->height() > 0.0);
    QVERIFY(question->isVisible() && send->isVisible());
    const QPointF question_bottom = question->mapToItem(window->contentItem(), QPointF(0, question->height()));
    const QPointF send_bottom = send->mapToItem(window->contentItem(), QPointF(0, send->height()));
    QVERIFY(question_bottom.y() <= window->contentItem()->height());
    QVERIFY(send_bottom.y() <= window->contentItem()->height());
    QTest::qWait(200);
    const QString output = qEnvironmentVariable("QGC_UNITTEST_OUTPUT");
    if (!output.isEmpty())
    {
        QVERIFY(window->grabWindow().save(QDir(output).filePath(QStringLiteral("m3-ai-draft-preview.png"))));
    }
    QQmlIncubationController *incubation = engine->incubationController();
    QVERIFY(incubation);
    QTRY_COMPARE_WITH_TIMEOUT(incubation->incubatingObjectCount(), 0, 15000);
    verifyDraftWarnings(warnings);
}

void MissionDraftUiTest::returnSettingConfirmation()
{
    _connectMockLink();
    Fact *prompts = SettingsManager::instance()->appSettings()->firstRunPromptIdsShown();
    const QVariant previous_prompts = prompts->rawValue();
    const auto restore_prompts = qScopeGuard([&]() { prompts->setRawValue(previous_prompts); });
    prompts->setRawValue(QStringLiteral("1,2"));
    MissionPlanningService *service = qgcApp()->missionPlanningService();
    QVERIFY(service);
    QVariantMap input = uiRequest();
    input.insert("requested_return_altitude_m", 10.0);
    QVERIFY(service->createDraft(input).value("ok").toBool());
    const auto discard = qScopeGuard(
        [&]()
        {
            const QVariantMap draft = service->draft();
            if (!draft.isEmpty())
            {
                service->cancelDraft(draft.value("draftId").toString(), draft.value("revision").toInt());
            }
        });
    QGCCorePlugin *core = QGCCorePlugin::instance();
    QScopedPointer<QQmlApplicationEngine> engine(core->createQmlApplicationEngine(nullptr));
    QSignalSpy warnings(engine.data(), &QQmlEngine::warnings);
    core->createRootWindow(engine.data());
    QCOMPARE(engine->rootObjects().size(), 1);
    auto *window = qobject_cast<QQuickWindow *>(engine->rootObjects().first());
    QVERIFY(window);
    window->resize(1600, 1000);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    QVERIFY(QMetaObject::invokeMethod(window, "showPlanView"));
    auto *panel = window->findChild<QQuickItem *>(QStringLiteral("missionDraftPanel"));
    QVERIFY(panel);
    auto *open = window->findChild<QObject *>(QStringLiteral("openMissionDraftButton"));
    QVERIFY(open);
    QVERIFY(QMetaObject::invokeMethod(open, "clicked"));
    QTRY_VERIFY(panel->isVisible());
    auto *prepare = panel->findChild<QObject *>(QStringLiteral("prepareReturnSettingButton"));
    auto *upload = panel->findChild<QObject *>(QStringLiteral("uploadMissionDraftButton"));
    QVERIFY(prepare && upload);
    QTRY_VERIFY(prepare->property("enabled").toBool());
    QVERIFY(!upload->property("enabled").toBool());
    QObject *scroll = panel->findChild<QObject *>(QStringLiteral("missionDraftInputScroll"));
    QVERIFY(scroll);
    QVERIFY(scroll->setProperty("contentY",
                                scroll->property("contentHeight").toDouble() - scroll->property("height").toDouble()));
    QVERIFY(QMetaObject::invokeMethod(prepare, "clicked"));
    QTRY_VERIFY(window->findChild<QObject *>(QStringLiteral("missionReturnConfirmationDialog")));
    QObject *dialog = window->findChild<QObject *>(QStringLiteral("missionReturnConfirmationDialog"));
    QTRY_VERIFY(dialog->property("opened").toBool());
    QCOMPARE(_mockLink->returnParameterWriteCount(), 0);
    QVERIFY(QMetaObject::invokeMethod(dialog, "_reject"));
    QTRY_VERIFY(!window->findChild<QObject *>(QStringLiteral("missionReturnConfirmationDialog")));
    QCOMPARE(_mockLink->returnParameterWriteCount(), 0);
    QVERIFY(QMetaObject::invokeMethod(prepare, "clicked"));
    QTRY_VERIFY(window->findChild<QObject *>(QStringLiteral("missionReturnConfirmationDialog")));
    dialog = window->findChild<QObject *>(QStringLiteral("missionReturnConfirmationDialog"));
    QTRY_VERIFY(dialog->property("opened").toBool());
    const QString output = qEnvironmentVariable("QGC_UNITTEST_OUTPUT");
    if (!output.isEmpty())
    {
        QVERIFY(window->grabWindow().save(QDir(output).filePath("m5-return-confirmation.png")));
    }
    QVERIFY(QMetaObject::invokeMethod(dialog, "_accept"));
    QTRY_VERIFY_WITH_TIMEOUT(service->returnSettingState().value("verified").toBool(), 10000);
    QTRY_VERIFY(upload->property("enabled").toBool());
    QCOMPARE(_mockLink->returnParameterWriteCount(), 1);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_DO_SET_MODE), 0);
    QVERIFY(service->uploadState().isEmpty() || !service->uploadState().value("verified").toBool());
    QVERIFY(service->hasDraft());
    QVERIFY(!service->draft().value("hasUnappliedRequirements").toBool());
    if (!output.isEmpty())
    {
        QVERIFY(window->grabWindow().save(QDir(output).filePath("m5-return-verified.png")));
    }
    verifyDraftWarnings(warnings);
}

void MissionDraftUiTest::mainWindowApplication()
{
    Fact *prompts = SettingsManager::instance()->appSettings()->firstRunPromptIdsShown();
    const QVariant previous_prompts = prompts->rawValue();
    const auto restore_prompts = qScopeGuard([&]() { prompts->setRawValue(previous_prompts); });
    prompts->setRawValue(QStringLiteral("1,2"));
    MissionPlanningService *service = qgcApp()->missionPlanningService();
    QVERIFY(service);
    QVERIFY(service->createDraft(uiRequest()).value("ok").toBool());
    const auto discard_draft = qScopeGuard(
        [&]()
        {
            if (service->hasDraft())
            {
                const QVariantMap draft = service->draft();
                const QVariantMap result =
                    service->cancelDraft(draft.value("draftId").toString(), draft.value("revision").toInt());
                QVERIFY(result.value("ok").toBool());
            }
        });
    QGCCorePlugin *core = QGCCorePlugin::instance();
    QScopedPointer<QQmlApplicationEngine> engine(core->createQmlApplicationEngine(nullptr));
    QSignalSpy warnings(engine.data(), &QQmlEngine::warnings);
    core->createRootWindow(engine.data());
    QCOMPARE(engine->rootObjects().size(), 1);
    auto *window = qobject_cast<QQuickWindow *>(engine->rootObjects().first());
    QVERIFY(window);
    window->resize(1440, 900);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    QVERIFY(QMetaObject::invokeMethod(window, "showPlanView"));
    auto *open = window->findChild<QQuickItem *>(QStringLiteral("openMissionDraftButton"));
    auto *panel = window->findChild<QQuickItem *>(QStringLiteral("missionDraftPanel"));
    QVERIFY(open && panel);
    QVERIFY(open->isVisible());
    QVERIFY(QMetaObject::invokeMethod(open, "clicked"));
    QTRY_VERIFY(panel->isVisible());
    QVERIFY(QMetaObject::invokeMethod(panel, "generateDraft"));
    QTest::qWait(500);
    PlanMasterController *target = panel->property("planController").value<PlanMasterController *>();
    QVERIFY(target);
    const QJsonObject generated = service->missionDocument();
    auto *apply = panel->findChild<QQuickItem *>(QStringLiteral("applyMissionDraftButton"));
    QVERIFY(apply && apply->property("enabled").toBool());
    QObject *overlay = window->findChild<QObject *>(QStringLiteral("missionDraftMapVisual"));
    QVERIFY(overlay);
    QTRY_COMPARE(mapItemCount(*engine, *overlay, "missionDraftMarker"), 4);
    QObject *scroll = panel->findChild<QObject *>(QStringLiteral("missionDraftInputScroll"));
    QVERIFY(scroll);
    QVERIFY(scroll->setProperty("contentY",
                                scroll->property("contentHeight").toDouble() - scroll->property("height").toDouble()));
    const QPoint click_position = apply->mapToScene(QPointF(apply->width() / 2, apply->height() / 2)).toPoint();
    QVERIFY(window->contentItem()->contains(click_position));
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, click_position);
    QTRY_VERIFY(window->findChild<QObject *>(QStringLiteral("missionDraftApplicationDialog")));
    QObject *dialog = window->findChild<QObject *>(QStringLiteral("missionDraftApplicationDialog"));
    QTRY_VERIFY(dialog->property("opened").toBool());
    const QString output = qEnvironmentVariable("QGC_UNITTEST_OUTPUT");
    if (!output.isEmpty())
    {
        QVERIFY(window->grabWindow().save(QDir(output).filePath(QStringLiteral("m2-application-confirmation.png"))));
    }
    QVERIFY(QMetaObject::invokeMethod(dialog, "_accept"));
    QTRY_VERIFY(!service->hasDraft());
    QTRY_COMPARE(mapItemCount(*engine, *overlay, "missionDraftMarker"), 0);
    QTRY_COMPARE(mapItemCount(*engine, *overlay, "missionDraftSegment"), 0);
    QVERIFY(target->dirty());
    QVERIFY(!panel->isVisible());
    QJsonObject applied;
    target->missionController()->save(applied);
    QCOMPARE(applied.value("plannedHomePosition"), generated.value("plannedHomePosition"));
    QCOMPARE(applied.value("items").toArray().size(), generated.value("items").toArray().size());
    QQmlIncubationController *incubation = engine->incubationController();
    QVERIFY(incubation);
    QTRY_COMPARE_WITH_TIMEOUT(incubation->incubatingObjectCount(), 0, 15000);
    // Native coordinate markers must finish loading before checking the result or taking a screenshot.
    QQmlExpression native_markers(
        engine->rootContext(), overlay,
        QStringLiteral(
            "map.mapItems.filter(item => item.missionItem !== undefined && item.missionItem && "
            "item.visible && item.missionItem.isSimpleItem && item.missionItem.specifiesCoordinate).length"));
    QTRY_COMPARE_WITH_TIMEOUT(native_markers.evaluate().toInt(), 4, 15000);
    QVERIFY2(!native_markers.hasError(), qPrintable(native_markers.error().toString()));
    QTest::qWait(100);
    if (!output.isEmpty())
    {
        QVERIFY(window->grabWindow().save(QDir(output).filePath(QStringLiteral("m2-applied-plan.png"))));
    }
    verifyDraftWarnings(warnings);
}
