#pragma once

#include "UnitTest.h"
#include <QtCore/QTemporaryDir>

class FlightTaskService;

class FlightSessionServiceTest : public UnitTest
{
    Q_OBJECT
private slots:
    void init() override;
    void cleanup() override;
    void _flightSessionBinding();
    void _flightSessionRouteIdentity();
    void _flightSessionLifecycle();
    void _flightSessionTelemetryGap();
    void _flightSessionStartOutcome_data();
    void _flightSessionStartOutcome();
    void _flightSessionConnectionIdentity();
    void _flightSessionMissionCompletion();
    void _flightSessionPanelPersistenceAndLayout();
    void _flightTelemetryValues();
    void _flightTelemetryUnknownValues();
    void _flightTelemetryBoundsAndFreshness();
    void _flightTelemetrySessionIsolation();
    void _flightRecordEndSave();
    void _flightRecordSaveFailureAndRetry();
    void _flightRecordConsecutiveSaves();
    void _flightRecordInterruptedSave();
    void _flightReportPanelPersistenceAndLayout();
private:
    bool _prepareReady(FlightTaskService &service, bool withSpeedSetting = false);
    QTemporaryDir _recordsDirectory;
    QString _previousSavePath;
};
