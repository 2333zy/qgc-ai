/**
 * @file MissionPlanSummary.cc
 * @brief Derive mission explanations from actual uploaded items, keeping unknowns explicit.
 * @author Codex
 * @date 2026-11-11
 * @ingroup AnalyzeView
 */
#include "MissionPlanSummary.h"

#include <QtCore/QCryptographicHash>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <cmath>

#include "QGCMAVLink.h"

namespace
{
constexpr int PARAMETER_COUNT = 7;
constexpr double PARAMETER_EPSILON = 1e-6;
constexpr double MAX_LATITUDE_DEG = 90.0;
constexpr double MAX_LONGITUDE_DEG = 180.0;

bool nearValue(const QJsonValue &value, double expected)
{
    return value.isDouble() && std::isfinite(value.toDouble()) &&
           std::abs(value.toDouble() - expected) < PARAMETER_EPSILON;
}

bool isGlobalFrame(int frame)
{
    return frame == MAV_FRAME_GLOBAL || frame == MAV_FRAME_GLOBAL_INT || frame == MAV_FRAME_GLOBAL_RELATIVE_ALT ||
           frame == MAV_FRAME_GLOBAL_RELATIVE_ALT_INT || frame == MAV_FRAME_GLOBAL_TERRAIN_ALT ||
           frame == MAV_FRAME_GLOBAL_TERRAIN_ALT_INT;
}
}  // namespace

bool MissionPlanSummary::isStandardSpeedSetting(const QJsonObject &item)
{
    if (item.value("command").toInt(-1) != MAV_CMD_DO_CHANGE_SPEED ||
        item.value("frame").toInt(-1) != MAV_FRAME_MISSION || !item.value("autoContinue").toBool())
    {
        return false;
    }
    const QJsonArray parameters = item.value("parameters").toArray();
    if (parameters.size() != PARAMETER_COUNT)
    {
        return false;
    }
    for (const QJsonValue &parameter : parameters)
    {
        if (!parameter.isDouble() || !std::isfinite(parameter.toDouble()))
        {
            return false;
        }
    }
    // Match SpeedSection, so a throttle or relative-speed command is never silently skipped at start.
    return (nearValue(parameters.at(0), 0.0) || nearValue(parameters.at(0), 1.0)) &&
           parameters.at(1).toDouble() > 0.0 && nearValue(parameters.at(2), -1.0) && nearValue(parameters.at(3), 0.0) &&
           nearValue(parameters.at(4), 0.0) && nearValue(parameters.at(5), 0.0) && nearValue(parameters.at(6), 0.0);
}

QString MissionPlanSummary::describeAltitude(const QJsonObject &item, QStringList &unknowns)
{
    const QJsonArray parameters = item.value("parameters").toArray();
    const int frame = item.value("frame").toInt(-1);
    if (parameters.size() != PARAMETER_COUNT || !parameters.at(6).isDouble() ||
        !std::isfinite(parameters.at(6).toDouble()) || !isGlobalFrame(frame))
    {
        unknowns.append(tr("One or more navigation altitudes or reference frames cannot be interpreted."));
        return tr("altitude or reference unknown");
    }
    const QString altitude = QString::number(parameters.at(6).toDouble(), 'g', 8);
    if (frame == MAV_FRAME_GLOBAL_RELATIVE_ALT || frame == MAV_FRAME_GLOBAL_RELATIVE_ALT_INT)
    {
        return tr("%1 m relative to Home").arg(altitude);
    }
    if (frame == MAV_FRAME_GLOBAL_TERRAIN_ALT || frame == MAV_FRAME_GLOBAL_TERRAIN_ALT_INT)
    {
        return tr("%1 m above terrain").arg(altitude);
    }
    return tr("%1 m AMSL").arg(altitude);
}

QString MissionPlanSummary::describePosition(const QJsonObject &item, QStringList &unknowns)
{
    const QJsonArray parameters = item.value("parameters").toArray();
    if (parameters.size() != PARAMETER_COUNT || !isGlobalFrame(item.value("frame").toInt(-1)))
    {
        unknowns.append(tr("One or more navigation coordinates cannot be interpreted as WGS84."));
        return tr("coordinates unknown");
    }
    const QJsonValue latitude = parameters.at(4);
    const QJsonValue longitude = parameters.at(5);
    if (!latitude.isDouble() || !longitude.isDouble() || !std::isfinite(latitude.toDouble()) ||
        !std::isfinite(longitude.toDouble()) || std::abs(latitude.toDouble()) > MAX_LATITUDE_DEG ||
        std::abs(longitude.toDouble()) > MAX_LONGITUDE_DEG)
    {
        unknowns.append(tr("One or more navigation coordinates are missing or outside the valid range."));
        return tr("coordinates unknown");
    }
    if (nearValue(latitude, 0.0) || nearValue(longitude, 0.0))
    {
        // Some commands use zero coordinates as a current-position sentinel. Do not invent a destination.
        unknowns.append(tr("Zero navigation coordinates may select the current position; verify in QGC."));
    }
    return tr("latitude %1, longitude %2")
        .arg(QString::number(latitude.toDouble(), 'f', 7), QString::number(longitude.toDouble(), 'f', 7));
}

