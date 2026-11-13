/**
 * @file FlightLogAnalysisService.cc
 * @brief Local ULog analysis and AI reports with frozen task provenance.
 * @author Original contributors: see Git history; Codex (M6 report context)
 * @date 2026-11-13 (M6 report context)
 * @ingroup AnalyzeView
 */
#include "FlightLogAnalysisService.h"

#include "AIDiagnosticController.h"
#include "AIAssistantSettings.h"
#include "AppSettings.h"
#include "Fact.h"
#include "FlightSessionService.h"
#include "LogDownloadController.h"
#include "MultiVehicleManager.h"
#include "QGCApplication.h"
#include "SettingsManager.h"
#include "Vehicle.h"
#include "VehicleLinkManager.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QProcessEnvironment>
#include <QtCore/QSaveFile>
#include <QtCore/QStandardPaths>
#include <QtCore/QUuid>
#include <QtNetwork/QHttpMultiPart>
#include <QtNetwork/QNetworkProxy>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>
#ifdef Q_OS_WIN
#include <QtCore/qt_windows.h>
#endif

#include <utility>

namespace {
bool writeFile(const QString &path, const QByteArray &contents)
{
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size() && file.commit();
}

QJsonObject flightTaskContext(const QVariantMap &session)
{
    const QJsonObject snapshot = QJsonObject::fromVariantMap(session);
    const bool has_confirmed_task = !snapshot.value("requestId").toString().isEmpty();
    QJsonObject context{
        {"format", "qgc-frozen-flight-task-context"},
        {"hasConfirmedTask", has_confirmed_task},
        {"source", has_confirmed_task ? "QGC session frozen at human confirmation; final passive observations appended"
                                      : "QGC log-import context; no confirmed mission or flight focus is bound"},
        {"timeSemantics",
         "UTC/offsetMs are QGC receive times. ULog timestamps use a separate clock; "
         "no exact synchronization is assumed."}};
    for (const QString &key :
         {QStringLiteral("flightId"), QStringLiteral("requestId"), QStringLiteral("vehicleIdentity"),
          QStringLiteral("monitoringTopics"), QStringLiteral("routeContentHash"), QStringLiteral("routeReferenceValid"),
          QStringLiteral("home"), QStringLiteral("homeReferenceChanged"), QStringLiteral("returnSetting"),
          QStringLiteral("outcome"), QStringLiteral("missionCompletion"), QStringLiteral("hadObservationGap"),
          QStringLiteral("eventsTruncated"), QStringLiteral("confirmedAtUtc"), QStringLiteral("observationEndedAtUtc")})
    {
        context.insert(key, snapshot.value(key));
    }
    // Preserve verified provenance without duplicating the full uploaded mission and parameter snapshots.
    const QJsonObject upload = snapshot.value("missionUpload").toObject();
    QJsonObject upload_summary;
    for (const QString &key :
         {QStringLiteral("uploadId"), QStringLiteral("draftId"), QStringLiteral("revision"), QStringLiteral("verified"),
          QStringLiteral("readbackComplete"), QStringLiteral("verifiedAtUtc")})
    {
        upload_summary.insert(key, upload.value(key));
    }
    context.insert("missionUpload", upload_summary);
    const auto bounded = [](const QJsonArray &values, int maximum, bool should_keep_latest)
    {
        QJsonArray result;
        const qsizetype start = should_keep_latest ? qMax<qsizetype>(0, values.size() - maximum) : 0;
        for (qsizetype index = start; index < values.size() && result.size() < maximum; ++index)
        {
            result.append(values.at(index));
        }
        return result;
    };
    constexpr int MAX_CONTEXT_MISSION_ITEMS = 40;
    constexpr int MAX_CONTEXT_EVENTS = 60;
    QJsonObject mission = snapshot.value("mission").toObject();
    const QJsonArray items = mission.value("items").toArray();
    mission.insert("items", bounded(items, MAX_CONTEXT_MISSION_ITEMS, false));
    mission.insert("omittedItems", qMax<qsizetype>(0, items.size() - MAX_CONTEXT_MISSION_ITEMS));
    context.insert("mission", mission);
    const QJsonArray events = snapshot.value("events").toArray();
    context.insert("events", bounded(events, MAX_CONTEXT_EVENTS, true));
    context.insert("omittedEvents", qMax<qsizetype>(0, events.size() - MAX_CONTEXT_EVENTS));
    const QJsonObject followup = snapshot.value("followup").toObject();
    const QJsonArray followed_events = followup.value("events").toArray();
    context.insert(
        "followup",
        QJsonObject{
            {"source", "QGC passive events only; earlier model explanations are deliberately excluded as evidence"},
            {"events", bounded(followed_events, MAX_CONTEXT_EVENTS, true)},
            {"omittedEvents", qMax<qsizetype>(0, followed_events.size() - MAX_CONTEXT_EVENTS) +
                                  followup.value("omittedLocalEvents").toInteger()},
            {"aiState", followup.value("aiState")},
            {"requestCount", followup.value("requestCount")},
            {"omittedAIEvents", followup.value("omittedAIEvents")}});
    context.insert("limitations",
                   "Task/return settings are preflight snapshots, not proof of unchanged in-flight "
                   "parameters. QGC events are reception observations, not ULog measurements. "
                   "Missing context is unknown. Full session is in context.json.");
    return context;
}
}

