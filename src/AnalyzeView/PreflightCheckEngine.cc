#include "PreflightCheckEngine.h"

#include "QGCMAVLink.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDateTime>
#include <QtCore/QJsonArray>
#include <QtCore/QStringList>

#include <cmath>

namespace {

QString text(const char *source)
{
    return QCoreApplication::translate("PreflightCheckEngine", source);
}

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
        {QStringLiteral("displayValue"), finiteNumber(value) ? QString::number(value.toDouble(), 'g', 8) + (units.isEmpty() ? QString() : QStringLiteral(" ") + units) : text("Unavailable")},
        {QStringLiteral("freshness"), freshness}
    };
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
        {QStringLiteral("reason"), reasons.isEmpty() ? text("The available evidence meets this check's criteria.") : reasons.join(QStringLiteral("\n"))},
        {QStringLiteral("blockingReasons"), QJsonArray::fromStringList(blocks)},
        {QStringLiteral("missingEvidence"), QJsonArray::fromStringList(missing)},
        {QStringLiteral("warnings"), QJsonArray::fromStringList(warnings)},
        {QStringLiteral("nextStep"), status == QStringLiteral("passed") ? text("Repeat the check after changing the aircraft state.") : nextStep},
        {QStringLiteral("evidence"), values}
    };
}

QString prerequisiteFailure(const QJsonObject &snapshot, const PreflightCheckEngine::Profile &profile)
{
    if (!std::isfinite(profile.minimumBatteryPercent) || profile.minimumBatteryPercent < 1 || profile.minimumBatteryPercent > 100
        || profile.maximumTelemetryAgeMs < 1 || profile.maximumTelemetryAgeMs > 60000 || profile.id.isEmpty() || profile.version < 1) {
        return text("The check profile is invalid.");
    }
    if (!snapshot.value(QStringLiteral("activeVehicle")).toBool()) return text("No aircraft is connected.");
    if (!snapshot.value(QStringLiteral("firmware")).toObject().value(QStringLiteral("supported")).toBool()) return text("This check supports PX4 aircraft only.");
    const QJsonObject core = snapshot.value(QStringLiteral("core")).toObject();
    const QJsonObject link = snapshot.value(QStringLiteral("linkStatus")).toObject();
    if (!link.value(QStringLiteral("available")).toBool() || !link.value(QStringLiteral("primaryLinkConnected")).toBool()
        || !core.value(QStringLiteral("communicationLost")).isBool() || core.value(QStringLiteral("communicationLost")).toBool()) {
        return text("A live aircraft connection and received telemetry are required.");
    }
    if (!core.value(QStringLiteral("armed")).isBool() || !core.value(QStringLiteral("flying")).isBool()) return text("The aircraft's armed or flight state is unknown.");
    if (core.value(QStringLiteral("armed")).toBool() || core.value(QStringLiteral("flying")).toBool()) return text("This preflight check applies only to a disarmed aircraft on the ground.");
    return QString();
}

