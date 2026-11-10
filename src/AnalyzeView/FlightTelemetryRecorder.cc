#include "FlightTelemetryRecorder.h"

#include <QtCore/QJsonDocument>
#include <QtCore/QtMath>

#include <cmath>

namespace {
QJsonObject number(double value, const QString &unit, bool known = true, bool valid = true)
{
    valid = valid && std::isfinite(value);
    return {{QStringLiteral("value"), known && valid ? QJsonValue(value) : QJsonValue(QJsonValue::Null)},
            {QStringLiteral("unit"), unit},
            {QStringLiteral("state"), !known ? QStringLiteral("missing") : valid ? QStringLiteral("valid") : QStringLiteral("invalid")}};
}

QJsonObject bootTime(quint32 value)
{
    return {{QStringLiteral("value"), static_cast<qint64>(value)}, {QStringLiteral("unit"), QStringLiteral("ms")},
            {QStringLiteral("clock"), QStringLiteral("vehicle_boot")}};
}
} // namespace

FlightTelemetryRecorder::FlightTelemetryRecorder(qsizetype maxSamples, qint64 maxBytes)
    : _maxSamples(maxSamples), _maxBytes(maxBytes)
{
}

void FlightTelemetryRecorder::start(const QString &flightId)
{
    _flightId = flightId;
    _samples = {};
    _sources.clear();
    _bytes = 0;
    _endOffsetMs = -1;
    _dropped = 0;
}

void FlightTelemetryRecorder::stop(qint64 offsetMs) { _endOffsetMs = offsetMs; }

