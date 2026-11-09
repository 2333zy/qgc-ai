/****************************************************************************
 *
 * (c) 2009-2024 QGROUNDCONTROL PROJECT <http://www.qgroundcontrol.org>
 *
 * QGroundControl is licensed according to the terms in the file
 * COPYING.md in the root of the source code directory.
 *
 ****************************************************************************/

#include "AIDiagnosticContextBuilder.h"

#include "Fact.h"
#include "FactGroup.h"
#include "HealthAndArmingCheckReport.h"
#include "MissionItem.h"
#include "MissionManager.h"
#include "QmlObjectListModel.h"
#include "Vehicle.h"
#include "VehicleLinkManager.h"

#include <QtCore/QDateTime>
#include <QtCore/QJsonArray>
#include <QtCore/QMetaType>
#include <QtCore/QStringList>
#include <QtPositioning/QGeoCoordinate>

#include <cmath>

namespace {

bool isMissionNavigationItem(const MissionItem *item)
{
    if (!item) return false;

    switch (item->command()) {
    case MAV_CMD_NAV_WAYPOINT:
    case MAV_CMD_NAV_TAKEOFF:
    case MAV_CMD_NAV_LAND:
    case MAV_CMD_NAV_LOITER_UNLIM:
    case MAV_CMD_NAV_LOITER_TURNS:
    case MAV_CMD_NAV_LOITER_TIME:
    case MAV_CMD_NAV_RETURN_TO_LAUNCH:
    case MAV_CMD_NAV_SPLINE_WAYPOINT:
    case MAV_CMD_NAV_VTOL_TAKEOFF:
    case MAV_CMD_NAV_VTOL_LAND:
        return true;
    default:
        return false;
    }
}

bool isMissionTakeoffItem(const MissionItem *item)
{
    if (!item) return false;
    return item->command() == MAV_CMD_NAV_TAKEOFF || item->command() == MAV_CMD_NAV_VTOL_TAKEOFF;
}

bool isMissionEndItem(const MissionItem *item)
{
    if (!item) return false;
    return item->command() == MAV_CMD_NAV_LAND
        || item->command() == MAV_CMD_NAV_VTOL_LAND
        || item->command() == MAV_CMD_NAV_RETURN_TO_LAUNCH;
}

} // namespace

QJsonObject AIDiagnosticContextBuilder::buildContext(Vehicle *vehicle,
                                                     const QJsonObject &px4DiagnosticEvidence,
                                                     const QString &consoleAttachment,
                                                     bool consoleAttachmentTruncated)
{
    QJsonObject context = buildVehicleSnapshot(vehicle, px4DiagnosticEvidence);
    QJsonObject attachment{
        { QStringLiteral("available"), !consoleAttachment.isEmpty() },
        { QStringLiteral("source"), QStringLiteral("User-provided PX4 console evidence") },
        { QStringLiteral("truncated"), consoleAttachmentTruncated }
    };
    if (!consoleAttachment.isEmpty()) {
        attachment.insert(QStringLiteral("text"), consoleAttachment);
    }
    context.insert(QStringLiteral("consoleAttachment"), attachment);
    return context;
}