FlightLogAnalysisService::FlightLogAnalysisService(FlightSessionService *sessions, QObject *parent)
    : QObject(parent), _network(this), _backend(this)
{
    auto *settings = SettingsManager::instance()->aiAssistantSettings();
    _enabled = !qgcApp()->runningUnitTests() && settings->postflightAnalysisEnabled()->rawValue().toBool();
    connect(settings->postflightAnalysisEnabled(), &Fact::rawValueChanged, this, [this](const QVariant &value) {
        if (!qgcApp()->runningUnitTests()) setEnabled(value.toBool());
    });
    _downloads = LogDownloadController::instance();
    _reportAI = new AIDiagnosticController(this);
    _network.setProxy(QNetworkProxy::NoProxy);
    _pollTimer.setSingleShot(true);
    _baselineTimer.setSingleShot(true);
    _deadline.setSingleShot(true);
    connect(&_pollTimer, &QTimer::timeout, this, &FlightLogAnalysisService::_pollLogs);
    connect(&_baselineTimer, &QTimer::timeout, this, &FlightLogAnalysisService::_captureBaseline);
    connect(&_deadline, &QTimer::timeout, this, [this] {
        _fail(tr("日志分析超时，请重试；已下载的日志会保留。"));
        _backendUrl = QUrl();
        if (_backend.state() != QProcess::NotRunning) _backend.kill();
    });
    connect(_downloads, &LogDownloadController::logListCompleted, this, &FlightLogAnalysisService::_listCompleted);
    connect(_downloads, &LogDownloadController::logDownloadCompleted, this, &FlightLogAnalysisService::_downloadCompleted);
    connect(_downloads, &LogDownloadController::logDownloadFailed, this, [this](Vehicle *vehicle, uint id, const QString &reason) {
        if (_current.value("state") == "downloading" && vehicle == _job.vehicle && id == _expectedLogId) _fail(reason);
    });
    if (sessions) {
        connect(sessions, &FlightSessionService::sessionStarted, this, &FlightLogAnalysisService::_beginSession);
        connect(sessions, &FlightSessionService::flightLanded, this, &FlightLogAnalysisService::_landed);
    }
    connect(MultiVehicleManager::instance(), &MultiVehicleManager::activeVehicleChanged,
            this, &FlightLogAnalysisService::_observeVehicle);
    connect(_reportAI, &AIDiagnosticController::answerReady, this, &FlightLogAnalysisService::_reportFinished);
    connect(_reportAI, &AIDiagnosticController::answerFinalized, this, &FlightLogAnalysisService::_reportFinished);
    connect(_reportAI, &AIDiagnosticController::requestFailed, this, [this](const QString &error) {
        if (_current.value("state") == "ai_running") _fail(error);
    });
    _backend.setProcessChannelMode(QProcess::MergedChannels);
#ifdef Q_OS_WIN
    _backend.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *arguments) {
        arguments->flags |= CREATE_NO_WINDOW;
    });
