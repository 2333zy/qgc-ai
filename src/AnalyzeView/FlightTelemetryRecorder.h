#pragma once

#include "MAVLinkLib.h"

#include <QtCore/QJsonArray>
#include <QtCore/QJsonObject>
#include <QtCore/QMap>

/// Bounded, passive recording of received messages, never periodic cache reads.
class FlightTelemetryRecorder
{
public:
    explicit FlightTelemetryRecorder(qsizetype maxSamples = 100000, qint64 maxBytes = 64 * 1024 * 1024);
    void start(const QString &flightId);
    void stop(qint64 offsetMs);
    bool record(const mavlink_message_t &message, const QString &receivedAtUtc, qint64 offsetMs);
    QJsonObject summary(qint64 offsetMs) const;
    QJsonArray samples() const { return _samples; }

private:
    struct Source {
        QString message;
        QString receivedAtUtc;
        qint64 offsetMs = 0;
        int staleAfterMs = 3000;
        int received = 0;
        int stored = 0;
    };
    QString _flightId;
    QJsonArray _samples;
    QMap<QString, Source> _sources;
    qsizetype _maxSamples;
    qint64 _maxBytes;
    qint64 _bytes = 0;
    qint64 _endOffsetMs = -1;
    int _dropped = 0;
};
