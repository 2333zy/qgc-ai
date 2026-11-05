/****************************************************************************
 *
 * (c) 2009-2024 QGROUNDCONTROL PROJECT <http://www.qgroundcontrol.org>
 *
 * QGroundControl is licensed according to the terms in the file
 * COPYING.md in the root of the source code directory.
 *
 ****************************************************************************/

#pragma once

#include <libevents_includes.h>

#include <QtCore/QObject>
#include <QtCore/QDateTime>
#include <QtCore/QElapsedTimer>
#include <QtCore/QString>

class QmlObjectListModel;

class HealthAndArmingCheckProblem : public QObject
{
    Q_OBJECT
public:
    HealthAndArmingCheckProblem(const QString& message, const QString& description, const QString& severity)
    : _message(message), _description(description), _severity(severity) {}

    Q_PROPERTY(QString message                            READ message                CONSTANT)
    Q_PROPERTY(QString description                        READ description            CONSTANT)
    Q_PROPERTY(QString severity                           READ severity               CONSTANT)
    Q_PROPERTY(bool expanded                              READ expanded               WRITE setExpanded NOTIFY expandedChanged)

    const QString& message() const { return _message; }
    const QString& description() const { return _description; }
    const QString& severity() const { return _severity; }

    bool expanded() const { return _expanded; }
    void setExpanded(bool expanded) { _expanded = expanded; emit expandedChanged(); }

signals:
    void expandedChanged();
private:
    const QString _message;
    const QString _description;
    const QString _severity;
    bool _expanded{false};
};


class HealthAndArmingCheckReport : public QObject
{
    Q_OBJECT
    Q_MOC_INCLUDE("QmlObjectListModel.h")
public:

    Q_PROPERTY(bool supported                              READ supported               NOTIFY updated)
    Q_PROPERTY(bool canArm                                 READ canArm                  NOTIFY updated)
    Q_PROPERTY(bool canTakeoff                             READ canTakeoff              NOTIFY updated)
    Q_PROPERTY(bool canStartMission                        READ canStartMission         NOTIFY updated)
    Q_PROPERTY(bool hasWarningsOrErrors                    READ hasWarningsOrErrors     NOTIFY updated)
    Q_PROPERTY(QString gpsState                            READ gpsState                NOTIFY updated)
    Q_PROPERTY(QmlObjectListModel* problemsForCurrentMode  READ problemsForCurrentMode  NOTIFY updated)

    HealthAndArmingCheckReport(QObject *parent = nullptr);
    virtual ~HealthAndArmingCheckReport();

    bool supported() const { return _supported; }
    bool canArm() const { return valid() && _canArm; }
    bool canTakeoff() const { return takeoffCheckAvailable() && _canTakeoff; }
    bool canStartMission() const { return missionCheckAvailable() && _canStartMission; }
    bool hasWarningsOrErrors() const { return _hasWarningsOrErrors; }
    bool valid() const { return _supported && _cacheValid && _currentModeGroup >= 0; }
    bool takeoffCheckAvailable() const { return valid() && _takeoffModeGroup >= 0 && _evaluatedTakeoffModeGroup == _takeoffModeGroup; }
    bool missionCheckAvailable() const { return valid() && _missionModeGroup >= 0 && _evaluatedMissionModeGroup == _missionModeGroup; }
    int currentModeGroup() const { return _currentModeGroup; }
    QDateTime lastReportDecodedAtUtc() const { return _lastReportDecodedAtUtc; }
    qint64 reportAgeSinceDecodeMs() const { return _reportDecodedAge.isValid() ? _reportDecodedAge.elapsed() : -1; }

    const QString& gpsState() const { return _gpsState; }

    QmlObjectListModel* problemsForCurrentMode() { return _problemsForCurrentMode; }

    void update(uint8_t compid, const events::HealthAndArmingChecks::Results& results, int flightModeGroup, bool newReport = true);
    void invalidate();

    void setModeGroups(int takeoffModeGroup, int missionModeGroup);

signals:
    void updated();

private:
    bool _supported{false};
    bool _cacheValid{false};
    int _currentModeGroup{-1};
    int _evaluatedTakeoffModeGroup{-1};
    int _evaluatedMissionModeGroup{-1};
    QDateTime _lastReportDecodedAtUtc;
    QElapsedTimer _reportDecodedAge;
    bool _canArm{true}; ///< whether arming is possible for the current mode
    bool _canTakeoff{true};
    bool _canStartMission{true};
    bool _hasWarningsOrErrors{false};
    QString _gpsState{};

    int _takeoffModeGroup{-1};
    int _missionModeGroup{-1};

    QmlObjectListModel* _problemsForCurrentMode = nullptr; ///< list of HealthAndArmingCheckProblem*
};

