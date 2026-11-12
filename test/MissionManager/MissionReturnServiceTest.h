/**
 * @file MissionReturnServiceTest.h
 * @brief Exercise native parameter writes, independent reads and stale draft/aircraft bindings.
 * @author Codex
 * @date 2026-11-12
 * @ingroup MissionManagerTest
 */
#pragma once

#include "UnitTest.h"

class MissionReturnServiceTest : public UnitTest
{
    Q_OBJECT

   private slots:
    void separateHumanToken();
    void writeAndReadback();
    void equalValueDoesNotWrite();
    void failures_data();
    void failures();
    void invalidation_data();
    void invalidation();
    void changedImmediatelyBeforeWrite_data();
    void changedImmediatelyBeforeWrite();
    void parameterThenMissionFailure();
    void armedDuringReadback();
};