QJsonObject batteryItem(const QJsonObject &battery, const PreflightCheckEngine::Profile &profile, const QString &prerequisite)
{
    const QJsonObject facts = battery.value(QStringLiteral("facts")).toObject();
    const QJsonValue id = facts.value(QStringLiteral("id")).toObject().value(QStringLiteral("rawValue"));
    const QString batteryId = finiteNumber(id) ? QString::number(id.toInt()) : QStringLiteral("?");
    const QString title = text("Battery %1").arg(batteryId);
    const QString criteria = text("Remaining charge at least %1%; valid positive pack voltage; no reported battery fault.").arg(profile.minimumBatteryPercent);
    QStringList blocks, missing, warnings;
    QJsonArray values;
    const QJsonObject percent = facts.value(QStringLiteral("percentRemaining")).toObject();
    const QJsonObject voltage = facts.value(QStringLiteral("voltage")).toObject();
    const QJsonObject charge = facts.value(QStringLiteral("chargeState")).toObject();
    const QString source = QStringLiteral("QGC battery%1.").arg(batteryId);
    values.append(evidence(text("Remaining charge"), source + QStringLiteral("percentRemaining"), percent));
    values.append(evidence(text("Pack voltage"), source + QStringLiteral("voltage"), voltage));
    values.append(evidence(text("Reported charge state"), source + QStringLiteral("chargeState"), charge));
    if (!prerequisite.isEmpty()) {
        missing.append(prerequisite);
    } else {
        const QJsonValue remaining = percent.value(QStringLiteral("rawValue"));
        if (!battery.value(QStringLiteral("telemetryAvailable")).toBool() || !freshFact(percent, profile.maximumTelemetryAgeMs)
            || !finiteNumber(remaining) || remaining.toDouble() < 0 || remaining.toDouble() > 100) {
            missing.append(text("Remaining charge is missing, invalid, or too old."));
        } else if (remaining.toDouble() < profile.minimumBatteryPercent) {
            blocks.append(text("Remaining charge %1% is below the configured %2%.").arg(remaining.toDouble()).arg(profile.minimumBatteryPercent));
        }
        const QJsonValue volts = voltage.value(QStringLiteral("rawValue"));
        if (!freshFact(voltage, profile.maximumTelemetryAgeMs) || !finiteNumber(volts) || volts.toDouble() <= 0) {
            missing.append(text("Pack voltage is missing, invalid, or too old."));
        }
        const QJsonValue state = charge.value(QStringLiteral("rawValue"));
        if (!freshFact(charge, profile.maximumTelemetryAgeMs) || !finiteNumber(state) || std::floor(state.toDouble()) != state.toDouble()) {
            warnings.append(text("The battery charge-state report is unavailable; check the battery manually."));
        } else {
            switch (state.toInt(-1)) {
            case MAV_BATTERY_CHARGE_STATE_OK:
                break;
            case MAV_BATTERY_CHARGE_STATE_LOW:
            case MAV_BATTERY_CHARGE_STATE_CRITICAL:
            case MAV_BATTERY_CHARGE_STATE_EMERGENCY:
            case MAV_BATTERY_CHARGE_STATE_FAILED:
            case MAV_BATTERY_CHARGE_STATE_UNHEALTHY:
                blocks.append(text("The aircraft reports an abnormal battery charge state (code %1).").arg(state.toInt()));
                break;
            case MAV_BATTERY_CHARGE_STATE_CHARGING:
                warnings.append(text("The battery is reported as charging; verify its readiness manually."));
                break;
            default:
                warnings.append(text("The battery charge state is undefined or unrecognized; check the battery manually."));
                break;
            }
        }
    }
    return item(QStringLiteral("battery.%1").arg(batteryId), title, criteria, values, blocks, missing, warnings,
                text("Check the battery connection and charge; obtain fresh telemetry and run the check again."));
}

} // namespace

QString PreflightCheckEngine::statusText(const QString &status)
{
    if (status == QStringLiteral("passed")) return text("Passed");
    if (status == QStringLiteral("warning")) return text("Warning");
    if (status == QStringLiteral("blocked")) return text("Blocked");
    return text("Incomplete");
}

QJsonObject PreflightCheckEngine::evaluate(const QJsonObject &snapshot, const Profile &profile)
{
    const QString prerequisite = prerequisiteFailure(snapshot, profile);
    QJsonArray items;
    const QJsonArray batteries = snapshot.value(QStringLiteral("batteries")).toArray();
    for (const QJsonValue &battery : batteries) items.append(batteryItem(battery.toObject(), profile, prerequisite));
    if (batteries.isEmpty()) {
        items.append(item(QStringLiteral("battery"), text("Battery"), text("At least one battery with valid, current telemetry is required."),
                          QJsonArray(), QStringList(), QStringList{prerequisite.isEmpty() ? text("No battery telemetry has been received.") : prerequisite},
                          QStringList(), text("Check the battery connection and wait for battery telemetry, then run the check again.")));
    }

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
        {QStringLiteral("scope"), QJsonObject{{QStringLiteral("coveredChecks"), QJsonArray{QStringLiteral("battery")}},
            {QStringLiteral("completePreflight"), false}}},
        {QStringLiteral("summary"), QJsonObject{{QStringLiteral("status"), status}, {QStringLiteral("statusText"), statusText(status)},
            {QStringLiteral("passedCount"), passed}, {QStringLiteral("warningCount"), warning}, {QStringLiteral("blockedCount"), blocked},
            {QStringLiteral("incompleteCount"), incomplete}, {QStringLiteral("missingEvidenceCount"), missingEvidence},
            {QStringLiteral("totalCount"), items.size()}}},
        {QStringLiteral("items"), items}
    };
}
