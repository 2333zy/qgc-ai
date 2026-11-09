#pragma once

#include <QtCore/QJsonObject>
#include <QtCore/QObject>
#include <QtCore/QVariantMap>

class Vehicle;

/// Application-owned observations, separate from the mission-start command workflow.
/// S1 keeps sessions for the current application run; durable recording belongs to S2.
class FlightSessionService : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QVariantMap currentSession READ currentSession NOTIFY sessionChanged)
    Q_PROPERTY(QVariantList history READ history NOTIFY sessionChanged)

public:
    explicit FlightSessionService(QObject *parent = nullptr);

    QVariantMap currentSession() const { return _session; }
    QVariantList history() const { return _history; }

    QString beginSession(Vehicle *vehicle, const QVariantMap &request, const QVariantMap &readiness,
                         const QVariantMap &preflightReport, const QJsonObject &snapshot);
    void updateStartup(const QString &requestId, const QString &state, const QString &text);
    static QString routeContentHash(const QJsonObject &mission);

signals:
    void sessionChanged();

private:
    void _publish();

    QVariantMap _session;
    QVariantList _history;
};