#endif
    connect(&_backend, &QProcess::readyReadStandardOutput, this, &FlightLogAnalysisService::_readBackendOutput);
    connect(&_backend, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) _fail(tr("无法启动本地 Flight Review：%1").arg(_backend.errorString()));
    });
    connect(&_backend, &QProcess::finished, this, [this](int code, QProcess::ExitStatus) {
        _backendUrl = QUrl();
        if (_current.value("state") == "starting_backend" || _current.value("state") == "analyzing")
            _fail(tr("Flight Review 已退出（%1）：%2").arg(code).arg(_backendDiagnostic.right(1800)));
    });
    _observeVehicle(MultiVehicleManager::instance()->activeVehicle());
}

FlightLogAnalysisService::~FlightLogAnalysisService()
{
    _deadline.stop();
    if (_reply) { _reply->disconnect(this); _reply->abort(); }
    _backend.disconnect(this);
    if (_backend.state() != QProcess::NotRunning) {
        _backend.terminate();
        if (!_backend.waitForFinished(1000)) { _backend.kill(); _backend.waitForFinished(1000); }
    }
}

void FlightLogAnalysisService::setEnabled(bool enabled)
{
    if (_enabled == enabled) return;
    _enabled = enabled;
    if (!qgcApp()->runningUnitTests())
        SettingsManager::instance()->aiAssistantSettings()->postflightAnalysisEnabled()->setRawValue(enabled);
    emit enabledChanged();
    if (enabled) _captureBaseline();
    else _baselineTimer.stop();
}

bool FlightLogAnalysisService::_busy() const
{
    const QString state = _current.value("state").toString();
    return state == "waiting_log" || state == "listing" || state == "downloading"
        || state == "starting_backend" || state == "analyzing" || state == "ai_running";
}

void FlightLogAnalysisService::_observeVehicle(Vehicle *vehicle)
{
    for (const auto &connection : std::as_const(_vehicleConnections)) disconnect(connection);
    _vehicleConnections.clear();
    _observedVehicle = vehicle;
    _baselineVehicle = nullptr;
    _baseline.clear();
    _baselineAt = {};
    _baselineTimer.stop();
    if (!vehicle) return;
    _vehicleConnections.append(connect(vehicle, &Vehicle::initialConnectComplete, this, [this] { _baselineTimer.start(1000); }));
    _vehicleConnections.append(connect(vehicle, &Vehicle::armedChanged, this, [this](bool armed) {
        if (armed) _baselineTimer.stop();
        else if (!_busy()) _baselineTimer.start(1500);
    }));
    if (vehicle->isInitialConnectComplete()) _baselineTimer.start(1000);
}

void FlightLogAnalysisService::_captureBaseline()
{
    if (!_enabled || _busy() || !_observedVehicle || !_observedVehicle->px4Firmware()
        || _observedVehicle->armed() || !_observedVehicle->isInitialConnectComplete()) return;
    if (_downloads->busy()) { _baselineTimer.start(2000); return; }
    _listingPurpose = 1;
    if (!_downloads->refreshForVehicle(_observedVehicle)) _listingPurpose = 0;
}

void FlightLogAnalysisService::_beginSession(Vehicle *vehicle, const QVariantMap &session)
{
    if (!_enabled || !vehicle || !vehicle->px4Firmware()) return;
    Job job;
    job.vehicle = vehicle;
    job.uid = vehicle->vehicleUID();
    job.session = session;
    job.baselineValid = _baselineVehicle == vehicle && _baselineAt.isValid()
        && _baselineAt.msecsTo(QDateTime::currentDateTimeUtc()) < 60000;
    if (job.baselineValid) job.baseline = _baseline;
    // The observation service has one active session. Drop an older attempt
    // that never produced a confirmed landing before the next session began.
    _started.clear();
    _started.insert(session.value("flightId").toString(), job);
}

