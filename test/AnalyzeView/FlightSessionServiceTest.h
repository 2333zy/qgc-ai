#pragma once

#include "UnitTest.h"

class FlightTaskService;

class FlightSessionServiceTest : public UnitTest
{
    Q_OBJECT
private slots:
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
private:
    bool _prepareReady(FlightTaskService &service, bool withSpeedSetting = false);
};
