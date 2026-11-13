/**
 * @file AIAssistantDockTest.h
 * @brief Verify the retained sidebar, compact task stages and on-demand detail navigation.
 * @author Codex (compact UI update)
 * @date 2026-11-13 (compact UI update)
 * @ingroup AnalyzeViewTest
 */
#pragma once

#include "UnitTest.h"

class AIAssistantDockTest : public UnitTest
{
    Q_OBJECT
private slots:
    void _resizeAndRetainConversation();
    void _narrowLayoutAndWidthPersistence();
    void _compactTaskStages();
    void _mainWindowIntegration();
};