void FlightLogAnalysisService::_landed(Vehicle *vehicle, const QVariantMap &session)
{
    const QString id = session.value("flightId").toString();
    if (!_enabled || !_started.contains(id)) return;
    Job job = _started.take(id);
    if (job.vehicle != vehicle || session.value("state") != "ended") return;
    job.session = session;
    _queue.enqueue(job);
    if (!_busy()) _startNext();
}

QString FlightLogAnalysisService::_reportRoot() const
{
    const QString logs = SettingsManager::instance()->appSettings()->logSavePath();
    const QString root = logs.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) : logs;
    return QDir(root).filePath(QStringLiteral("FlightReports"));
}

bool FlightLogAnalysisService::_prepareDirectory()
{
    const QString directory = QDir(_reportRoot()).filePath(_job.session.value("flightId").toString());
    _current.insert("directory", directory);
    _current.insert("directoryUrl", QUrl::fromLocalFile(directory).toString());
    if (!QDir().mkpath(directory)) { _fail(tr("无法创建飞行报告目录。")); return false; }
    return _saveJson(QStringLiteral("context.json"), QJsonObject::fromVariantMap(_job.session));
}

void FlightLogAnalysisService::_startNext()
{
    if (_queue.isEmpty() || _busy()) return;
    _job = _queue.dequeue();
    _analysis = {};
    _current = {{"flightId", _job.session.value("flightId")}, {"state", "waiting_log"}};
    _lastFinalList.clear();
    _listAttempts = _waitAttempts = 0;
    if (!_prepareDirectory()) return;
    _setState("waiting_log", tr("已落地并上锁，等待飞控日志写入完成…"));
    _pollTimer.start(2500);
}

bool FlightLogAnalysisService::_sameVehicle() const
{
    return _job.vehicle && _downloads->vehicle() == _job.vehicle
        && MultiVehicleManager::instance()->activeVehicle() == _job.vehicle
        && (!_job.uid || _job.uid == _job.vehicle->vehicleUID());
}

void FlightLogAnalysisService::_pollLogs()
{
    if (_current.value("state") != "waiting_log") return;
    if (!_sameVehicle() || _job.vehicle->armed() || _job.vehicle->vehicleLinkManager()->communicationLost()
        || _downloads->busy()) {
        if (++_waitAttempts > 30) { _fail(tr("无法读取本次飞机的日志。请连接对应飞机、保持上锁并重试。")); return; }
        _pollTimer.start(2000);
        return;
    }
    _listingPurpose = 2;
    _setState("listing", tr("正在匹配本次飞行的 ULog 日志…"));
    if (!_downloads->refreshForVehicle(_job.vehicle)) { _listingPurpose = 0; _fail(tr("无法请求飞控日志列表。")); }
}

QVariantList FlightLogAnalysisService::matchingLogs(const QVariantList &before, bool baselineValid,
                                                  const QVariantList &after, const QVariantMap &session)
{
    QHash<uint, uint> oldSizes;
    for (const QVariant &value : before) {
        const QVariantMap entry = value.toMap();
        oldSizes.insert(entry.value("id").toUInt(), entry.value("size").toUInt());
    }
    const QDateTime start = QDateTime::fromString(session.value("createdAtUtc").toString(), Qt::ISODateWithMs);
    const QDateTime end = QDateTime::fromString(session.value("endedAtUtc").toString(), Qt::ISODateWithMs);
    QVariantList result;
    for (const QVariant &value : after) {
        const QVariantMap entry = value.toMap();
        const uint id = entry.value("id").toUInt(), size = entry.value("size").toUInt();
        if (!size) continue;
        const QDateTime time = QDateTime::fromString(entry.value("timeUtc").toString(), Qt::ISODateWithMs);
        const bool timeKnown = time.isValid() && time.date().year() >= 2010;
        const bool inWindow = start.isValid() && end.isValid() && timeKnown
            && time >= start.addSecs(-30) && time <= end.addSecs(30);
        if (baselineValid) {
            const bool changed = !oldSizes.contains(id) || size > oldSizes.value(id);
            if (changed && (!timeKnown || inWindow)) result.append(value);
        } else if (inWindow) result.append(value);
    }
    return result;
}

