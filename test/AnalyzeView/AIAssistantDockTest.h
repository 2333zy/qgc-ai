#pragma once

#include "UnitTest.h"

class AIAssistantDockTest : public UnitTest
{
    Q_OBJECT
private slots:
    void _resizeAndRetainConversation();
    void _narrowLayoutAndWidthPersistence();
    void _mainWindowIntegration();
};