QString MissionPlanSummary::describeSpeed(const QJsonObject &item, QStringList &unknowns)
{
    if (!isStandardSpeedSetting(item))
    {
        unknowns.append(tr("A nonstandard speed/throttle action is present; its effect needs manual review."));
        return tr("Speed/throttle action; effect not interpreted");
    }
    const QJsonArray parameters = item.value("parameters").toArray();
    const QString speed = QString::number(parameters.at(1).toDouble(), 'g', 8);
    return nearValue(parameters.at(0), 1.0) ? tr("Set target ground speed to %1 m/s").arg(speed)
                                            : tr("Set target airspeed to %1 m/s").arg(speed);
}

QJsonObject MissionPlanSummary::describeItem(const QJsonObject &item, QStringList &unknowns)
{
    const int command = item.value("command").toInt(-1);
    QString description;
    if (command == MAV_CMD_NAV_TAKEOFF || command == MAV_CMD_NAV_WAYPOINT || command == MAV_CMD_NAV_LAND)
    {
        const QString altitude = describeAltitude(item, unknowns);
        const QString position = describePosition(item, unknowns);
        if (command == MAV_CMD_NAV_TAKEOFF)
        {
            description = tr("Take off to %1; %2").arg(altitude, position);
        }
        else if (command == MAV_CMD_NAV_LAND)
        {
            description = tr("Land at %1; target altitude %2").arg(position, altitude);
        }
        else
        {
            description = tr("Fly to %1 at %2").arg(position, altitude);
            const QJsonArray parameters = item.value("parameters").toArray();
            if (!parameters.isEmpty() && parameters.at(0).isDouble() && parameters.at(0).toDouble() > 0.0)
            {
                description += tr("; hold for %1 s").arg(parameters.at(0).toDouble());
            }
        }
    }
    else if (command == MAV_CMD_NAV_RETURN_TO_LAUNCH)
    {
        description = tr("Enter Return mode; destination, height and landing follow the flight-controller settings");
    }
    else if (command == MAV_CMD_DO_CHANGE_SPEED)
    {
        description = describeSpeed(item, unknowns);
    }
    else
    {
        description = tr("Mission action %1; behavior not interpreted").arg(command);
        unknowns.append(
            tr("Uninterpreted actions may change execution order or behavior; review the full route in QGC."));
    }
    if (!item.value("autoContinue").toBool())
    {
        description += tr("; automatic continuation is disabled");
    }
    return {{"sequenceNumber", item.value("sequenceNumber")},
            {"command", command},
            {"description", description},
            {"frame", item.value("frame")},
            {"parameters", item.value("parameters")}};
}

QJsonObject MissionPlanSummary::build(const QJsonObject &mission)
{
    const QJsonArray items = mission.value("items").toArray();
    const bool is_available = mission.value("available").toBool() && !items.isEmpty();
    const QString revision = QString::fromLatin1(
        QCryptographicHash::hash(QJsonDocument(items).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256)
            .toHex());
    QJsonObject result{{"schemaVersion", 1},
                       {"source", "vehicle_uploaded"},
                       {"sourceDescription", "QGC MissionManager synchronized vehicle mission; not a PlanView draft"},
                       {"available", is_available},
                       {"contentRevision", revision},
                       {"vehicleId", mission.value("vehicleId")},
                       {"syncState", mission.value("syncState")},
                       {"currentIndex", mission.value("currentIndex")},
                       {"itemCount", items.size()},
                       {"items", items},
                       {"estimatedDurationS", QJsonValue::Null}};
    if (!is_available)
    {
        result.insert("summaryText", tr("No synchronized uploaded mission is available to describe."));
        result.insert("unknowns", QJsonArray{tr("Upload a route and wait for synchronization to complete.")});
        return result;
    }
    QStringList unknowns{
        tr("Flight duration and actual achieved speed cannot be determined from mission items alone.")};
    QJsonArray steps;
    QStringList lines{tr("Aircraft %1: %2 uploaded mission items, listed in stored order.")
                          .arg(mission.value("vehicleId").toInt())
                          .arg(items.size())};
    bool has_speed = false;
    for (const QJsonValue &value : items)
    {
        const QJsonObject item = value.toObject();
        const QJsonObject step = describeItem(item, unknowns);
        steps.append(step);
        lines.append(
            tr("Item %1: %2").arg(item.value("sequenceNumber").toInt(-1)).arg(step.value("description").toString()));
        has_speed = has_speed || isStandardSpeedSetting(item);
    }
    const int last_command = items.last().toObject().value("command").toInt(-1);
    const QString end_action = last_command == MAV_CMD_NAV_RETURN_TO_LAUNCH ? QStringLiteral("return_to_launch")
                               : last_command == MAV_CMD_NAV_LAND           ? QStringLiteral("land")
                                                                            : QStringLiteral("unknown");
    if (end_action == QStringLiteral("return_to_launch"))
    {
        unknowns.append(
            tr("Return height, destination and landing behavior have not been read from flight-controller settings."));
    }
    else if (end_action == QStringLiteral("unknown"))
    {
        unknowns.append(
            tr("The final item does not explicitly request Return or Land; the ending behavior is unknown."));
    }
    if (!has_speed)
    {
        unknowns.append(
            tr("No standard target speed is specified in this mission; flight-controller defaults were not read."));
    }
    unknowns.removeDuplicates();
    result.insert("steps", steps);
    result.insert("endAction", end_action);
    result.insert("hasExplicitSpeed", has_speed);
    result.insert("unknowns", QJsonArray::fromStringList(unknowns));
    result.insert("summaryText", lines.join(QLatin1Char('\n')));
    return result;
}
