/**
 * @file MissionPlanSummaryTest.h
 * @brief Regression coverage for uploaded mission facts and unknown settings.
 * @author Codex
 * @date 2026-11-11
 * @ingroup AnalyzeViewTest
 */
#pragma once

#include "UnitTest.h"

class MissionPlanSummaryTest : public UnitTest
{
    Q_OBJECT

   private slots:
    void uploadedFacts();
    void unavailableMission();
    void altitudeFrames_data();
    void altitudeFrames();
    void invalidAndUnknownActions();
    void revisionTracksContent();
};
