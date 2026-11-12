/**
 * @file MissionDraftUiTest.h
 * @brief Verify deterministic input, isolated map preview and explicit application UI.
 * @author Codex
 * @date 2026-11-12
 * @ingroup MissionManagerTest
 */
#pragma once

#include "UnitTest.h"

class MissionDraftUiTest : public UnitTest
{
    Q_OBJECT

   private slots:
    void inputPreviewAndCancel();
    void pendingRequirementsAndApplySignal();
    void mapMatchesNativeDraft();
    void mainWindowApplication();
    void externalDraftUpdates();
    void aiPreviewNavigation();
    void confirmedUploadAndAutomaticExplanation();
    void returnSettingConfirmation();
};
