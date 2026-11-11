#pragma once

#include "UnitTest.h"

class PreflightCheckTest : public UnitTest
{
    Q_OBJECT
private slots:
    void _batteryThreshold_data();
    void _batteryThreshold();
    void _missingAndStaleBattery_data();
    void _missingAndStaleBattery();
    void _reportedBatteryFaults_data();
    void _reportedBatteryFaults();
    void _positionChecks_data();
    void _positionChecks();
    void _positionSnapshotAdapter();
    void _homeChecks_data();
    void _homeChecks();
    void _homeSnapshotAdapter();
    void _missionRoute();
    void _prerequisites();
    void _multipleBatteriesAndIncompleteEvidence();
    void _batteryTelemetryAdapter();
    void _missionSnapshotAdapter();
    void _missionSyncStatus();
    void _missionUploadInvalidatesResult();
    void _healthPermissions_data();
    void _healthPermissions();
    void _missionPermission_data();
    void _missionPermission();
    void _missionPermissionAdapter();
    void _healthModeAndProblems();
    void _healthCacheLifecycle();
    void _healthInvalidatedOnLinkLoss();
    void _manualCheckWithoutVehicle();
    void _manualCheckTimeoutAndHistory();
    void _manualCheckCancelAndVehicleSwitch();
    void _manualCheckAcceptsArrivingHealthReport();
    void _manualResultInvalidationPreservesEvidence();
    void _missionReadinessStates();
    void _missionReadinessInvalidation_data();
    void _missionReadinessInvalidation();
    void _missionReadinessRequiresRecheck();
    void _applicationOwnedServiceDoesNotAutoCheck();
    void _panelLoadsAndDisplaysEvidence();
};