void FlightLogAnalysisService::_listCompleted(Vehicle *vehicle, bool complete)
{
    const int purpose = std::exchange(_listingPurpose, 0);
    if (purpose == 1) {
        if (complete && vehicle == _observedVehicle && vehicle && !vehicle->armed()) {
            _baseline = _downloads->entries();
            _baselineVehicle = vehicle;
            _baselineAt = QDateTime::currentDateTimeUtc();
        }
        if (_enabled && !_busy() && vehicle == _observedVehicle && vehicle && !vehicle->armed())
            _baselineTimer.start(20000);
        return;
    }
    if (purpose != 2 || _current.value("state") != "listing" || vehicle != _job.vehicle) return;
    if (!_sameVehicle()) { _fail(tr("当前飞机已变化，本次日志匹配已停止。")); return; }
    if (!complete) { _fail(tr("飞控日志列表不完整，请重试。")); return; }
    const QVariantList entries = _downloads->entries();
    ++_listAttempts;
    // Request twice so an actively growing final log is not treated as closed.
    const bool stable = !_lastFinalList.isEmpty() && entries == _lastFinalList;
    _lastFinalList = entries;
    const QVariantList candidates = matchingLogs(_job.baseline, _job.baselineValid, entries, _job.session);
    if ((!stable || candidates.isEmpty()) && _listAttempts < 5) {
        _setState("waiting_log", tr("等待日志列表与文件大小稳定…"));
        _pollTimer.start(2000);
        return;
    }
    _current.insert("candidates", candidates.isEmpty() ? entries : candidates);
    if (stable && candidates.size() == 1) _download(candidates.first().toMap().value("id").toUInt(), false);
    else _setState("needs_selection", tr("无法唯一确认本次日志，请从列表中选择对应文件。"));
}

void FlightLogAnalysisService::chooseLog(uint logId)
{
    if (_current.value("state") != "needs_selection") return;
    const QVariantList candidates = _current.value("candidates").toList();
    for (const QVariant &entry : candidates) {
        if (entry.toMap().value("id").toUInt() == logId) { _download(logId, true); return; }
    }
}

void FlightLogAnalysisService::_download(uint id, bool manual)
{
    if (!_sameVehicle() || _job.vehicle->armed()) { _fail(tr("请保持对应飞机连接且上锁，再重试下载。")); return; }
    _expectedLogId = id;
    _job.session.insert("logAssociation", QVariantMap{{"logId", id},
        {"method", manual ? "user_selected" : _job.baselineValid ? "unique_log_delta_and_flight_window" : "unique_flight_time_window"},
        {"vehicleSystemId", _job.vehicle->id()}, {"vehicleUid", _job.uid ? QString::number(_job.uid) : QString()}});
    if (!_saveJson("context.json", QJsonObject::fromVariantMap(_job.session))) return;
    _setState("downloading", tr("正在自动下载飞控 ULog（编号 %1）…").arg(id));
    if (!_downloads->downloadLog(_job.vehicle, id, _current.value("directory").toString())) _fail(tr("无法开始下载日志。"));
}

void FlightLogAnalysisService::_downloadCompleted(Vehicle *vehicle, uint id, const QString &path)
{
    if (_current.value("state") != "downloading" || vehicle != _job.vehicle || id != _expectedLogId) return;
    _current.insert("logPath", path);
    _current.insert("logFileUrl", QUrl::fromLocalFile(path).toString());
    _startBackend();
}

