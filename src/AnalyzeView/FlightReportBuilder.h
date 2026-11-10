#pragma once

#include <QtCore/QCoreApplication>
#include <QtCore/QJsonObject>

/// Deterministic, local summaries of a frozen S2 recording. No vehicle or model access.
class FlightReportBuilder
{
    Q_DECLARE_TR_FUNCTIONS(FlightReportBuilder)
public:
    // Returns an empty object for unsupported, mismatched or unfinished records.
    static QJsonObject build(const QJsonObject &record);
};
