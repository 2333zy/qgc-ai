/****************************************************************************
 *
 * (c) 2009-2024 QGROUNDCONTROL PROJECT <http://www.qgroundcontrol.org>
 *
 * QGroundControl is licensed according to the terms in the file
 * COPYING.md in the root of the source code directory.
 *
 ****************************************************************************/

/**
 * @file AIDiagnosticControllerTest.h
 * @brief Regression coverage for diagnostic tools and mission proposal boundaries.
 * @author lvguofei; Codex (M1 updates)
 * @date 2026-08-11
 * @ingroup AnalyzeViewTest
 */
#pragma once

#include "UnitTest.h"
#include <QtCore/QJsonObject>

class AIDiagnosticController;

class AIDiagnosticControllerTest : public UnitTest
{
    Q_OBJECT

private slots:
    void _assistantPagesLoad_test();
    void _missionIntent_data();
    void _missionIntent();
    void _localMissionRequestDoesNotUseNetwork();
    void _missionToolsCannotAuthorizeFlight();
    void _missionPlanToolReadsVehicleOnly();
    void _returnSettingsToolIsReadOnly();
    void monitoringToolHasNoControl();
    void _missionRequestUsesModel_data();
    void _missionRequestUsesModel();
    void _modelCanPrepareAdditionalMissionExpression();
    void _readOnlyMissionQuestionCannotPrepare_data();
    void _readOnlyMissionQuestionCannotPrepare();
    void _missionModelFailureKeepsFacts();
    void _missionModelCannotBypassBlockedPermission();
    void _streamedMissionExplanationWaitsForFinalAnswer();
    void _missionPlanBindingSurvivesRouteChange();
    void _modelCannotReplaceBoundMissionProposal_data();
    void _modelCannotReplaceBoundMissionProposal();
    void _settingsCompatibilityAlias_test();
    void _freshAIConnectionIsEmpty();
    void _clearAIConnectionSettings();
    void _contextSchemaWithoutVehicle_test();
    void _responseLanguagePolicy_test();
    void _providerPresetAndEndpointNormalization_test();
    void _streamingDeltaAssembly_test();
    void _toolArgumentValidation_test();
    void _offlineDraftConversation();
    void _draftMultiTurnConversation();
    void _draftConflictRecovery();
    void _planningToolsDoNotCommandAircraft();
    void _modelFailurePreservesDraft();
    void _vehicleStatusTopic_test();
    void _vehicleStatusUnavailable_test();
    void _factGroupAvailability_test();
    void _factGroupFreshness_test();
    void _partialTelemetryDoesNotRefreshFields_test();
    void _parameterReadStates_test();
    void _parameterSearchPagination_test();
    void _healthReportUnknownPermissions_test();
    void _linkStatusUnknownFields_test();
    void _linkStatusConnectedAndLost_test();
    void _sensorConsoleCaptureStates_test();
    void _sensorConsoleGpsEvidence_test();
    void _consoleParameterExactValue_test();
    void _consoleParameterComponentBoundary_test();
    void _requestMessageValidationAndEvidence_test();
    void _requestMessageOldGenerationIsolation_test();
    void _toolBatchApprovalPreservesRemainingCalls_test();
    void _messageIntervalBoundsAndAck_test();
    void _messageIntervalRestoreSurvivesController_test();
    void _multiRoundToolConversation_test();
    void _automaticQueriesKeepToolLoop_test();
    void _toolRoundAndBatchBudgets_test();
    void _approvalRejectionCompletesBatch_test();
    void _malformedToolCallsAndStreamBounds_test();
    void _px4ProviderBoundaryAndPolicy_test();
    void _vehicleSwitchAndStaleEventIsolation_test();
    void _externalVisionInputPresentButNotConfigured_test();
    void _externalVisionFusionControl_test();
    void _externalVisionInvalidPayload_test();
    void _externalVisionUnavailableAndUnknown_test();
    void _externalVisionRoutingAndSafety_test();
    void _flightLogEvidenceHasNoLiveVehicleTools_test();

private:
    QJsonObject _immediateToolResult(AIDiagnosticController &controller, const QString &name, const QJsonObject &arguments = QJsonObject());
    void _prepareToolConversation(AIDiagnosticController &controller, Vehicle *vehicle);
    bool _provideReadyMission();
};