void FlightLogAnalysisService::analyzeLocalFile(const QUrl &url)
{
    if (_busy() || !url.isLocalFile()) return;
    const QFileInfo info(url.toLocalFile());
    if (!info.isFile() || info.suffix().compare("ulg", Qt::CaseInsensitive) != 0) return;
    _job = {};
    _job.session = {{"flightId", QStringLiteral("manual-")+QUuid::createUuid().toString(QUuid::WithoutBraces)},
                    {"logAssociation", QVariantMap{{"method", "user_imported_without_mission_context"}}}};
    _analysis = {};
    _current = {{"flightId", _job.session.value("flightId")}};
    if (!_prepareDirectory()) return;
    const QString copy = QDir(_current.value("directory").toString()).filePath(info.fileName());
    if (!QFile::copy(info.absoluteFilePath(), copy)) { _fail(tr("无法将日志复制到报告目录。")); return; }
    _current.insert("logPath", copy);
    _current.insert("logFileUrl", QUrl::fromLocalFile(copy).toString());
    _startBackend();
}

void FlightLogAnalysisService::_startBackend()
{
    if (_backend.state() == QProcess::Running && _backendUrl.isValid()) { _upload(); return; }
    if (_backend.state() != QProcess::NotRunning) { _fail(tr("本地分析进程仍在启动，请稍后重试。")); return; }
    _setState("starting_backend", tr("正在启动本地 Flight Review…"));
    _backendStorage = QDir(_reportRoot()).filePath(".flight_review");
    const QDir application(QCoreApplication::applicationDirPath());
    const QString packaged = application.filePath("FlightReview/FlightReviewBackend.exe");
    QStringList arguments;
    if (QFileInfo::exists(packaged)) {
        _backend.setProgram(packaged);
        arguments = {"--flight-review-root", application.filePath("FlightReview/flight_review")};
    } else {
        QDir search = application;
        QString repository;
        for (int i = 0; i < 6; ++i) {
            if (QFileInfo::exists(search.filePath("services/flight_review/backend.py"))) { repository = search.absolutePath(); break; }
            if (!search.cdUp()) break;
        }
        const QDir root(repository);
        const QString interpreter = root.filePath("services/flight_review/.venv/Scripts/python.exe");
        if (repository.isEmpty() || !QFileInfo::exists(interpreter)) {
            _fail(tr("本地分析运行环境未安装。开发环境请运行 services/flight_review/setup-windows.ps1；发布包需包含 FlightReview 目录。"));
            return;
        }
        _backend.setProgram(interpreter);
        arguments = {"-u", root.filePath("services/flight_review/backend.py"), "--flight-review-root", root.filePath("flight_review")};
    }
    arguments << "--storage-dir" << _backendStorage << "--port" << "0";
    _backendOutput.clear();
    _backendDiagnostic.clear();
    _backendUrl = QUrl();
    _backend.setArguments(arguments);
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert("PYTHONUTF8", "1");
    environment.insert("PYTHONUNBUFFERED", "1");
    _backend.setProcessEnvironment(environment);
    _backend.start();
    _deadline.start(45000);
}

void FlightLogAnalysisService::_readBackendOutput()
{
    const QByteArray bytes = _backend.readAllStandardOutput();
    _backendOutput.append(bytes);
    _backendDiagnostic = (_backendDiagnostic + QString::fromUtf8(bytes)).right(8000);
    int newline = -1;
    while ((newline = _backendOutput.indexOf('\n')) >= 0) {
        const QByteArray line = _backendOutput.left(newline).trimmed();
        _backendOutput.remove(0, newline+1);
        const QByteArray prefix("QGC_FLIGHT_REVIEW_READY=");
        if (!line.startsWith(prefix)) continue;
        const QJsonObject ready = QJsonDocument::fromJson(line.mid(prefix.size())).object();
        const QUrl url(ready.value("url").toString());
        if (ready.value("apiVersion").toInt() != 1 || url.scheme() != "http" || url.host() != "127.0.0.1" || url.port() <= 0) continue;
        _backendUrl = url;
        _deadline.stop();
        if (_current.value("state") == "starting_backend") _upload();
    }
}