bool FlightTelemetryRecorder::record(const mavlink_message_t &message, const QString &receivedAtUtc, qint64 offsetMs)
{
    if (_flightId.isEmpty() || _endOffsetMs >= 0) return false;
    QJsonObject fields;
    QJsonObject sourceTime;
    QString name;
    QString discriminator;
    int staleAfterMs = 3000;
    switch (message.msgid) {
    case MAVLINK_MSG_ID_GLOBAL_POSITION_INT: {
        mavlink_global_position_int_t value{};
        mavlink_msg_global_position_int_decode(&message, &value);
        name = QStringLiteral("GLOBAL_POSITION_INT");
        staleAfterMs = 2000;
        sourceTime = bootTime(value.time_boot_ms);
        fields = {{"latitude", number(value.lat / 1e7, "deg", true, std::abs(static_cast<qint64>(value.lat)) <= 900000000)},
                  {"longitude", number(value.lon / 1e7, "deg", true, std::abs(static_cast<qint64>(value.lon)) <= 1800000000)},
                  {"altitudeMsl", number(value.alt / 1000.0, "m")},
                  {"altitudeAboveHome", number(value.relative_alt / 1000.0, "m")},
                  {"velocityNorth", number(value.vx / 100.0, "m/s")},
                  {"velocityEast", number(value.vy / 100.0, "m/s")},
                  {"velocityDown", number(value.vz / 100.0, "m/s")},
                  {"groundSpeed", number(std::hypot(value.vx, value.vy) / 100.0, "m/s")},
                  {"heading", number(value.hdg / 100.0, "deg", value.hdg != UINT16_MAX, value.hdg < 36000)}};
        break;
    }
    case MAVLINK_MSG_ID_ATTITUDE: {
        mavlink_attitude_t value{};
        mavlink_msg_attitude_decode(&message, &value);
        name = QStringLiteral("ATTITUDE");
        staleAfterMs = 1000;
        sourceTime = bootTime(value.time_boot_ms);
        fields = {{"roll", number(qRadiansToDegrees(value.roll), "deg", true, std::abs(value.roll) <= M_PI + 1e-6)},
                  {"pitch", number(qRadiansToDegrees(value.pitch), "deg", true, std::abs(value.pitch) <= M_PI + 1e-6)},
                  {"yaw", number(qRadiansToDegrees(value.yaw), "deg", true, std::abs(value.yaw) <= M_PI + 1e-6)},
                  {"rollRate", number(qRadiansToDegrees(value.rollspeed), "deg/s")},
                  {"pitchRate", number(qRadiansToDegrees(value.pitchspeed), "deg/s")},
                  {"yawRate", number(qRadiansToDegrees(value.yawspeed), "deg/s")}};
        break;
    }
    case MAVLINK_MSG_ID_ATTITUDE_QUATERNION: {
        mavlink_attitude_quaternion_t value{};
        mavlink_msg_attitude_quaternion_decode(&message, &value);
        name = QStringLiteral("ATTITUDE_QUATERNION");
        staleAfterMs = 1000;
        sourceTime = bootTime(value.time_boot_ms);
        const double norm = std::hypot(std::hypot(value.q1, value.q2), std::hypot(value.q3, value.q4));
        const bool normalized = std::isfinite(norm) && std::abs(norm - 1) < 0.01;
        fields = {{"w", number(value.q1, "1", true, normalized)}, {"x", number(value.q2, "1", true, normalized)},
                  {"y", number(value.q3, "1", true, normalized)}, {"z", number(value.q4, "1", true, normalized)},
                  {"rollRate", number(qRadiansToDegrees(value.rollspeed), "deg/s")},
                  {"pitchRate", number(qRadiansToDegrees(value.pitchspeed), "deg/s")},
                  {"yawRate", number(qRadiansToDegrees(value.yawspeed), "deg/s")}};
        // Preserve the display-frame rotation separately; do not silently apply it.
        const bool hasOffset = value.repr_offset_q[0] != 0 || value.repr_offset_q[1] != 0
            || value.repr_offset_q[2] != 0 || value.repr_offset_q[3] != 0;
        fields.insert("representationOffset", QJsonArray{number(value.repr_offset_q[0], "1", hasOffset), number(value.repr_offset_q[1], "1", hasOffset),
                                                        number(value.repr_offset_q[2], "1", hasOffset), number(value.repr_offset_q[3], "1", hasOffset)});
        fields.insert("quaternionNorm", number(norm, "1", true, normalized));
        break;
    }
    case MAVLINK_MSG_ID_BATTERY_STATUS: {
        mavlink_battery_status_t value{};
        mavlink_msg_battery_status_decode(&message, &value);
        name = QStringLiteral("BATTERY_STATUS");
        discriminator = QString::number(value.id);
        staleAfterMs = 5000;
        double millivolts = 0;
        bool known = false;
        bool valid = true;
        QJsonArray rawVoltages;
        QJsonArray rawExtendedVoltages;
        for (quint16 voltage : value.voltages) {
            rawVoltages.append(voltage);
            if (voltage == UINT16_MAX) continue;
            known = true;
            valid = valid && voltage > 0;
            millivolts += voltage;
        }
        for (quint16 voltage : value.voltages_ext) {
            rawExtendedVoltages.append(voltage);
            if (!voltage) continue;
            known = true;
            millivolts += voltage;
        }
        fields = {{"batteryId", number(value.id, "1")},
                  {"voltage", number(millivolts / 1000.0, "V", known, valid)},
                  {"current", number(value.current_battery / 100.0, "A", value.current_battery != -1)},
                  {"remaining", number(value.battery_remaining, "%", value.battery_remaining != -1,
                                       value.battery_remaining >= 0 && value.battery_remaining <= 100)},
                  {"temperature", number(value.temperature / 100.0, "degC", value.temperature != INT16_MAX)},
                  {"consumedCharge", number(value.current_consumed, "mAh", value.current_consumed != -1, value.current_consumed >= 0)},
                  {"remainingTime", number(value.time_remaining, "s", value.time_remaining != 0, value.time_remaining > 0)},
                  {"chargeState", number(value.charge_state, "MAV_BATTERY_CHARGE_STATE", value.charge_state != MAV_BATTERY_CHARGE_STATE_UNDEFINED,
                                         value.charge_state < MAV_BATTERY_CHARGE_STATE_ENUM_END)}};
        fields.insert("rawVoltagesMv", rawVoltages);
        fields.insert("rawExtendedVoltagesMv", rawExtendedVoltages);
        break;
    }
    case MAVLINK_MSG_ID_GPS_RAW_INT: {
        mavlink_gps_raw_int_t value{};
        mavlink_msg_gps_raw_int_decode(&message, &value);
        name = QStringLiteral("GPS_RAW_INT");
        staleAfterMs = 2000;
        // A decimal string preserves the full uint64 without JSON double rounding.
        sourceTime = {{"value", QString::number(value.time_usec)}, {"unit", "us"}, {"clock", "unix_or_vehicle_boot"}};
        fields = {{"fixType", number(value.fix_type, "GPS_FIX_TYPE", true, value.fix_type < GPS_FIX_TYPE_ENUM_END)},
                  {"satellitesVisible", number(value.satellites_visible, "1", value.satellites_visible != UINT8_MAX)},
                  {"hdop", number(value.eph / 100.0, "1", value.eph != UINT16_MAX)},
                  {"vdop", number(value.epv / 100.0, "1", value.epv != UINT16_MAX)},
                  {"groundSpeed", number(value.vel / 100.0, "m/s", value.vel != UINT16_MAX)},
                  {"courseOverGround", number(value.cog / 100.0, "deg", value.cog != UINT16_MAX, value.cog < 36000)}};
        break;
    }
    case MAVLINK_MSG_ID_HEARTBEAT: {
        mavlink_heartbeat_t value{};
        mavlink_msg_heartbeat_decode(&message, &value);
        if (value.type == MAV_TYPE_GCS) return false;
        name = QStringLiteral("HEARTBEAT");
        fields = {{"armed", static_cast<bool>(value.base_mode & MAV_MODE_FLAG_SAFETY_ARMED)},
                  {"baseMode", number(value.base_mode, "MAV_MODE_FLAG")}, {"customMode", number(value.custom_mode, "firmware_mode")},
                  {"systemStatus", number(value.system_status, "MAV_STATE", true, value.system_status < MAV_STATE_ENUM_END)}};
        break;
    }
    case MAVLINK_MSG_ID_EXTENDED_SYS_STATE: {
        mavlink_extended_sys_state_t value{};
        mavlink_msg_extended_sys_state_decode(&message, &value);
        name = QStringLiteral("EXTENDED_SYS_STATE");
        fields = {{"landedState", number(value.landed_state, "MAV_LANDED_STATE", value.landed_state != MAV_LANDED_STATE_UNDEFINED,
                                        value.landed_state < MAV_LANDED_STATE_ENUM_END)},
                  {"vtolState", number(value.vtol_state, "MAV_VTOL_STATE", value.vtol_state != MAV_VTOL_STATE_UNDEFINED,
                                      value.vtol_state < MAV_VTOL_STATE_ENUM_END)}};
        break;
    }
    case MAVLINK_MSG_ID_MISSION_CURRENT: {
        mavlink_mission_current_t value{};
        mavlink_msg_mission_current_decode(&message, &value);
        name = QStringLiteral("MISSION_CURRENT");
        fields = {{"sequence", number(value.seq, "1")}, {"total", number(value.total, "1", value.total != 0)},
                  {"missionState", number(value.mission_state, "MISSION_STATE", value.mission_state != MISSION_STATE_UNKNOWN,
                                          value.mission_state < MISSION_STATE_ENUM_END)},
                  {"missionId", number(value.mission_id, "1", value.mission_id != 0)}};
        break;
    }
    case MAVLINK_MSG_ID_MISSION_ITEM_REACHED: {
        mavlink_mission_item_reached_t value{};
        mavlink_msg_mission_item_reached_decode(&message, &value);
        name = QStringLiteral("MISSION_ITEM_REACHED");
        fields = {{"sequence", number(value.seq, "1")}};
        staleAfterMs = 0; // An event, not a periodically refreshed state.
        break;
    }
    case MAVLINK_MSG_ID_STATUSTEXT: {
        mavlink_statustext_t value{};
        mavlink_msg_statustext_decode(&message, &value);
        name = QStringLiteral("STATUSTEXT");
        const QByteArray bytes(value.text, sizeof(value.text));
        const int terminator = bytes.indexOf('\0');
        const QByteArray text = terminator < 0 ? bytes : bytes.left(terminator);
        fields = {{"severity", number(value.severity, "MAV_SEVERITY", true, value.severity < MAV_SEVERITY_ENUM_END)}, {"text", QString::fromUtf8(text)},
                  {"textBytesBase64", QString::fromLatin1(text.toBase64())},
                  {"id", number(value.id, "1")}, {"chunkSequence", number(value.chunk_seq, "1")},
                  {"chunkTerminated", terminator >= 0}};
        staleAfterMs = 0;
        break;
    }
    default:
        return false;
    }
    const QString key = discriminator.isEmpty() ? name : name + QLatin1Char(':') + discriminator;
    Source &source = _sources[key];
    source.message = name;
    source.receivedAtUtc = receivedAtUtc;
    source.offsetMs = offsetMs;
    source.staleAfterMs = staleAfterMs;
    ++source.received;
    QJsonObject sample{{"sampleIndex", _samples.size()}, {"flightId", _flightId},
                       {"receivedAtUtc", receivedAtUtc}, {"offsetMs", offsetMs},
                       {"source", QJsonObject{{"message", name}, {"messageId", static_cast<int>(message.msgid)},
                                              {"systemId", message.sysid}, {"componentId", message.compid},
                                              {"sequence", message.seq}}},
                       {"sourceTime", sourceTime}, {"fields", fields}};
    const qint64 bytes = QJsonDocument(sample).toJson(QJsonDocument::Compact).size();
    if (_samples.size() >= _maxSamples || _bytes + bytes > _maxBytes) {
        ++_dropped;
        return true;
    }
    _samples.append(sample);
    _bytes += bytes;
    ++source.stored;
    return true;
}

QJsonObject FlightTelemetryRecorder::summary(qint64 offsetMs) const
{
    if (_endOffsetMs >= 0) offsetMs = _endOffsetMs;
    QJsonObject sources;
    for (auto it = _sources.cbegin(); it != _sources.cend(); ++it) {
        const Source &source = it.value();
        const qint64 age = qMax<qint64>(0, offsetMs - source.offsetMs);
        sources.insert(it.key(), QJsonObject{{"message", source.message}, {"receivedCount", source.received}, {"storedCount", source.stored},
            {"lastReceivedAtUtc", source.receivedAtUtc}, {"lastOffsetMs", source.offsetMs}, {"ageMs", age},
            {"staleAfterMs", source.staleAfterMs},
            {"state", !source.staleAfterMs ? QStringLiteral("event")
                : age >= source.staleAfterMs ? QStringLiteral("stale") : QStringLiteral("fresh")}});
    }
    return {{"sampleCount", _samples.size()}, {"encodedSampleBytes", _bytes}, {"maxSamples", _maxSamples},
            {"maxEncodedBytes", _maxBytes}, {"droppedCount", _dropped}, {"truncated", _dropped > 0},
            {"sources", sources}};
}
