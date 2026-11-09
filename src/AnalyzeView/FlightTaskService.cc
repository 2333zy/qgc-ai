#include "FlightTaskService.h"

FlightTaskService::FlightTaskService(QObject *parent)
    : QObject(parent)
    , _preflight(this)
{
}
