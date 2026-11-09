#pragma once

#include "PreflightCheckEngine.h"

#include <QtCore/QElapsedTimer>
#include <QtCore/QJsonArray>
#include <QtCore/QList>
#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtCore/QTimer>
#include <QtCore/QVariant>

class Vehicle;

/// Manual local checks. This controller never invokes the model or sends vehicle commands.
class PreflightCheckController : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(bool canCheck READ canCheck NOTIFY canCheckChanged)
    Q_PROPERTY(double minimumBatteryPercent READ minimumBatteryPercent WRITE setMinimumBatteryPercent NOTIFY profileChanged)
    Q_PROPERTY(QVariantMap report READ report NOTIFY reportChanged)
    Q_PROPERTY(QVariantList reportHistory READ reportHistory NOTIFY reportChanged)
    Q_PROPERTY(bool resultCurrent READ resultCurrent NOTIFY resultCurrentChanged)
    Q_PROPERTY(QString statusText READ statusText NOTIFY statusTextChanged)
    Q_PROPERTY(QVariantMap missionReadiness READ missionReadiness NOTIFY missionReadinessChanged)
    Q_PROPERTY(bool canConfirmMission READ canConfirmMission NOTIFY missionReadinessChanged)

public:
    explicit PreflightCheckController(QObject *parent = nullptr);
    bool busy() const { return _busy; }
    bool canCheck() const;
    double minimumBatteryPercent() const { return _profile.minimumBatteryPercent; }
    void setMinimumBatteryPercent(double percent);
    QVariantMap report() const { return _report.toVariantMap(); }
    QVariantList reportHistory() const { return _history.toVariantList(); }
    bool resultCurrent() const { return _resultCurrent; }
    QString statusText() const { return _statusText; }
    QVariantMap missionReadiness() const;
    bool canConfirmMission() const { return missionReadiness().value(QStringLiteral("canConfirm")).toBool(); }

    Q_INVOKABLE void startCheck();
    Q_INVOKABLE void cancel();

signals:
    void busyChanged();
    void canCheckChanged();
    void profileChanged();
    void reportChanged();
    void resultCurrentChanged();
    void statusTextChanged();
    void missionReadinessChanged();

private:
    friend class PreflightCheckTest;
    friend class FlightTaskService;
    void _bindVehicle(Vehicle *vehicle);
    void _sample();
    void _finish(QJsonObject report, bool timedOut);
    void _invalidate(const QString &reason);
    void _setBusy(bool busy);
    void _setStatus(const QString &status);
    void _connectionChanged();
    QJsonObject _capture() const;
    static QJsonArray _verdicts(const QJsonObject &report);
    static QString _missionSignature(const QJsonObject &snapshot);
    void _notifyReadiness();

    QPointer<Vehicle> _vehicle;
    QList<QMetaObject::Connection> _vehicleConnections;
    QTimer _timer;
    QElapsedTimer _wait;
    PreflightCheckEngine::Profile _profile;
    PreflightCheckEngine::Profile _runProfile;
    QJsonObject _report;
    QJsonArray _history;
    QVariantMap _lastReadiness;
    QString _checkId;
    QString _sessionId;
    QString _startedAtUtc;
    QString _statusText;
    quint64 _connectionGeneration = 0;
    quint64 _runGeneration = 0;
    bool _busy = false;
    bool _resultCurrent = false;
    int _dataWaitTimeoutMs = 10000;
};
