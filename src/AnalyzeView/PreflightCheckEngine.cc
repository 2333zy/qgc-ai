#include "PreflightCheckEngine.h"

#include "QGCMAVLink.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDateTime>
#include <QtCore/QJsonArray>
#include <QtCore/QStringList>

#include <cmath>

namespace {

bool finiteNumber(const QJsonValue &value)
{
    return value.isDouble() && std::isfinite(value.toDouble());
}

bool freshFact(const QJsonObject &fact, qint64 maximumAge)
{
    const QJsonObject freshness = fact.value(QStringLiteral("freshness")).toObject();
    const QJsonValue age = freshness.value(QStringLiteral("ageMs"));
    return fact.value(QStringLiteral("available")).toBool()
        && fact.value(QStringLiteral("valueValid")).toBool()
        && freshness.value(QStringLiteral("state")).toString() == QStringLiteral("fresh")
        && finiteNumber(age) && age.toDouble() >= 0 && age.toDouble() <= maximumAge;
}

QJsonObject evidence(const QString &label, const QString &source, const QJsonObject &fact)
{
    const QJsonValue value = fact.value(QStringLiteral("rawValue"));
    const QString units = fact.value(QStringLiteral("rawUnits")).toString();
    const QJsonObject freshness = fact.value(QStringLiteral("freshness")).toObject();
    return QJsonObject{
        {QStringLiteral("label"), label}, {QStringLiteral("source"), source},
        {QStringLiteral("value"), value.isUndefined() ? QJsonValue(QJsonValue::Null) : value},
        {QStringLiteral("units"), units},
        {QStringLiteral("displayValue"), finiteNumber(value) ? QString::number(value.toDouble(), 'g', 8) + (units.isEmpty() ? QString() : QStringLiteral(" ") + units) : PreflightCheckEngine::tr("Unavailable")},
        {QStringLiteral("freshness"), freshness}
    };
}

bool validCoordinate(const QJsonObject &coordinate)
{
    const QJsonValue latitude = coordinate.value(QStringLiteral("latitude"));
    const QJsonValue longitude = coordinate.value(QStringLiteral("longitude"));
    return coordinate.value(QStringLiteral("valid")).toBool()
        && finiteNumber(latitude) && latitude.toDouble() >= -90 && latitude.toDouble() <= 90
        && finiteNumber(longitude) && longitude.toDouble() >= -180 && longitude.toDouble() <= 180
        && finiteNumber(coordinate.value(QStringLiteral("altitude")));
}

QJsonObject coordinateEvidence(const QString &label, const QString &source, const QJsonObject &fact)
{
    const QJsonObject coordinate = fact.value(QStringLiteral("rawValue")).toObject();
    QJsonObject value = evidence(label, source, fact);
    value.insert(QStringLiteral("displayValue"), validCoordinate(coordinate)
        ? PreflightCheckEngine::tr("%1, %2; AMSL %3 m").arg(coordinate.value(QStringLiteral("latitude")).toDouble(), 0, 'f', 7)
            .arg(coordinate.value(QStringLiteral("longitude")).toDouble(), 0, 'f', 7).arg(coordinate.value(QStringLiteral("altitude")).toDouble())
        : PreflightCheckEngine::tr("Unavailable"));
    return value;
}

QJsonObject item(const QString &id, const QString &title, const QString &criteria, const QJsonArray &values,
                 const QStringList &blocks, const QStringList &missing, const QStringList &warnings,
                 const QString &nextStep)
{
    const QString status = !blocks.isEmpty() ? QStringLiteral("blocked")
        : !missing.isEmpty() ? QStringLiteral("incomplete")
        : !warnings.isEmpty() ? QStringLiteral("warning") : QStringLiteral("passed");
    QStringList reasons = blocks;
    reasons.append(missing);
    reasons.append(warnings);
    return QJsonObject{
        {QStringLiteral("id"), id}, {QStringLiteral("title"), title}, {QStringLiteral("required"), true},
        {QStringLiteral("status"), status}, {QStringLiteral("statusText"), PreflightCheckEngine::statusText(status)},
        {QStringLiteral("criteria"), criteria},
        {QStringLiteral("reason"), reasons.isEmpty() ? PreflightCheckEngine::tr("The available evidence meets this check's criteria.") : reasons.join(QStringLiteral("\n"))},
        {QStringLiteral("blockingReasons"), QJsonArray::fromStringList(blocks)},
        {QStringLiteral("missingEvidence"), QJsonArray::fromStringList(missing)},
        {QStringLiteral("warnings"), QJsonArray::fromStringList(warnings)},
        {QStringLiteral("nextStep"), status == QStringLiteral("passed") ? PreflightCheckEngine::tr("Repeat the check after changing the aircraft state.") : nextStep},
        {QStringLiteral("evidence"), values}
    };
}

QString prerequisiteFailure(const QJsonObject &snapshot, const PreflightCheckEngine::Profile &profile)
{
    if (!std::isfinite(profile.minimumBatteryPercent) || profile.minimumBatteryPercent < 1 || profile.minimumBatteryPercent > 100
        || profile.maximumTelemetryAgeMs < 1 || profile.maximumTelemetryAgeMs > 60000 || profile.id.isEmpty() || profile.version < 1) {
        return PreflightCheckEngine::tr("The check profile is invalid.");
    }
    if (!snapshot.value(QStringLiteral("activeVehicle")).toBool()) return PreflightCheckEngine::tr("No aircraft is connected.");
    if (!snapshot.value(QStringLiteral("firmware")).toObject().value(QStringLiteral("supported")).toBool()) return PreflightCheckEngine::tr("This check supports PX4 aircraft only.");
    const QJsonObject core = snapshot.value(QStringLiteral("core")).toObject();
    const QJsonObject link = snapshot.value(QStringLiteral("linkStatus")).toObject();
    if (!link.value(QStringLiteral("available")).toBool() || !link.value(QStringLiteral("primaryLinkConnected")).toBool()
        || !core.value(QStringLiteral("communicationLost")).isBool() || core.value(QStringLiteral("communicationLost")).toBool()) {
        return PreflightCheckEngine::tr("A live aircraft connection and received telemetry are required.");
    }
    if (!core.value(QStringLiteral("armed")).isBool() || !core.value(QStringLiteral("flying")).isBool()) return PreflightCheckEngine::tr("The aircraft's armed or flight state is unknown.");
    if (core.value(QStringLiteral("armed")).toBool() || core.value(QStringLiteral("flying")).toBool()) return PreflightCheckEngine::tr("This preflight check applies only to a disarmed aircraft on the ground.");
    return QString();
}

QJsonObject batteryItem(const QJsonObject &battery, const PreflightCheckEngine::Profile &profile, const QString &prerequisite)
{
    const QJsonObject facts = battery.value(QStringLiteral("facts")).toObject();
    const QJsonValue id = facts.value(QStringLiteral("id")).toObject().value(QStringLiteral("rawValue"));
    const QString batteryId = finiteNumber(id) ? QString::number(id.toInt()) : QStringLiteral("?");
    const QString title = PreflightCheckEngine::tr("Battery %1").arg(batteryId);
    const QString criteria = PreflightCheckEngine::tr("Remaining charge at least %1%; valid positive pack voltage; no reported battery fault.").arg(profile.minimumBatteryPercent);
    QStringList blocks, missing, warnings;
    QJsonArray values;
    const QJsonObject percent = facts.value(QStringLiteral("percentRemaining")).toObject();
    const QJsonObject voltage = facts.value(QStringLiteral("voltage")).toObject();
    const QJsonObject charge = facts.value(QStringLiteral("chargeState")).toObject();
    const QString source = QStringLiteral("QGC battery%1.").arg(batteryId);
    values.append(evidence(PreflightCheckEngine::tr("Remaining charge"), source + QStringLiteral("percentRemaining"), percent));
    values.append(evidence(PreflightCheckEngine::tr("Pack voltage"), source + QStringLiteral("voltage"), voltage));
    values.append(evidence(PreflightCheckEngine::tr("Reported charge state"), source + QStringLiteral("chargeState"), charge));
    if (!prerequisite.isEmpty()) {
        missing.append(prerequisite);
    } else {
        const QJsonValue remaining = percent.value(QStringLiteral("rawValue"));
        if (!battery.value(QStringLiteral("telemetryAvailable")).toBool() || !freshFact(percent, profile.maximumTelemetryAgeMs)
            || !finiteNumber(remaining) || remaining.toDouble() < 0 || remaining.toDouble() > 100) {
            missing.append(PreflightCheckEngine::tr("Remaining charge is missing, invalid, or too old."));
        } else if (remaining.toDouble() < profile.minimumBatteryPercent) {
            blocks.append(PreflightCheckEngine::tr("Remaining charge %1% is below the configured %2%.").arg(remaining.toDouble()).arg(profile.minimumBatteryPercent));
        }
        const QJsonValue volts = voltage.value(QStringLiteral("rawValue"));
        if (!freshFact(voltage, profile.maximumTelemetryAgeMs) || !finiteNumber(volts) || volts.toDouble() <= 0) {
            missing.append(PreflightCheckEngine::tr("Pack voltage is missing, invalid, or too old."));
        }
        const QJsonValue state = charge.value(QStringLiteral("rawValue"));
        if (!freshFact(charge, profile.maximumTelemetryAgeMs) || !finiteNumber(state) || std::floor(state.toDouble()) != state.toDouble()) {
            warnings.append(PreflightCheckEngine::tr("The battery charge-state report is unavailable; check the battery manually."));
        } else {
            switch (state.toInt(-1)) {
            case MAV_BATTERY_CHARGE_STATE_OK:
                break;
            case MAV_BATTERY_CHARGE_STATE_LOW:
            case MAV_BATTERY_CHARGE_STATE_CRITICAL:
            case MAV_BATTERY_CHARGE_STATE_EMERGENCY:
            case MAV_BATTERY_CHARGE_STATE_FAILED:
            case MAV_BATTERY_CHARGE_STATE_UNHEALTHY:
                blocks.append(PreflightCheckEngine::tr("The aircraft reports an abnormal battery charge state (code %1).").arg(state.toInt()));
                break;
            case MAV_BATTERY_CHARGE_STATE_CHARGING:
                warnings.append(PreflightCheckEngine::tr("The battery is reported as charging; verify its readiness manually."));
                break;
            default:
                warnings.append(PreflightCheckEngine::tr("The battery charge state is undefined or unrecognized; check the battery manually."));
                break;
            }
        }
    }
    return item(QStringLiteral("battery.%1").arg(batteryId), title, criteria, values, blocks, missing, warnings,
                PreflightCheckEngine::tr("Check the battery connection and charge; obtain fresh telemetry and run the check again."));
}

QJsonObject positionItem(const QJsonObject &snapshot, const PreflightCheckEngine::Profile &profile, const QString &prerequisite)
{
    const QJsonObject position = snapshot.value(QStringLiteral("position")).toObject();
    const QJsonObject coordinate = position.value(QStringLiteral("coordinate")).toObject();
    const QJsonObject gps = position.value(QStringLiteral("gps")).toObject();
    const QJsonObject facts = gps.value(QStringLiteral("facts")).toObject();
    const QJsonObject fix = facts.value(QStringLiteral("lock")).toObject();
    const QJsonValue fixType = fix.value(QStringLiteral("rawValue"));
    QStringList blocks, missing, warnings;
    QJsonArray values{
        coordinateEvidence(PreflightCheckEngine::tr("Aircraft position"), position.value(QStringLiteral("source")).toString(), coordinate),
        evidence(PreflightCheckEngine::tr("GPS fix type"), QStringLiteral("QGC gps.lock"), fix),
        evidence(PreflightCheckEngine::tr("Visible satellites"), QStringLiteral("QGC gps.count"), facts.value(QStringLiteral("count")).toObject()),
        evidence(PreflightCheckEngine::tr("Horizontal dilution of precision"), QStringLiteral("QGC gps.hdop"), facts.value(QStringLiteral("hdop")).toObject())
    };
    if (!prerequisite.isEmpty()) {
        missing.append(prerequisite);
    } else {
        if (!freshFact(coordinate, profile.maximumTelemetryAgeMs) || !validCoordinate(coordinate.value(QStringLiteral("rawValue")).toObject())) {
            missing.append(PreflightCheckEngine::tr("Aircraft position is missing, invalid, or too old."));
        }
        if (!gps.value(QStringLiteral("telemetryAvailable")).toBool() || !freshFact(fix, profile.maximumTelemetryAgeMs)
            || !finiteNumber(fixType) || std::floor(fixType.toDouble()) != fixType.toDouble() || fixType.toDouble() < 0 || fixType.toDouble() > static_cast<int>(GPS_FIX_TYPE_PPP)) {
            missing.append(PreflightCheckEngine::tr("GPS fix evidence is missing, invalid, or too old."));
        } else if (fixType.toInt() < GPS_FIX_TYPE_3D_FIX) {
            blocks.append(PreflightCheckEngine::tr("GPS has no usable 3D fix (code %1).").arg(fixType.toInt()));
        } else if (fixType.toInt() == GPS_FIX_TYPE_STATIC) {
            missing.append(PreflightCheckEngine::tr("A static GPS fix cannot establish navigation readiness for this aircraft."));
        }
    }
    return item(QStringLiteral("position"), PreflightCheckEngine::tr("Positioning"),
                PreflightCheckEngine::tr("A fresh aircraft position and a fresh GPS 3D, differential, RTK, or PPP fix are required."),
                values, blocks, missing, warnings,
                PreflightCheckEngine::tr("Check GPS reception and position telemetry, wait for a usable fix, and run the check again."));
}

QJsonObject homeItem(const QJsonObject &snapshot, const QString &prerequisite)
{
    const QJsonObject home = snapshot.value(QStringLiteral("home")).toObject();
    const QJsonObject coordinate = home.value(QStringLiteral("coordinate")).toObject();
    QStringList blocks, missing, warnings;
    QJsonArray values{coordinateEvidence(PreflightCheckEngine::tr("Flight-controller Home point"),
        home.value(QStringLiteral("source")).toString(), coordinate)};
    if (!prerequisite.isEmpty()) {
        missing.append(prerequisite);
    } else if (!home.value(QStringLiteral("vehicleId")).isDouble()
               || home.value(QStringLiteral("vehicleId")) != snapshot.value(QStringLiteral("core")).toObject().value(QStringLiteral("vehicleId"))
               || home.value(QStringLiteral("source")).toString() != QStringLiteral("MAVLink HOME_POSITION")) {
        missing.append(PreflightCheckEngine::tr("The Home point is not an aircraft-reported Home point for the current vehicle."));
    } else if (!coordinate.value(QStringLiteral("available")).toBool() || !coordinate.value(QStringLiteral("valueValid")).toBool()
               || !validCoordinate(coordinate.value(QStringLiteral("rawValue")).toObject())
               || coordinate.value(QStringLiteral("freshness")).toObject().value(QStringLiteral("state")).toString() != QStringLiteral("connection_state")) {
        missing.append(PreflightCheckEngine::tr("A valid flight-controller Home point has not been received for this connection."));
    } else if (!home.value(QStringLiteral("matchesVehicleHome")).toBool()) {
        missing.append(PreflightCheckEngine::tr("The cached Home point differs from the last flight-controller report."));
    }
    return item(QStringLiteral("home"), PreflightCheckEngine::tr("Home point"),
                PreflightCheckEngine::tr("A valid aircraft-reported Home point with altitude is required for this connection."),
                values, blocks, missing, warnings,
                PreflightCheckEngine::tr("Wait for the flight controller to report its Home point, verify it on the map, and run the check again."));
}

QJsonObject healthItem(const QJsonObject &snapshot, const QString &prerequisite)
{
    const QJsonObject report = snapshot.value(QStringLiteral("healthAndArmingCheckReport")).toObject();
    const QJsonObject freshness = report.value(QStringLiteral("freshness")).toObject();
    const QString mode = snapshot.value(QStringLiteral("core")).toObject().value(QStringLiteral("flightMode")).toString();
    QStringList blocks, missing, warnings;
    QJsonArray values;
    const auto permission = [&values, &freshness](const QString &key, const QString &label, const QJsonValue &value) {
        values.append(QJsonObject{{QStringLiteral("label"), label}, {QStringLiteral("source"), QStringLiteral("PX4 healthAndArmingCheckReport.") + key},
            {QStringLiteral("value"), value.isUndefined() ? QJsonValue(QJsonValue::Null) : value}, {QStringLiteral("units"), QString()},
            {QStringLiteral("displayValue"), value.isBool() ? (value.toBool() ? PreflightCheckEngine::tr("Allowed") : PreflightCheckEngine::tr("Not allowed")) : PreflightCheckEngine::tr("Unknown")},
            {QStringLiteral("freshness"), freshness}});
    };
    permission(QStringLiteral("canArm"), PreflightCheckEngine::tr("Arming in the current mode"), report.value(QStringLiteral("canArm")));
    permission(QStringLiteral("canTakeoff"), PreflightCheckEngine::tr("Takeoff-mode arming checks"), report.value(QStringLiteral("canTakeoff")));
    values.append(QJsonObject{{QStringLiteral("label"), PreflightCheckEngine::tr("Flight mode")}, {QStringLiteral("source"), QStringLiteral("QGC flightMode")},
        {QStringLiteral("value"), mode}, {QStringLiteral("displayValue"), mode.isEmpty() ? PreflightCheckEngine::tr("Unknown") : mode}, {QStringLiteral("units"), QString()}});

    if (!prerequisite.isEmpty()) {
        missing.append(prerequisite);
    } else if (!report.value(QStringLiteral("available")).toBool() || !report.value(QStringLiteral("supported")).toBool()
               || !report.value(QStringLiteral("cacheValid")).toBool()
               || freshness.value(QStringLiteral("state")).toString() != QStringLiteral("event_state")) {
        missing.append(PreflightCheckEngine::tr("A valid PX4 health and arming report is not available for this connection."));
    } else if (mode.isEmpty() || report.value(QStringLiteral("flightMode")).toString() != mode
               || !finiteNumber(report.value(QStringLiteral("modeGroup"))) || report.value(QStringLiteral("modeGroup")).toInt(-1) < 0) {
        missing.append(PreflightCheckEngine::tr("The health report cannot be associated with the current flight mode."));
    } else {
        const QJsonValue canArm = report.value(QStringLiteral("canArm"));
        const QJsonValue canTakeoff = report.value(QStringLiteral("canTakeoff"));
        if (!canArm.isBool()) missing.append(PreflightCheckEngine::tr("Arming permission for the current mode is unknown."));
        else if (!canArm.toBool()) blocks.append(PreflightCheckEngine::tr("PX4 does not allow arming in the current mode."));
        if (!report.value(QStringLiteral("canTakeoffAvailable")).toBool() || !canTakeoff.isBool()) {
            missing.append(PreflightCheckEngine::tr("The takeoff-mode check group or its permission is unknown."));
        } else if (!canTakeoff.toBool()) {
            blocks.append(PreflightCheckEngine::tr("PX4 reports that takeoff-mode arming checks have not passed."));
        }
        const QJsonArray problems = report.value(QStringLiteral("problemsForCurrentMode")).toArray();
        for (const QJsonValue &value : problems) {
            const QJsonObject problem = value.toObject();
            const QString message = problem.value(QStringLiteral("message")).toString();
            const QString description = problem.value(QStringLiteral("description")).toString();
            values.append(QJsonObject{{QStringLiteral("label"), PreflightCheckEngine::tr("Reported problem")},
                {QStringLiteral("source"), QStringLiteral("PX4 healthAndArmingCheckReport.problemsForCurrentMode")},
                {QStringLiteral("value"), problem}, {QStringLiteral("units"), QString()},
                {QStringLiteral("displayValue"), message + (description.isEmpty() ? QString() : QStringLiteral("\n") + description)},
                {QStringLiteral("freshness"), freshness}});
            const QString severity = problem.value(QStringLiteral("severity")).toString();
            if (severity == QStringLiteral("error")) blocks.append(message.isEmpty() ? PreflightCheckEngine::tr("PX4 reports a health error.") : message);
            else if (severity == QStringLiteral("warning")) warnings.append(message.isEmpty() ? PreflightCheckEngine::tr("PX4 reports a health warning.") : message);
        }
        if (report.value(QStringLiteral("hasWarningsOrErrors")).toBool() && blocks.isEmpty() && warnings.isEmpty()) {
            warnings.append(PreflightCheckEngine::tr("PX4 reports warnings or errors without an available detailed message."));
        }
    }
    return item(QStringLiteral("health"), PreflightCheckEngine::tr("Flight-controller health"),
                PreflightCheckEngine::tr("A valid report for the current mode, known arming and takeoff permissions, and no reported warnings or errors."),
                values, blocks, missing, warnings, PreflightCheckEngine::tr("Review the original PX4 problems and resolve them using the aircraft's normal procedure, then run the check again."));
}

QJsonObject missionEvidence(const QString &label, const QString &source, const QJsonValue &value, const QString &displayValue)
{
    return QJsonObject{
        {QStringLiteral("label"), label}, {QStringLiteral("source"), source},
        {QStringLiteral("value"), value}, {QStringLiteral("units"), QString()},
        {QStringLiteral("displayValue"), displayValue},
        {QStringLiteral("freshness"), QJsonObject{{QStringLiteral("state"), QStringLiteral("snapshot")}}}
    };
}

QString booleanDisplay(const QJsonValue &value)
{
    if (!value.isBool()) return PreflightCheckEngine::tr("Unknown");
    return value.toBool() ? PreflightCheckEngine::tr("Yes") : PreflightCheckEngine::tr("No");
}

QJsonObject missionPermissionItem(const QJsonObject &snapshot, const QString &prerequisite)
{
    const QJsonObject report = snapshot.value(QStringLiteral("healthAndArmingCheckReport")).toObject();
    const QJsonValue permission = report.value(QStringLiteral("canStartMission"));
    const QString mode = snapshot.value(QStringLiteral("core")).toObject().value(QStringLiteral("flightMode")).toString();
    QStringList blocks, missing, warnings;
    QJsonArray values{QJsonObject{
        {QStringLiteral("label"), PreflightCheckEngine::tr("PX4 mission-mode arming permission")},
        {QStringLiteral("source"), QStringLiteral("PX4 healthAndArmingCheckReport.canStartMission")},
        {QStringLiteral("value"), permission.isUndefined() ? QJsonValue(QJsonValue::Null) : permission},
        {QStringLiteral("units"), QString()},
        {QStringLiteral("displayValue"), permission.isBool() ? (permission.toBool() ? PreflightCheckEngine::tr("Allowed") : PreflightCheckEngine::tr("Not allowed")) : PreflightCheckEngine::tr("Unknown")},
        {QStringLiteral("freshness"), report.value(QStringLiteral("freshness"))}
    }};
    if (!prerequisite.isEmpty()) {
        missing.append(prerequisite);
    } else if (!report.value(QStringLiteral("available")).toBool() || !report.value(QStringLiteral("supported")).toBool()
               || !report.value(QStringLiteral("cacheValid")).toBool()
               || report.value(QStringLiteral("freshness")).toObject().value(QStringLiteral("state")).toString() != QStringLiteral("event_state")) {
        missing.append(PreflightCheckEngine::tr("A valid PX4 health and arming report is not available for this connection."));
    } else if (mode.isEmpty() || report.value(QStringLiteral("flightMode")).toString() != mode
               || !finiteNumber(report.value(QStringLiteral("modeGroup"))) || report.value(QStringLiteral("modeGroup")).toInt(-1) < 0
               || !report.value(QStringLiteral("canStartMissionAvailable")).toBool() || !permission.isBool()) {
        missing.append(PreflightCheckEngine::tr("The mission-mode check group or its arming permission is unknown."));
    } else if (!permission.toBool()) {
        blocks.append(PreflightCheckEngine::tr("PX4 does not allow arming in mission mode."));
    }
    return item(QStringLiteral("missionPermission"), PreflightCheckEngine::tr("PX4 mission permission"),
                PreflightCheckEngine::tr("A valid PX4 event report must explicitly allow arming in the known mission-mode check group."),
                values, blocks, missing, warnings,
                PreflightCheckEngine::tr("Resolve PX4 mission-mode check failures, obtain a valid permission report, and run the check again."));
}

QString missionSyncDisplay(const QString &syncState)
{
    if (syncState == QStringLiteral("complete")) return PreflightCheckEngine::tr("Synchronized");
    if (syncState == QStringLiteral("in_progress")) return PreflightCheckEngine::tr("Synchronizing");
    if (syncState == QStringLiteral("failed")) return PreflightCheckEngine::tr("Failed");
    if (syncState == QStringLiteral("not_loaded")) return PreflightCheckEngine::tr("Not loaded");
    if (syncState == QStringLiteral("not_ready")) return PreflightCheckEngine::tr("Not ready");
    return PreflightCheckEngine::tr("Unknown");
}

QJsonObject missionItem(const QJsonObject &snapshot, const QString &prerequisite)
{
    const QJsonObject mission = snapshot.value(QStringLiteral("mission")).toObject();
    const QJsonValue syncComplete = mission.value(QStringLiteral("syncComplete"));
    const QJsonValue inProgress = mission.value(QStringLiteral("inProgress"));
    const QJsonValue itemCount = mission.value(QStringLiteral("itemCount"));
    const QJsonValue currentIndex = mission.value(QStringLiteral("currentIndex"));
    const QJsonValue hasNavigation = mission.value(QStringLiteral("hasNavigationItem"));
    const QJsonValue hasTakeoff = mission.value(QStringLiteral("hasTakeoff"));
    const QJsonValue hasLand = mission.value(QStringLiteral("hasLand"));
    const QString syncState = mission.value(QStringLiteral("syncState")).toString();
    const QString source = mission.value(QStringLiteral("source")).toString().isEmpty()
        ? QStringLiteral("QGC MissionManager") : mission.value(QStringLiteral("source")).toString();

    QStringList blocks, missing, warnings;
    QJsonArray values;
    values.append(missionEvidence(PreflightCheckEngine::tr("Synchronization"), source + QStringLiteral(".syncState"),
                                  mission.value(QStringLiteral("syncState")), missionSyncDisplay(syncState)));
    values.append(missionEvidence(PreflightCheckEngine::tr("Mission item count"), source + QStringLiteral(".itemCount"),
                                  itemCount, itemCount.isDouble() ? QString::number(itemCount.toInt()) : PreflightCheckEngine::tr("Unknown")));
    values.append(missionEvidence(PreflightCheckEngine::tr("Current mission item"), source + QStringLiteral(".currentIndex"),
                                  currentIndex, currentIndex.isDouble() ? QString::number(currentIndex.toInt()) : PreflightCheckEngine::tr("Unknown")));
    values.append(missionEvidence(PreflightCheckEngine::tr("Executable navigation item"), source + QStringLiteral(".hasNavigationItem"),
                                  hasNavigation, booleanDisplay(hasNavigation)));
    values.append(missionEvidence(PreflightCheckEngine::tr("Takeoff action"), source + QStringLiteral(".hasTakeoff"),
                                  hasTakeoff, booleanDisplay(hasTakeoff)));
    values.append(missionEvidence(PreflightCheckEngine::tr("Landing or return action"), source + QStringLiteral(".hasLand"),
                                  hasLand, booleanDisplay(hasLand)));

    if (!prerequisite.isEmpty()) {
        missing.append(prerequisite);
    } else if (mission.value(QStringLiteral("vehicleId")) != snapshot.value(QStringLiteral("core")).toObject().value(QStringLiteral("vehicleId"))
               || !mission.value(QStringLiteral("vehicleId")).isDouble()) {
        missing.append(PreflightCheckEngine::tr("The mission cannot be associated with the current aircraft."));
    } else if (syncState == QStringLiteral("failed")) {
        missing.append(PreflightCheckEngine::tr("Mission synchronization with the aircraft failed; the current route is not verified."));
    } else if (!inProgress.isBool() || inProgress.toBool() || !syncComplete.toBool() || syncState != QStringLiteral("complete")) {
        missing.append(PreflightCheckEngine::tr("The mission has not finished synchronizing with the aircraft."));
    } else if (!finiteNumber(itemCount) || std::floor(itemCount.toDouble()) != itemCount.toDouble() || itemCount.toDouble() <= 0
               || !mission.value(QStringLiteral("available")).toBool()) {
        missing.append(PreflightCheckEngine::tr("The aircraft has no mission items."));
    } else if (!hasNavigation.isBool() || !hasNavigation.toBool()) {
        missing.append(PreflightCheckEngine::tr("The mission contains no executable navigation item."));
    } else {
        if (!hasTakeoff.isBool() || !hasTakeoff.toBool()) {
            warnings.append(PreflightCheckEngine::tr("The mission has no explicit takeoff action; verify the aircraft's mission-start behavior."));
        }
        if (!hasLand.isBool() || !hasLand.toBool()) {
            warnings.append(PreflightCheckEngine::tr("The mission has no explicit landing or return action; verify the planned end behavior."));
        }
    }

    return item(QStringLiteral("mission"), PreflightCheckEngine::tr("Mission route"),
                PreflightCheckEngine::tr("Mission synchronization complete; at least one executable navigation item; explicit takeoff and landing or return actions are recommended."),
                values, blocks, missing, warnings,
                PreflightCheckEngine::tr("Open the mission plan, wait for synchronization to finish, and verify the route's start and end actions before running the check again."));
}

} // namespace

