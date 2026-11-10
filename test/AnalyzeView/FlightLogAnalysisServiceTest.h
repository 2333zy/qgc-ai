#pragma once
#include "UnitTest.h"

class FlightLogAnalysisServiceTest : public UnitTest
{
    Q_OBJECT
private slots:
    void _logMatchingUsesChangesAndFlightWindow();
    void _ambiguousLogsAreNotResolvedByNewestId();
    void _unmatchedClockNeedsSelection();
    void _panelLoads();
    void _analysisToAIAndLocalReport();
};
