/**
 * @file MissionPlanningServiceTest.h
 * @brief Cover isolated draft validation, versions and explicit pending requirements.
 * @author Codex
 * @date 2026-11-12
 * @ingroup MissionManagerTest
 */
#pragma once

#include "UnitTest.h"

class MissionPlanningServiceTest : public UnitTest
{
    Q_OBJECT

   private slots:
    void validDraftAndIdempotence();
    void invalidInput_data();
    void invalidInput();
    void versionedReplacementAndCancel();
    void pendingReturnHeightAndLanding();
    void waypointIdentityAndBounds();
    void nativeMissionItems();
    void nativeLanding();
    void planFileRoundTrip();
    void nativeDraftIsolation();
    void applicationPreservesOtherPlanData();
    void applicationConflictsAndDismissal();
    void applicationScopeAndPendingRequirements();
    void localApplicationDoesNotCommandAircraft();
};
