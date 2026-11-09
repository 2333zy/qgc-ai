#pragma once

#include <QtCore/QCoreApplication>
#include <QtCore/QJsonObject>
#include <QtCore/QString>

/// Pure, read-only checks over an immutable QGC snapshot. No model or vehicle commands.
class PreflightCheckEngine
{
    Q_DECLARE_TR_FUNCTIONS(PreflightCheckEngine)
public:
    struct Profile {
        QString id = QStringLiteral("battery-health-trial");
        int version = 3;
        double minimumBatteryPercent = 40.0;
        qint64 maximumTelemetryAgeMs = 5000;
    };

    static QJsonObject evaluate(const QJsonObject &snapshot, const Profile &profile);
    static QString statusText(const QString &status);
};
