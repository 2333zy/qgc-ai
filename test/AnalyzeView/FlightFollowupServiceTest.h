/**
 * @file FlightFollowupServiceTest.h
 * @brief Regress passive event explanations, evidence boundaries and local persistence.
 * @author Codex
 * @date 2026-11-13
 * @ingroup AnalyzeViewTest
 */
#pragma once

#include "UnitTest.h"

class FlightFollowupServiceTest : public UnitTest
{
    Q_OBJECT
   private slots:
    void sourceEventsPreserveUnknowns();
    void unavailableModelAndBounds();
    void evidenceOnlyAndThrottling();
    void modelToolsAreRejected();
    void endedFlightRejectsLateAnswers();
    void panelLayout();
};