void FlightLogAnalysisService::_upload()
{
    auto *multipart = new QHttpMultiPart(QHttpMultiPart::FormDataType);
    auto *file = new QFile(_current.value("logPath").toString(), multipart);
    if (!file->open(QIODevice::ReadOnly) || file->size() > 250*1024*1024) {
        delete multipart;
        _fail(tr("无法读取 ULog，或文件超过首版 250 MB 上限。"));
        return;
    }
    QHttpPart context;
    context.setHeader(QNetworkRequest::ContentDispositionHeader, "form-data; name=\"session\"");
    context.setBody(QJsonDocument(QJsonObject::fromVariantMap(_job.session)).toJson(QJsonDocument::Compact));
    multipart->append(context);
    QHttpPart log;
    log.setHeader(QNetworkRequest::ContentDispositionHeader, "form-data; name=\"filearg\"; filename=\"flight.ulg\"");
    log.setHeader(QNetworkRequest::ContentTypeHeader, "application/octet-stream");
    log.setBodyDevice(file);
    multipart->append(log);
    QNetworkRequest request(_backendUrl.resolved(QUrl("/api/v1/analyze")));
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    _setState("analyzing", tr("日志已下载，Flight Review 正在解析数值、生成图表…"));
    _reply = _network.post(request, multipart);
    multipart->setParent(_reply);
    connect(_reply, &QNetworkReply::finished, this, &FlightLogAnalysisService::_analysisFinished);
    _deadline.start(120000);
}

void FlightLogAnalysisService::_analysisFinished()
{
    if (!_reply) return;
    _deadline.stop();
    auto *reply = _reply.data();
    _reply = nullptr;
    const QByteArray body = reply->read(4*1024*1024);
    const bool success = reply->error() == QNetworkReply::NoError
        && reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200;
    const QString error = reply->errorString();
    reply->deleteLater();
    const QJsonDocument document = QJsonDocument::fromJson(body);
    if (!success || !document.isObject()) { _fail(tr("本地日志分析失败：%1 %2").arg(error, QString::fromUtf8(body.left(1000)))); return; }
    const QJsonObject analysis = document.object();
    if (analysis.value("format") != "qgc-ulog-analysis" || analysis.value("flightId").toString() != _job.session.value("flightId").toString()) {
        _fail(tr("分析结果与本次飞行 ID 不一致，未生成 AI 报告。")); return;
    }
    _analysis = analysis;
    const QJsonObject review = _analysis.value("flightReview").toObject();
    const QUrl plot = _backendUrl.resolved(QUrl(review.value("plotUrl").toString()));
    _current.insert("flightReviewUrl", plot.toString());
    _current.insert("analysisReady", true);
    _current.insert("analysisFileUrl", QUrl::fromLocalFile(QDir(_current.value("directory").toString()).filePath("analysis.json")).toString());
    QVariantList charts;
    const QString id = _analysis.value("source").toObject().value("logId").toString();
    // Only copy the small, known chart filenames from our own child process's storage.
    const QStringList chartNames{"battery", "roll", "route"};
    if (!id.isEmpty() && !id.contains('/') && !id.contains('\\') && !id.contains("..")) {
        for (const QString &name : chartNames) {
            const QString source = QDir(_backendStorage).filePath("analysis/"+id+"/"+name+".png");
            const QString target = QDir(_current.value("directory").toString()).filePath(name+".png");
            if (QFileInfo::exists(source) && (QFileInfo::exists(target) || QFile::copy(source, target)))
                charts.append(QVariantMap{{"name", name}, {"url", QUrl::fromLocalFile(target).toString()}});
        }
    }
    _current.insert("charts", charts);
    if (!_saveJson("analysis.json", _analysis)) return;
    _setState("analysis_ready", tr("数值分析与图表已保存，正在准备 AI 报告。"));
    generateAIReport();
}

