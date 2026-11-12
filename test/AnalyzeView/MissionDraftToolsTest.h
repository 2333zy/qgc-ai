/**
 * @file MissionDraftToolsTest.h
 * @brief Cover model draft contracts, validation and local-only side effects.
 * @author Codex
 * @date 2026-11-12
 * @ingroup AnalyzeViewTest
 */
#pragma once

#include "UnitTest.h"

class MissionDraftToolsTest : public UnitTest
{
    Q_OBJECT

   private slots:
    void createReadAndRetry();
    void invalidCreation_data();
    void invalidCreation();
    void pendingReturnHeight();
    void offlineAndScope();
    void multiTurnEdits();
    void invalidEdits_data();
    void invalidEdits();
    void appendOrderAndRetry();
    void globalAndIndividualHeights();
    void returnRequirementAndEndAction();
};
