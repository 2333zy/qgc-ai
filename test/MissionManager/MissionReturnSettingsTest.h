/**
 * @file MissionReturnSettingsTest.h
 * @brief Check cached return facts, missing fields and parameter metadata constraints.
 * @author Codex
 * @date 2026-11-12
 * @ingroup MissionManagerTest
 */
#pragma once

#include "UnitTest.h"

class MissionReturnSettingsTest : public UnitTest
{
    Q_OBJECT

   private slots:
    void unavailable();
    void aircraftFactsAndBounds();
};
