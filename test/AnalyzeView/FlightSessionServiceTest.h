#pragma once

#include "UnitTest.h"

class FlightTaskService;

class FlightSessionServiceTest : public UnitTest
{
    Q_OBJECT
private slots:
    void _flightSessionBinding();
    void _flightSessionRouteIdentity();
private:
    bool _prepareReady(FlightTaskService &service, bool withSpeedSetting = false);
};
