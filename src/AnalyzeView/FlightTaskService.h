#pragma once

#include <QtCore/QObject>

#include "PreflightCheckController.h"

/// Application-owned task preparation. QML pages only observe this service.
class FlightTaskService : public QObject
{
    Q_OBJECT
    Q_PROPERTY(PreflightCheckController *preflight READ preflight CONSTANT)

public:
    explicit FlightTaskService(QObject *parent = nullptr);
    PreflightCheckController *preflight() { return &_preflight; }

private:
    PreflightCheckController _preflight;
};