QString PreflightCheckEngine::statusText(const QString &status)
{
    if (status == QStringLiteral("passed")) return PreflightCheckEngine::tr("Passed");
    if (status == QStringLiteral("warning")) return PreflightCheckEngine::tr("Warning");
    if (status == QStringLiteral("blocked")) return PreflightCheckEngine::tr("Blocked");
    return PreflightCheckEngine::tr("Incomplete");
}

QJsonObject PreflightCheckEngine::evaluate(const QJsonObject &snapshot, const Profile &profile)
{
    const QString prerequisite = prerequisiteFailure(snapshot, profile);
    QJsonArray items;
    const QJsonArray batteries = snapshot.value(QStringLiteral("batteries")).toArray();
    for (const QJsonValue &battery : batteries) items.append(batteryItem(battery.toObject(), profile, prerequisite));
    if (batteries.isEmpty()) {
        items.append(item(QStringLiteral("battery"), PreflightCheckEngine::tr("Battery"), PreflightCheckEngine::tr("At least one battery with valid, current telemetry is required."),
                          QJsonArray(), QStringList(), QStringList{prerequisite.isEmpty() ? PreflightCheckEngine::tr("No battery telemetry has been received.") : prerequisite},
                          QStringList(), PreflightCheckEngine::tr("Check the battery connection and wait for battery telemetry, then run the check again.")));
    }
    items.append(positionItem(snapshot, profile, prerequisite));
    items.append(homeItem(snapshot, prerequisite));
    items.append(missionItem(snapshot, prerequisite));
    items.append(missionPermissionItem(snapshot, prerequisite));
    items.append(healthItem(snapshot, prerequisite));

    int passed = 0, warning = 0, blocked = 0, incomplete = 0, missingEvidence = 0;
    for (const QJsonValue &value : items) {
        const QJsonObject check = value.toObject();
        const QString status = check.value(QStringLiteral("status")).toString();
        passed += status == QStringLiteral("passed");
        warning += status == QStringLiteral("warning");
        blocked += status == QStringLiteral("blocked");
        incomplete += status == QStringLiteral("incomplete");
        missingEvidence += check.value(QStringLiteral("missingEvidence")).toArray().size();
    }
    const QString status = blocked ? QStringLiteral("blocked") : incomplete ? QStringLiteral("incomplete")
        : warning ? QStringLiteral("warning") : QStringLiteral("passed");
    return QJsonObject{
        {QStringLiteral("schemaVersion"), 1},
        {QStringLiteral("evaluatedAtUtc"), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
        {QStringLiteral("vehicleId"), snapshot.value(QStringLiteral("core")).toObject().value(QStringLiteral("vehicleId"))},
        {QStringLiteral("flightMode"), snapshot.value(QStringLiteral("core")).toObject().value(QStringLiteral("flightMode"))},
        {QStringLiteral("profile"), QJsonObject{{QStringLiteral("id"), profile.id}, {QStringLiteral("version"), profile.version},
            {QStringLiteral("trial"), true}, {QStringLiteral("minimumBatteryPercent"), profile.minimumBatteryPercent},
            {QStringLiteral("maximumTelemetryAgeMs"), profile.maximumTelemetryAgeMs}, {QStringLiteral("packVoltageThresholdEnabled"), false}}},
        {QStringLiteral("scope"), QJsonObject{{QStringLiteral("coveredChecks"), QJsonArray{QStringLiteral("battery"), QStringLiteral("position"), QStringLiteral("home"), QStringLiteral("mission"), QStringLiteral("missionPermission"), QStringLiteral("health")}},
            {QStringLiteral("completePreflight"), false}}},
        {QStringLiteral("summary"), QJsonObject{{QStringLiteral("status"), status}, {QStringLiteral("statusText"), statusText(status)},
            {QStringLiteral("passedCount"), passed}, {QStringLiteral("warningCount"), warning}, {QStringLiteral("blockedCount"), blocked},
            {QStringLiteral("incompleteCount"), incomplete}, {QStringLiteral("missingEvidenceCount"), missingEvidence},
            {QStringLiteral("totalCount"), items.size()}}},
        {QStringLiteral("items"), items}
    };
}
