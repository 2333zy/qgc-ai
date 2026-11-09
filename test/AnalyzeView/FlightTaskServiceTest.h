#pragma once

#include "UnitTest.h"

class FlightTaskService;

class FlightTaskServiceTest : public UnitTest
{
    Q_OBJECT
private slots:
    void _proposalRequiresReadiness();
    void _proposalBindingAndCancellation();
    void _proposalInvalidation_data();
    void _proposalInvalidation();
    void _proposalRequiresMissionStart_data();
    void _proposalRequiresMissionStart();
private:
    void _prepareReady(FlightTaskService &service);
};
