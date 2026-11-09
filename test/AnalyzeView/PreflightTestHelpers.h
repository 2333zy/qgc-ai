#pragma once

#include "UnitTest.h"
#include "Vehicle.h"
#include "MissionItem.h"
#include "MissionManager.h"
#include "HealthAndArmingCheckReport.h"
#include "QmlObjectListModel.h"
#include <QtCore/QJsonArray>
#include <QtTest/QSignalSpy>
#include <algorithm>
#include <iterator>

namespace PreflightTestHelpers {

inline bool receiveTelemetry(Vehicle *vehicle, MockLink *link, mavlink_message_t message)
{
    return QMetaObject::invokeMethod(vehicle, "_mavlinkMessageReceived", Qt::DirectConnection,
        Q_ARG(LinkInterface*, link), Q_ARG(mavlink_message_t, message));
}

inline bool providePositionTelemetry(Vehicle *vehicle, MockLink *link)
{
    mavlink_message_t message{};
    mavlink_gps_raw_int_t gps{};
    gps.fix_type = GPS_FIX_TYPE_3D_FIX;
    gps.lat = 374219999;
    gps.lon = -1220840575;
    gps.alt = 100000;
    gps.satellites_visible = 12;
    gps.eph = 80;
    mavlink_msg_gps_raw_int_encode(vehicle->id(), MAV_COMP_ID_AUTOPILOT1, &message, &gps);
    if (!receiveTelemetry(vehicle, link, message)) return false;
    mavlink_global_position_int_t position{};
    position.lat = gps.lat;
    position.lon = gps.lon;
    position.alt = gps.alt;
    mavlink_msg_global_position_int_encode(vehicle->id(), MAV_COMP_ID_AUTOPILOT1, &message, &position);
    return receiveTelemetry(vehicle, link, message);
}

inline bool provideHomeTelemetry(Vehicle *vehicle, MockLink *link, int latitude = 374219999, int longitude = -1220840575, int altitude = 100000)
{
    mavlink_message_t message{};
    mavlink_home_position_t home{};
    home.latitude = latitude;
    home.longitude = longitude;
    home.altitude = altitude;
    mavlink_msg_home_position_encode(vehicle->id(), MAV_COMP_ID_AUTOPILOT1, &message, &home);
    return receiveTelemetry(vehicle, link, message);
}

inline events::HealthAndArmingChecks::Results permissionResults(bool allowMission)
{
    // Decode a complete event batch with separate current, takeoff, and mission groups.
    using namespace events::parser;
    EnumDefinition healthEnum{};
    healthEnum.entries.emplace(1, EnumEntryDefinition{"gps", "GPS"});
    EnumDefinition modeEnum{};
    modeEnum.entries.emplace(1, EnumEntryDefinition{"current", "Current"});
    modeEnum.entries.emplace(2, EnumEntryDefinition{"takeoff", "Takeoff"});
    modeEnum.entries.emplace(4, EnumEntryDefinition{"mission", "Mission"});
    Config config;
    EventDefinition arming{};
    arming.group_name = "arming_check";
    arming.type = "summary";
    arming.arguments = {{"chunk", BaseType::uint8_t}, {"error", BaseType::uint8_t, &healthEnum},
        {"warning", BaseType::uint8_t, &healthEnum}, {"can_arm", BaseType::uint8_t, &modeEnum}, {"can_run", BaseType::uint8_t, &modeEnum}};
    events::EventType armingEvent{};
    armingEvent.arguments[3] = allowMission ? 7 : 3;
    armingEvent.arguments[4] = 7;
    events::HealthAndArmingChecks checks;
    checks.handleEvent(ParsedEvent(armingEvent, config, arming));
    EventDefinition health{};
    health.group_name = "health";
    health.type = "summary";
    health.arguments = {{"chunk", BaseType::uint8_t}, {"present", BaseType::uint8_t, &healthEnum},
        {"error", BaseType::uint8_t, &healthEnum}, {"warning", BaseType::uint8_t, &healthEnum}};
    events::EventType healthEvent{};
    healthEvent.arguments[1] = 1;
    checks.handleEvent(ParsedEvent(healthEvent, config, health));
    return checks.results();
}

inline void provideCompleteBatteryTelemetry(Vehicle *vehicle)
{
    // MockLink deliberately publishes a second battery with unknown voltage.
    // Supply valid BATTERY_STATUS samples explicitly for tests that require a
    // complete collection; the timeout test keeps MockLink's missing evidence.
    for (int i = 0; i < vehicle->batteries()->count(); ++i) {
        FactGroup *group = qobject_cast<FactGroup*>(vehicle->batteries()->get(i));
        mavlink_battery_status_t status{};
        status.id = group->getFact(QStringLiteral("id"))->rawValue().toInt();
        status.battery_remaining = 80;
        status.charge_state = MAV_BATTERY_CHARGE_STATE_OK;
        std::fill(std::begin(status.voltages), std::end(status.voltages), UINT16_MAX);
        status.voltages[0] = 22200;
        mavlink_message_t message{};
        mavlink_msg_battery_status_encode(vehicle->id(), MAV_COMP_ID_AUTOPILOT1, &message, &status);
        group->handleMessage(vehicle, message);
    }
}

inline bool provideMissionRoute(Vehicle *vehicle, bool withSpeedSetting = false)
{
    MissionManager *manager = vehicle->missionManager();
    // Use the normal upload protocol, including QGC's planned-home item.
    QList<MissionItem*> missionItems;
    missionItems.append(new MissionItem(0, MAV_CMD_NAV_WAYPOINT, MAV_FRAME_GLOBAL_RELATIVE_ALT,
        0, 0, 0, 0, 37.4219999, -122.0840575, 0, true, false, manager));
    int sequence = 1;
    if (withSpeedSetting) {
        missionItems.append(new MissionItem(sequence++, MAV_CMD_DO_CHANGE_SPEED, MAV_FRAME_MISSION,
            1, 5, -1, 0, 0, 0, 0, true, true, manager));
    }
    missionItems.append(new MissionItem(sequence++, MAV_CMD_NAV_TAKEOFF, MAV_FRAME_GLOBAL_RELATIVE_ALT,
        0, 0, 0, 0, 37.4219999, -122.0840575, 10, true, !withSpeedSetting, manager));
    missionItems.append(new MissionItem(sequence++, MAV_CMD_NAV_WAYPOINT, MAV_FRAME_GLOBAL_RELATIVE_ALT,
        0, 0, 0, 0, 37.4221, -122.0842, 20, true, false, manager));
    missionItems.append(new MissionItem(sequence++, MAV_CMD_NAV_RETURN_TO_LAUNCH, MAV_FRAME_GLOBAL_RELATIVE_ALT,
        0, 0, 0, 0, 0, 0, 0, true, false, manager));
    QSignalSpy completed(manager, &MissionManager::sendComplete);
    manager->writeMissionItems(missionItems);
    return (completed.count() > 0 || completed.wait(5000)) && !completed.first().first().toBool();
}

} // namespace PreflightTestHelpers