void FlightLogAnalysisService::generateAIReport(const QString &question)
{
    if (_analysis.isEmpty() || _reportAI->busy()) return;
    if (_analysis.value("flightId").toString() != _job.session.value("flightId").toString())
    {
        _fail(tr("日志分析与冻结任务的飞行编号不一致，未发送 AI 报告请求。"));
        return;
    }
    QJsonObject evidence = _analysis;
    evidence.insert("taskContext", flightTaskContext(_job.session));
    QJsonObject parameters = evidence.value("parameters").toObject();
    parameters.remove("initialValues"); // Full values remain in the saved analysis.json.
    const auto bounded = [](const QJsonArray &values, int maximum) {
        QJsonArray result;
        for (qsizetype i = 0; i < values.size() && i < maximum; ++i) result.append(values.at(i));
        return result;
    };
    const QJsonArray changes = parameters.value("changes").toArray();
    parameters.insert("changes", bounded(changes, 100));
    parameters.insert("omittedChanges", qMax<qsizetype>(0, changes.size()-100));
    evidence.insert("parameters", parameters);
    const QJsonArray events = evidence.value("events").toArray();
    evidence.insert("events", bounded(events, 150));
    evidence.insert("omittedEvents", qMax<qsizetype>(0, events.size()-150));
    QJsonObject quality = evidence.value("dataQuality").toObject();
    const QJsonArray dropouts = quality.value("dropouts").toArray();
    quality.insert("dropouts", bounded(dropouts, 100));
    quality.insert("omittedDropouts", qMax<qsizetype>(0, dropouts.size()-100));
    evidence.insert("dataQuality", quality);
    if (!_saveJson("ai_input.json", evidence)) return;
    _setState("ai_running", tr("AI 正在基于日志数值生成飞行报告…"));
    _reportAI->analyzeFlightLog(evidence, question);
}

void FlightLogAnalysisService::_reportFinished(const QString &answer)
{
    if (_current.value("state") != "ai_running") return;
    _current.insert("reportText", answer);
    const QString path = QDir(_current.value("directory").toString()).filePath("report.md");
    if (!writeFile(path, answer.toUtf8())) { _fail(tr("AI 报告已生成，但保存失败；报告仍可在当前界面查看。")); return; }
    _current.insert("reportFileUrl", QUrl::fromLocalFile(path).toString());
    _setState("completed", tr("飞后日志分析完成，AI 报告已保存到本地。"));
    if (!_queue.isEmpty()) QTimer::singleShot(0, this, &FlightLogAnalysisService::_startNext);
    else _baselineTimer.start(1000);
}

void FlightLogAnalysisService::retry()
{
    if (_busy()) return;
    if (!_analysis.isEmpty()) { generateAIReport(); return; }
    if (QFileInfo::exists(_current.value("logPath").toString())) { _startBackend(); return; }
    if (!_job.session.isEmpty()) {
        _listAttempts = _waitAttempts = 0;
        _lastFinalList.clear();
        _setState("waiting_log", tr("正在重试本次日志下载…"));
        _pollTimer.start(0);
    }
}

bool FlightLogAnalysisService::_saveJson(const QString &name, const QJsonObject &object)
{
    const QString path = QDir(_current.value("directory").toString()).filePath(name);
    if (writeFile(path, QJsonDocument(object).toJson(QJsonDocument::Indented))) return true;
    _fail(tr("无法保存文件：%1").arg(path));
    return false;
}

void FlightLogAnalysisService::_setState(const QString &state, const QString &text)
{
    _current.insert("state", state);
    _current.insert("statusText", text);
    _current.insert("queuedCount", _queue.size());
    const QString directory = _current.value("directory").toString();
    if (!directory.isEmpty()) writeFile(QDir(directory).filePath("pipeline.json"), QJsonDocument(QJsonObject::fromVariantMap(_current)).toJson(QJsonDocument::Indented));
    emit changed();
}

void FlightLogAnalysisService::_fail(const QString &text)
{
    _deadline.stop();
    _pollTimer.stop();
    if (_reply) {
        _reply->disconnect(this);
        _reply->abort();
        _reply->deleteLater();
        _reply = nullptr;
    }
    _setState("error", text);
}
