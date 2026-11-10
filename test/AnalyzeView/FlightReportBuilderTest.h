#pragma once

#include "UnitTest.h"

class FlightReportBuilderTest : public UnitTest
{
    Q_OBJECT
private slots:
    void _batteryStatisticsAndEvidence();
    void _unknownValuesAndSingleSample();
    void _coverageAndGaps();
    void _initialTelemetryWait_data();
    void _initialTelemetryWait();
    void _realGapsRemainPartial_data();
    void _realGapsRemainPartial();
    void _outcomes_data();
    void _outcomes();
    void _recordIdentityAndBounds();
    void _messageChunksAndLimits();
};
