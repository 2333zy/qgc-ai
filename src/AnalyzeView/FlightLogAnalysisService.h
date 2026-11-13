/**
 * @file FlightLogAnalysisService.h
 * @brief Post-flight transfer, local analysis and evidence-only task reports.
 * @author Original contributors: see Git history; Codex (M6 report context)
 * @date 2026-11-13 (M6 report context)
 * @ingroup AnalyzeView
 */
#pragma once

#include <QtCore/QDateTime>
#include <QtCore/QHash>
#include <QtCore/QJsonObject>
#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtCore/QProcess>
#include <QtCore/QQueue>
#include <QtCore/QTimer>
#include <QtCore/QUrl>
#include <QtCore/QVariantMap>
#include <QtNetwork/QNetworkAccessManager>

class AIDiagnosticController;
class FlightSessionService;
class LogDownloadController;
class QNetworkReply;
class Vehicle;

/// Post-flight log transfer, local numerical analysis, and an evidence-only AI report.
class FlightLogAnalysisService : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QVariantMap current READ current NOTIFY changed)
    Q_PROPERTY(bool enabled READ enabled WRITE setEnabled NOTIFY enabledChanged)

public:
    explicit FlightLogAnalysisService(FlightSessionService *sessions, QObject *parent = nullptr);
    ~FlightLogAnalysisService() override;
    QVariantMap current() const { return _current; }
    bool enabled() const { return _enabled; }
    void setEnabled(bool enabled);
    Q_INVOKABLE void chooseLog(uint logId);
    Q_INVOKABLE void retry();
    Q_INVOKABLE void analyzeLocalFile(const QUrl &url);
    /**
     * @brief Analyze ULog evidence with the same flight's frozen task context, never live vehicle state.
     * @param question Optional report focus; an empty string requests the standard evidence-based report.
     */
    Q_INVOKABLE void generateAIReport(const QString &question = QString());

signals:
    void changed();
    void enabledChanged();

private:
    friend class FlightLogAnalysisServiceTest;
    struct Job {
        QVariantMap session;
        QPointer<Vehicle> vehicle;
        quint64 uid = 0;
        QVariantList baseline;
        bool baselineValid = false;
    };
    static QVariantList matchingLogs(const QVariantList &before, bool baselineValid,
                                    const QVariantList &after, const QVariantMap &session);
    void _observeVehicle(Vehicle *vehicle);
    void _captureBaseline();
    void _beginSession(Vehicle *vehicle, const QVariantMap &session);
    void _landed(Vehicle *vehicle, const QVariantMap &session);
    void _startNext();
    void _pollLogs();
    void _listCompleted(Vehicle *vehicle, bool complete);
    void _download(uint id, bool manual);
    void _downloadCompleted(Vehicle *vehicle, uint id, const QString &path);
    bool _sameVehicle() const;
    bool _busy() const;
    bool _prepareDirectory();
    void _startBackend();
    void _readBackendOutput();
    void _upload();
    void _analysisFinished();
    void _reportFinished(const QString &answer);
    void _setState(const QString &state, const QString &text);
    void _fail(const QString &text);
    bool _saveJson(const QString &name, const QJsonObject &object);
    QString _reportRoot() const;

    LogDownloadController *_downloads = nullptr;
    AIDiagnosticController *_reportAI = nullptr;
    QNetworkAccessManager _network;
    QPointer<QNetworkReply> _reply;
    QProcess _backend;
    QTimer _pollTimer;
    QTimer _deadline;
    QTimer _baselineTimer;
    QByteArray _backendOutput;
    QString _backendDiagnostic;
    QUrl _backendUrl;
    QString _backendStorage;
    QVariantMap _current;
    QJsonObject _analysis;
    Job _job;
    QHash<QString, Job> _started;
    QQueue<Job> _queue;
    QPointer<Vehicle> _baselineVehicle;
    QPointer<Vehicle> _observedVehicle;
    QList<QMetaObject::Connection> _vehicleConnections;
    QVariantList _baseline;
    QDateTime _baselineAt;
    QVariantList _lastFinalList;
    int _listingPurpose = 0; // 1: idle baseline, 2: landed-flight match
    int _listAttempts = 0;
    int _waitAttempts = 0;
    uint _expectedLogId = 0;
    bool _enabled = true;
};
