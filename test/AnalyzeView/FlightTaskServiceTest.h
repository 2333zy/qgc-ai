/**
 * @file FlightTaskServiceTest.h
 * @brief Mission permission, proposal binding and native takeoff authorization regressions.
 * @author Codex
 * @date 2026-11-11
 * @ingroup AnalyzeViewTest
 */
#pragma once

#include "UnitTest.h"

class FlightTaskService;

class FlightTaskServiceTest : public UnitTest
{
    Q_OBJECT
private slots:
    void _proposalRequiresReadiness();
    void _nativeReadiness_data();
    void _nativeReadiness();
    void _proposalBindingAndCancellation();
    void _explanationBeforeTakeoffCard();
    void _explanationRevalidation_data();
    void _explanationRevalidation();
    void _confirmationDeadlineStartsAfterExplanation();
    void _proposalInvalidation_data();
    void _proposalInvalidation();
    void _proposalRequiresMissionStart_data();
    void _proposalRequiresMissionStart();
    void _missionSpeedPrefix_data();
    void _missionSpeedPrefix();
    void _confirmationRevalidates_data();
    void _confirmationRevalidates();
    void _enforcedQGCChecklist();
    void _missionStartIsConfirmedByTelemetry_data();
    void _missionStartIsConfirmedByTelemetry();
    void _missionStartHomeUpdateAfterArming_data();
    void _missionStartHomeUpdateAfterArming();
    void _missionStartFailure_data();
    void _missionStartFailure();
    void _missionStartInterrupted_data();
    void _missionStartInterrupted();
    void _missionStartInterruptedAfterArming_data();
    void _missionStartInterruptedAfterArming();
    void _missionChatPreparesCardOnly();
    void _missionPanelPersistenceAndLayout();
    void _missionPanelSingleTakeoffClick();
    void verifiedDraftSessionBinding();
    void verifiedReturnSettingSessionBinding();
    void changedReturnSettingInvalidatesTakeoff();
    void editedDraftInvalidatesTakeoff();
    void monitoringTopicBinding();

   private:
    bool _prepareReady(FlightTaskService &service, bool withSpeedSetting = false);
};