QJsonObject AIDiagnosticContextBuilder::buildVehicleSnapshot(Vehicle *vehicle, const QJsonObject &px4DiagnosticEvidence)
{
    QJsonObject snapshot;
    snapshot.insert(QStringLiteral("schemaVersion"), 1);
    snapshot.insert(QStringLiteral("source"), QStringLiteral("QGroundControl AI Flight Diagnostics"));
    snapshot.insert(QStringLiteral("timestampUtc"), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    snapshot.insert(QStringLiteral("activeVehicle"), vehicle != nullptr);

    QJsonObject firmware{
        { QStringLiteral("available"), vehicle != nullptr },
        { QStringLiteral("supported"), vehicle && vehicle->px4Firmware() }
    };
    if (vehicle) {
        firmware.insert(QStringLiteral("type"), vehicle->firmwareTypeString());
        firmware.insert(QStringLiteral("typeId"), static_cast<int>(vehicle->firmwareType()));
    }
    snapshot.insert(QStringLiteral("firmware"), firmware);

    if (!vehicle) {
        snapshot.insert(QStringLiteral("note"), QStringLiteral("No active vehicle is connected. Only explicitly attached PX4 console evidence may be available."));
        snapshot.insert(QStringLiteral("core"), QJsonObject{ { QStringLiteral("available"), false } });
        snapshot.insert(QStringLiteral("sysStatusSensorInfo"), QJsonObject{ { QStringLiteral("available"), false } });
        snapshot.insert(QStringLiteral("healthAndArmingCheckReport"), QJsonObject{ { QStringLiteral("available"), false } });
        snapshot.insert(QStringLiteral("linkStatus"), QJsonObject{ { QStringLiteral("available"), false } });
        snapshot.insert(QStringLiteral("px4DiagnosticEvidence"), px4DiagnosticEvidence);
        snapshot.insert(QStringLiteral("factGroups"), QJsonObject());
        snapshot.insert(QStringLiteral("batteries"), QJsonArray());
        return snapshot;
    }

    QJsonObject core;
    core.insert(QStringLiteral("available"), true);
    core.insert(QStringLiteral("vehicleId"), vehicle->id());
    core.insert(QStringLiteral("firmware"), vehicle->firmwareTypeString());
    core.insert(QStringLiteral("vehicleType"), vehicle->vehicleTypeString());
    core.insert(QStringLiteral("armed"), vehicle->armed());
    core.insert(QStringLiteral("flying"), vehicle->flying());
    core.insert(QStringLiteral("landing"), vehicle->landing());
    core.insert(QStringLiteral("flightMode"), vehicle->flightMode());
    core.insert(QStringLiteral("readyToFlyAvailable"), vehicle->readyToFlyAvailable());
    core.insert(QStringLiteral("readyToFly"), vehicle->readyToFly());
    core.insert(QStringLiteral("prearmError"), vehicle->prearmError());
    core.insert(QStringLiteral("allSensorsHealthy"), vehicle->allSensorsHealthy());
    core.insert(QStringLiteral("requiresGpsFix"), vehicle->requiresGpsFix());
    core.insert(QStringLiteral("communicationLost"), vehicle->vehicleLinkManager()->communicationLost());
    core.insert(QStringLiteral("mavlinkSentCount"), QJsonValue::fromVariant(QVariant::fromValue(vehicle->mavlinkSentCount())));
    core.insert(QStringLiteral("mavlinkReceivedCount"), QJsonValue::fromVariant(QVariant::fromValue(vehicle->mavlinkReceivedCount())));
    core.insert(QStringLiteral("mavlinkLossCount"), QJsonValue::fromVariant(QVariant::fromValue(vehicle->mavlinkLossCount())));
    core.insert(QStringLiteral("mavlinkLossPercent"), vehicle->mavlinkLossPercent());
    core.insert(QStringLiteral("coordinate"), _coordinateToJson(vehicle->coordinate()));
    core.insert(QStringLiteral("homePosition"), _coordinateToJson(vehicle->homePosition()));
    snapshot.insert(QStringLiteral("core"), core);
    snapshot.insert(QStringLiteral("sysStatusSensorInfo"), _buildSysStatusSensorInfo(vehicle));
    snapshot.insert(QStringLiteral("healthAndArmingCheckReport"), buildHealthAndArmingCheckReport(vehicle));
    snapshot.insert(QStringLiteral("linkStatus"), buildLinkStatus(vehicle));
    snapshot.insert(QStringLiteral("px4DiagnosticEvidence"), px4DiagnosticEvidence);

    QJsonObject factGroups;
    factGroups.insert(QStringLiteral("vehicle"), factGroupToJson(vehicle));
    for (const QString &groupName : vehicle->factGroupNames()) {
        factGroups.insert(groupName, factGroupToJson(vehicle->getFactGroup(groupName)));
    }
    snapshot.insert(QStringLiteral("factGroups"), factGroups);

    QJsonArray batteries;
    QmlObjectListModel *batteryModel = vehicle->batteries();
    for (int i = 0; i < batteryModel->count(); ++i) {
        if (const FactGroup *batteryGroup = qobject_cast<const FactGroup*>(batteryModel->get(i))) {
            batteries.append(factGroupToJson(batteryGroup));
        }
    }
    snapshot.insert(QStringLiteral("batteries"), batteries);

    return snapshot;
}

QJsonObject AIDiagnosticContextBuilder::_coordinateToJson(const QGeoCoordinate &coordinate)
{
    QJsonObject object;
    object.insert(QStringLiteral("valid"), coordinate.isValid());
    if (coordinate.isValid()) {
        object.insert(QStringLiteral("latitude"), coordinate.latitude());
        object.insert(QStringLiteral("longitude"), coordinate.longitude());
        if (!qIsNaN(coordinate.altitude())) {
            object.insert(QStringLiteral("altitude"), coordinate.altitude());
        }
    }
    return object;
}

QJsonObject AIDiagnosticContextBuilder::buildPreflightSnapshot(Vehicle *vehicle)
{
    QJsonObject snapshot{
        {QStringLiteral("activeVehicle"), vehicle != nullptr},
        {QStringLiteral("firmware"), QJsonObject{{QStringLiteral("supported"), vehicle && vehicle->px4Firmware()}}}
    };
    if (!vehicle) return snapshot;
    snapshot.insert(QStringLiteral("core"), QJsonObject{
        {QStringLiteral("vehicleId"), vehicle->id()}, {QStringLiteral("flightMode"), vehicle->flightMode()},
        {QStringLiteral("armed"), vehicle->armed()}, {QStringLiteral("flying"), vehicle->flying()},
        {QStringLiteral("communicationLost"), vehicle->vehicleLinkManager()->communicationLost()}
    });
    MissionManager *missionManager = vehicle->missionManager();
    const QList<MissionItem*> &missionItems = missionManager->missionItems();
    const bool syncComplete = vehicle->isInitialConnectComplete() && missionManager->missionSyncComplete()
        && !missionManager->missionSyncFailed() && !missionManager->inProgress();
    bool hasNavigationItem = false;
    bool hasTakeoff = false;
    bool hasLand = false;
    QJsonArray missionItemSnapshot;
    for (const MissionItem *missionItem : missionItems) {
        if (!missionItem) continue;
        hasNavigationItem = hasNavigationItem || isMissionNavigationItem(missionItem);
        hasTakeoff = hasTakeoff || isMissionTakeoffItem(missionItem);
        hasLand = hasLand || isMissionEndItem(missionItem);
        missionItemSnapshot.append(QJsonObject{
            {QStringLiteral("sequenceNumber"), missionItem->sequenceNumber()},
            {QStringLiteral("command"), static_cast<int>(missionItem->command())},
            {QStringLiteral("frame"), static_cast<int>(missionItem->frame())},
            {QStringLiteral("autoContinue"), missionItem->autoContinue()},
            {QStringLiteral("parameters"), QJsonArray{missionItem->param1(), missionItem->param2(), missionItem->param3(), missionItem->param4(),
                missionItem->param5(), missionItem->param6(), missionItem->param7()}},
            {QStringLiteral("coordinate"), _coordinateToJson(missionItem->coordinate())}
        });
    }
    snapshot.insert(QStringLiteral("mission"), QJsonObject{
        {QStringLiteral("available"), syncComplete && !missionItems.isEmpty()},
        {QStringLiteral("source"), QStringLiteral("QGC MissionManager")},
        {QStringLiteral("vehicleId"), vehicle->id()},
        {QStringLiteral("syncComplete"), syncComplete},
        {QStringLiteral("syncState"), missionManager->inProgress() ? QStringLiteral("in_progress")
            : missionManager->missionSyncFailed() ? QStringLiteral("failed")
            : missionManager->missionSyncComplete() ? QStringLiteral("complete")
            : vehicle->isInitialConnectComplete() ? QStringLiteral("not_loaded") : QStringLiteral("not_ready")},
        {QStringLiteral("inProgress"), missionManager->inProgress()},
        {QStringLiteral("itemCount"), missionItems.count()},
        {QStringLiteral("currentIndex"), missionManager->currentIndex()},
        {QStringLiteral("hasNavigationItem"), hasNavigationItem},
        {QStringLiteral("hasTakeoff"), hasTakeoff},
        {QStringLiteral("hasLand"), hasLand},
        {QStringLiteral("items"), missionItemSnapshot}
    });
    snapshot.insert(QStringLiteral("linkStatus"), buildLinkStatus(vehicle));
    snapshot.insert(QStringLiteral("healthAndArmingCheckReport"), buildHealthAndArmingCheckReport(vehicle));
    const qint64 positionAge = vehicle->coordinateAgeMsecs();
    const bool homeReceived = vehicle->homePositionReceivedAt().isValid();
    snapshot.insert(QStringLiteral("home"), QJsonObject{
        {QStringLiteral("source"), QStringLiteral("MAVLink HOME_POSITION")},
        {QStringLiteral("vehicleId"), vehicle->id()},
        {QStringLiteral("matchesVehicleHome"), vehicle->reportedHomePosition() == vehicle->homePosition()},
        {QStringLiteral("coordinate"), QJsonObject{
            {QStringLiteral("available"), homeReceived},
            {QStringLiteral("valueValid"), vehicle->reportedHomePosition().isValid()},
            {QStringLiteral("rawValue"), _coordinateToJson(vehicle->reportedHomePosition())},
            {QStringLiteral("freshness"), QJsonObject{
                {QStringLiteral("state"), homeReceived ? QStringLiteral("connection_state") : QStringLiteral("missing")},
                {QStringLiteral("receivedAtUtc"), homeReceived ? QJsonValue(vehicle->homePositionReceivedAt().toString(Qt::ISODateWithMs)) : QJsonValue(QJsonValue::Null)},
                {QStringLiteral("semantics"), QStringLiteral("Flight-controller home received in this connection; retained until replaced or the connection is lost.")}
            }}
        }}
    });
    snapshot.insert(QStringLiteral("position"), QJsonObject{
        {QStringLiteral("source"), vehicle->coordinateSource()},
        {QStringLiteral("coordinate"), QJsonObject{
            {QStringLiteral("available"), positionAge >= 0},
            {QStringLiteral("valueValid"), vehicle->coordinate().isValid()},
            {QStringLiteral("rawValue"), _coordinateToJson(vehicle->coordinate())},
            {QStringLiteral("freshness"), QJsonObject{
                {QStringLiteral("state"), positionAge < 0 ? QStringLiteral("missing") : positionAge > 5000 ? QStringLiteral("stale") : QStringLiteral("fresh")},
                {QStringLiteral("receivedAtUtc"), positionAge < 0 ? QJsonValue(QJsonValue::Null) : QJsonValue(vehicle->coordinateReceivedAt().toString(Qt::ISODateWithMs))},
                {QStringLiteral("ageMs"), positionAge < 0 ? QJsonValue(QJsonValue::Null) : QJsonValue(positionAge)}
            }}
        }},
        {QStringLiteral("gps"), factGroupToJson(vehicle->gpsFactGroup())}
    });
    QJsonArray batteries;
    QmlObjectListModel *model = vehicle->batteries();
    for (int i = 0; i < model->count(); ++i) {
        const FactGroup *group = qobject_cast<const FactGroup*>(model->get(i));
        if (!group) continue;
        QJsonObject facts;
        for (const QString &name : {QStringLiteral("id"), QStringLiteral("percentRemaining"), QStringLiteral("voltage"), QStringLiteral("chargeState")}) {
            const Fact *fact = group->getFact(name);
            if (!fact) continue;
            const QJsonValue value = _variantToJson(fact->rawValue());
            facts.insert(name, QJsonObject{
                {QStringLiteral("available"), true}, {QStringLiteral("valueValid"), !value.isNull()},
                {QStringLiteral("rawValue"), value}, {QStringLiteral("rawUnits"), fact->rawUnits()},
                {QStringLiteral("freshness"), _telemetryFreshness(group, name, 5000)}
            });
        }
        batteries.append(QJsonObject{{QStringLiteral("available"), true},
            {QStringLiteral("telemetryAvailable"), group->telemetryAvailable()}, {QStringLiteral("facts"), facts}});
    }
    snapshot.insert(QStringLiteral("batteries"), batteries);
    return snapshot;
}

QJsonObject AIDiagnosticContextBuilder::_buildSysStatusSensorInfo(Vehicle *vehicle)
{
    QJsonObject object;
    if (!vehicle || !vehicle->sysStatusSensorInfo()) {
        object.insert(QStringLiteral("available"), false);
        return object;
    }

    QObject *sensorInfo = vehicle->sysStatusSensorInfo();
    const QStringList sensorNames = sensorInfo->property("sensorNames").toStringList();
    const QStringList sensorStatus = sensorInfo->property("sensorStatus").toStringList();
    QJsonArray sensors;
    const int count = qMin(sensorNames.size(), sensorStatus.size());
    for (int i = 0; i < count; ++i) {
        sensors.append(QJsonObject{
            { QStringLiteral("name"), sensorNames.at(i) },
            { QStringLiteral("status"), sensorStatus.at(i) }
        });
    }

    object.insert(QStringLiteral("available"), true);
    object.insert(QStringLiteral("sensors"), sensors);
    return object;
}

QJsonObject AIDiagnosticContextBuilder::buildHealthAndArmingCheckReport(Vehicle *vehicle)
{
    QJsonObject object;
    if (!vehicle || !vehicle->healthAndArmingCheckReport()) {
        object.insert(QStringLiteral("available"), false);
        return object;
    }

    HealthAndArmingCheckReport *report = vehicle->healthAndArmingCheckReport();
    const bool valid = report->valid();
    object.insert(QStringLiteral("available"), valid);
    object.insert(QStringLiteral("supported"), report->supported());
    object.insert(QStringLiteral("cacheValid"), valid);
    object.insert(QStringLiteral("modeGroup"), valid ? QJsonValue(report->currentModeGroup()) : QJsonValue(QJsonValue::Null));
    object.insert(QStringLiteral("canArm"), valid ? QJsonValue(report->canArm()) : QJsonValue(QJsonValue::Null));
    object.insert(QStringLiteral("canTakeoffAvailable"), report->takeoffCheckAvailable());
    object.insert(QStringLiteral("canTakeoff"), report->takeoffCheckAvailable() ? QJsonValue(report->canTakeoff()) : QJsonValue(QJsonValue::Null));
    object.insert(QStringLiteral("canStartMissionAvailable"), report->missionCheckAvailable());
    object.insert(QStringLiteral("canStartMission"), report->missionCheckAvailable() ? QJsonValue(report->canStartMission()) : QJsonValue(QJsonValue::Null));
    object.insert(QStringLiteral("hasWarningsOrErrors"), valid ? QJsonValue(report->hasWarningsOrErrors()) : QJsonValue(QJsonValue::Null));
    object.insert(QStringLiteral("gpsState"), valid && !report->gpsState().isEmpty() ? QJsonValue(report->gpsState()) : QJsonValue(QJsonValue::Null));
    object.insert(QStringLiteral("flightMode"), vehicle->flightMode());
    object.insert(QStringLiteral("freshness"), QJsonObject{
        {QStringLiteral("state"), valid ? QStringLiteral("event_state") : QStringLiteral("missing")},
        {QStringLiteral("decodedAtUtc"), report->lastReportDecodedAtUtc().isValid() ? QJsonValue(report->lastReportDecodedAtUtc().toString(Qt::ISODateWithMs)) : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("ageSinceDecodeMs"), report->reportAgeSinceDecodeMs() >= 0 ? QJsonValue(report->reportAgeSinceDecodeMs()) : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("receivedAtUtc"), QJsonValue(QJsonValue::Null)},
        {QStringLiteral("ageMs"), QJsonValue(QJsonValue::Null)},
        {QStringLiteral("semantics"), QStringLiteral("Event-driven cached state, invalidated on link loss or event-stream reset. Decode time is not telemetry reception time; unchanged reports need not be sent periodically.")}
    });
    object.insert(QStringLiteral("semanticBoundary"), QStringLiteral("Cached PX4 checks for known mode groups only. Null permissions are unknown. A supported report or canTakeoff=true is not a complete preflight clearance."));

    QJsonArray problems;
    if (QmlObjectListModel *problemModel = valid ? report->problemsForCurrentMode() : nullptr) {
        for (int i = 0; i < problemModel->count(); ++i) {
            const QObject *problem = problemModel->get(i);
            if (problem) {
                problems.append(QJsonObject{
                    { QStringLiteral("message"), problem->property("message").toString() },
                    { QStringLiteral("description"), problem->property("description").toString() },
                    { QStringLiteral("severity"), problem->property("severity").toString() }
                });
            }
        }
    }
    object.insert(QStringLiteral("problemsForCurrentMode"), problems);
    return object;
}

QJsonObject AIDiagnosticContextBuilder::buildLinkStatus(Vehicle *vehicle)
{
    QJsonObject object;
    if (!vehicle) {
        object.insert(QStringLiteral("available"), false);
        return object;
    }

    VehicleLinkManager *links = vehicle->vehicleLinkManager();
    const SharedLinkInterfacePtr primaryLink = links->primaryLink().lock();
    object.insert(QStringLiteral("available"), primaryLink && primaryLink->isConnected() && vehicle->messagesReceived() > 0);
    object.insert(QStringLiteral("primaryLinkAvailable"), primaryLink != nullptr);
    object.insert(QStringLiteral("primaryLinkConnected"), primaryLink && primaryLink->isConnected());
    object.insert(QStringLiteral("primaryLinkName"), links->primaryLinkName());
    object.insert(QStringLiteral("linkNames"), QJsonArray::fromStringList(links->linkNames()));
    object.insert(QStringLiteral("linkStatuses"), QJsonArray::fromStringList(links->linkStatuses()));
    object.insert(QStringLiteral("communicationLostEnabled"), links->communicationLostEnabled());
    object.insert(QStringLiteral("communicationLost"), vehicle->vehicleLinkManager()->communicationLost());
    object.insert(QStringLiteral("mavlinkSentCount"), QJsonValue::fromVariant(QVariant::fromValue(vehicle->mavlinkSentCount())));
    object.insert(QStringLiteral("mavlinkReceivedCount"), QJsonValue::fromVariant(QVariant::fromValue(vehicle->mavlinkReceivedCount())));
    object.insert(QStringLiteral("mavlinkLossCount"), QJsonValue::fromVariant(QVariant::fromValue(vehicle->mavlinkLossCount())));
    object.insert(QStringLiteral("statisticsAvailable"), vehicle->mavlinkReceivedCount() > 0);
    object.insert(QStringLiteral("mavlinkLossPercent"), vehicle->mavlinkReceivedCount() > 0 ? QJsonValue(vehicle->mavlinkLossPercent()) : QJsonValue(QJsonValue::Null));
    object.insert(QStringLiteral("lossPercentKind"), QStringLiteral("smoothed_cumulative_channel_loss"));
    object.insert(QStringLiteral("measurementWindowMs"), QJsonValue(QJsonValue::Null));
    object.insert(QStringLiteral("counterSemantics"), QStringLiteral("MAVLinkProtocol counters aggregate a channel since its reset; mavlinkSentCount is expected incoming messages (received + lost), not QGC transmissions. These are not a recent observation window."));
    object.insert(QStringLiteral("messagesReceived"), QJsonValue::fromVariant(QVariant::fromValue(vehicle->messagesReceived())));
    object.insert(QStringLiteral("messagesSent"), QJsonValue::fromVariant(QVariant::fromValue(vehicle->messagesSent())));
    object.insert(QStringLiteral("messagesLost"), QJsonValue::fromVariant(QVariant::fromValue(vehicle->messagesLost())));
    object.insert(QStringLiteral("freshness"), QJsonObject{{QStringLiteral("state"), QStringLiteral("unknown")}});
    object.insert(QStringLiteral("radioStatusAvailable"), false);
    for (const QString &key : {QStringLiteral("telemetryRRSSI"), QStringLiteral("telemetryLRSSI"), QStringLiteral("telemetryRXErrors"),
                              QStringLiteral("telemetryFixed"), QStringLiteral("telemetryTXBuffer"), QStringLiteral("telemetryLNoise"), QStringLiteral("telemetryRNoise")}) {
        object.insert(key, QJsonValue(QJsonValue::Null));
    }
    object.insert(QStringLiteral("mavlinkSigning"), vehicle->mavlinkSigning());
    return object;
}

QJsonObject AIDiagnosticContextBuilder::_telemetryFreshness(const FactGroup *factGroup, const QString &factName, qint64 maxAgeMsecs)
{
    const qint64 age = factGroup->telemetryAgeMsecs(factName);
    const QString state = !factGroup->telemetryAvailable() ? QStringLiteral("missing")
        : age < 0 ? QStringLiteral("unknown")
        : age > maxAgeMsecs ? QStringLiteral("stale") : QStringLiteral("fresh");
    return QJsonObject{
        {QStringLiteral("state"), state},
        {QStringLiteral("receivedAtUtc"), age < 0 ? QJsonValue(QJsonValue::Null) : QJsonValue(factGroup->telemetryReceivedAt(factName).toString(Qt::ISODateWithMs))},
        {QStringLiteral("ageMs"), age < 0 ? QJsonValue(QJsonValue::Null) : QJsonValue(age)},
        {QStringLiteral("staleAfterMs"), maxAgeMsecs}
    };
}

QJsonObject AIDiagnosticContextBuilder::factGroupToJson(const FactGroup *factGroup, qint64 maxAgeMsecs)
{
    QJsonObject object;
    if (!factGroup) {
        object.insert(QStringLiteral("available"), false);
        return object;
    }

    object.insert(QStringLiteral("available"), true);
    object.insert(QStringLiteral("telemetryAvailable"), factGroup->telemetryAvailable());
    object.insert(QStringLiteral("freshness"), _telemetryFreshness(factGroup, QString(), maxAgeMsecs));
    QJsonObject facts;
    for (const QString &factName : factGroup->factNames()) {
        QJsonObject fact = _factToJson(factGroup->getFact(factName));
        fact.insert(QStringLiteral("freshness"), _telemetryFreshness(factGroup, factName, maxAgeMsecs));
        facts.insert(factName, fact);
    }
    object.insert(QStringLiteral("facts"), facts);
    return object;
}

QJsonObject AIDiagnosticContextBuilder::_factToJson(const Fact *fact)
{
    QJsonObject object;
    if (!fact) {
        object.insert(QStringLiteral("available"), false);
        return object;
    }

    object.insert(QStringLiteral("available"), true);
    object.insert(QStringLiteral("name"), fact->name());
    object.insert(QStringLiteral("componentId"), fact->componentId());
    object.insert(QStringLiteral("value"), _variantToJson(fact->cookedValue()));
    object.insert(QStringLiteral("rawValue"), _variantToJson(fact->rawValue()));
    object.insert(QStringLiteral("valueValid"), !_variantToJson(fact->rawValue()).isNull());
    object.insert(QStringLiteral("valueString"), fact->cookedValueString());
    object.insert(QStringLiteral("rawValueString"), fact->rawValueString());
    object.insert(QStringLiteral("rawValueStringFullPrecision"), fact->rawValueStringFullPrecision());
    object.insert(QStringLiteral("units"), fact->cookedUnits());
    object.insert(QStringLiteral("rawUnits"), fact->rawUnits());
    object.insert(QStringLiteral("type"), static_cast<int>(fact->type()));
    object.insert(QStringLiteral("shortDescription"), fact->shortDescription());
    object.insert(QStringLiteral("longDescription"), fact->longDescription());
    object.insert(QStringLiteral("category"), fact->category());
    object.insert(QStringLiteral("group"), fact->group());
    object.insert(QStringLiteral("decimalPlaces"), fact->decimalPlaces());
    object.insert(QStringLiteral("defaultValueAvailable"), fact->defaultValueAvailable());
    if (fact->defaultValueAvailable()) {
        object.insert(QStringLiteral("defaultValue"), _variantToJson(fact->cookedDefaultValue()));
        object.insert(QStringLiteral("defaultValueString"), fact->cookedDefaultValueString());
        object.insert(QStringLiteral("valueEqualsDefault"), fact->valueEqualsDefault());
    }
    object.insert(QStringLiteral("min"), _variantToJson(fact->cookedMin()));
    object.insert(QStringLiteral("minString"), fact->cookedMinString());
    object.insert(QStringLiteral("minIsDefaultForType"), fact->minIsDefaultForType());
    object.insert(QStringLiteral("max"), _variantToJson(fact->cookedMax()));
    object.insert(QStringLiteral("maxString"), fact->cookedMaxString());
    object.insert(QStringLiteral("maxIsDefaultForType"), fact->maxIsDefaultForType());
    object.insert(QStringLiteral("increment"), fact->cookedIncrement());
    object.insert(QStringLiteral("readOnly"), fact->readOnly());
    object.insert(QStringLiteral("writeOnly"), fact->writeOnly());
    object.insert(QStringLiteral("volatileValue"), fact->volatileValue());
    object.insert(QStringLiteral("vehicleRebootRequired"), fact->vehicleRebootRequired());
    object.insert(QStringLiteral("qgcRebootRequired"), fact->qgcRebootRequired());
    object.insert(QStringLiteral("enumStrings"), QJsonArray::fromStringList(fact->enumStrings()));
    object.insert(QStringLiteral("enumValues"), QJsonArray::fromVariantList(fact->enumValues()));
    object.insert(QStringLiteral("bitmaskStrings"), QJsonArray::fromStringList(fact->bitmaskStrings()));
    object.insert(QStringLiteral("bitmaskValues"), QJsonArray::fromVariantList(fact->bitmaskValues()));
    object.insert(QStringLiteral("selectedBitmaskStrings"), QJsonArray::fromStringList(fact->selectedBitmaskStrings()));
    return object;
}

QJsonObject AIDiagnosticContextBuilder::parameterToJson(const Fact *fact)
{
    QJsonObject object = _factToJson(fact);
    object.insert(QStringLiteral("kind"), QStringLiteral("px4Parameter"));
    if (fact) {
        object.insert(QStringLiteral("parameterName"), fact->name());
        object.insert(QStringLiteral("componentId"), fact->componentId());
    }
    return object;
}

QJsonValue AIDiagnosticContextBuilder::_variantToJson(const QVariant &value)
{
    if (!value.isValid() || value.isNull()) {
        return QJsonValue();
    }

    switch (value.metaType().id()) {
    case QMetaType::Float:
    case QMetaType::Double: {
        const double number = value.toDouble();
        return std::isfinite(number) ? QJsonValue(number) : QJsonValue();
    }
    default:
        return QJsonValue::fromVariant(value);
    }
}
