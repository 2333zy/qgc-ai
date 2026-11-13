/**
 * @file FlightSessionService.cc
 * @brief Record confirmed flights with actual aircraft snapshots and verified draft provenance.
 * @author Original contributors: see Git history; Codex (M4 provenance)
 * @date 2026-11-12 (M4 provenance)
 * @ingroup AnalyzeView
 */
#include "FlightSessionService.h"

#include "AIDiagnosticContextBuilder.h"
#include "AppSettings.h"
#include "FirmwarePlugin.h"
#include "FlightReportBuilder.h"
#include "MissionManager.h"
#include "SettingsManager.h"
#include "Vehicle.h"
#include "VehicleLinkManager.h"

#include <QtCore/QCryptographicHash>
#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QFutureWatcher>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QSaveFile>
#include <QtCore/QUuid>
#include <QtCore/QUrl>
#include <QtConcurrent/QtConcurrentRun>

#include <utility>

namespace {
QString utcNow() { return QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs); }
bool starting(const QString &state)
{
    return state == QStringLiteral("setting_mode") || state == QStringLiteral("arming") || state == QStringLiteral("waiting_takeoff");
}

QVariantMap writeRecording(const QString &path, QJsonObject record)
{
    QVariantMap result{{QStringLiteral("storage"), QStringLiteral("error")}, {QStringLiteral("recordPath"), path}};
    // Calculate from the same frozen object that is committed below. A disk error
    // still leaves a visible, explicitly unsaved report for the current attempt.
    const QJsonObject report = FlightReportBuilder::build(record);
    if (report.isEmpty()) {
        result.insert(QStringLiteral("reportError"), FlightSessionService::tr("A basic report could not be generated from this recording."));
    } else {
        record.insert(QStringLiteral("report"), report);
        result.insert(QStringLiteral("report"), report.toVariantMap());
        result.insert(QStringLiteral("reportError"), QString());
    }
    const auto fail = [&result](const QString &text) {
        result.remove(QStringLiteral("savedAtUtc"));
        result.insert(QStringLiteral("saveError"), text);
        return result;
    };
    if (path.isEmpty()) return fail(FlightSessionService::tr("The QGC data save directory is not configured."));
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        return fail(FlightSessionService::tr("The flight-record directory could not be created."));
    }
    if (QFileInfo::exists(path)) return fail(FlightSessionService::tr("A flight-record file already exists at this path; it was not overwritten."));
    QSaveFile file(path);
    // Never fall back to direct writing: an incomplete JSON must not look saved.
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly)) return fail(file.errorString());
    const QString savedAt = utcNow();
    result.insert(QStringLiteral("savedAtUtc"), savedAt);
    record.insert(QStringLiteral("savedAtUtc"), savedAt);
    QJsonObject session = record.value(QStringLiteral("session")).toObject();
    session.insert(QStringLiteral("storage"), QStringLiteral("saved"));
    session.insert(QStringLiteral("recordPath"), path);
    session.insert(QStringLiteral("savedAtUtc"), savedAt);
    session.remove(QStringLiteral("saveError"));
    record.insert(QStringLiteral("session"), session);
    const QByteArray data = QJsonDocument(record).toJson(QJsonDocument::Compact) + '\n';
    if (file.write(data) != data.size()) {
        const QString error = file.errorString();
        file.cancelWriting();
        return fail(error);
    }
    if (!file.commit()) return fail(file.errorString());
    result.insert(QStringLiteral("storage"), QStringLiteral("saved"));
    result.insert(QStringLiteral("recordDirectoryUrl"), QUrl::fromLocalFile(QFileInfo(path).absolutePath()).toString());
    result.insert(QStringLiteral("recordFileUrl"), QUrl::fromLocalFile(path).toString());
    result.insert(QStringLiteral("saveError"), QString());
    return result;
}
} // namespace

FlightSessionService::FlightSessionService(QObject *parent)
    : QObject(parent)
{
    _saveThreadPool.setMaxThreadCount(1);
    _timer.setInterval(250);
    connect(&_timer, &QTimer::timeout, this, &FlightSessionService::_evaluate);
}

FlightSessionService::~FlightSessionService() { _detachVehicle(); }

QVariantMap FlightSessionService::latestReportSession() const
{
    // Keep the previous ended report accessible while a new flight is recording.
    // Save completions are matched by flightId, rather than whichever aircraft is active.
    for (auto it = _history.crbegin(); it != _history.crend(); ++it) {
        const QVariantMap entry = it->toMap();
        if (!entry.value(QStringLiteral("report")).toMap().isEmpty()) return entry;
    }
    return {};
}

QString FlightSessionService::routeContentHash(const QJsonObject &mission)
{
    QJsonArray items;
    for (const QJsonValue &value : mission.value(QStringLiteral("items")).toArray()) {
        const QJsonObject item = value.toObject();
        QJsonObject content;
        for (const QString &key : {QStringLiteral("sequenceNumber"), QStringLiteral("command"), QStringLiteral("frame"),
                                  QStringLiteral("autoContinue"), QStringLiteral("parameters")}) {
            content.insert(key, item.value(key));
        }
        items.append(content);
    }
    const QJsonObject content{{QStringLiteral("version"), 1}, {QStringLiteral("items"), items}};
    return QString::fromLatin1(QCryptographicHash::hash(QJsonDocument(content).toJson(QJsonDocument::Compact),
                                                       QCryptographicHash::Sha256).toHex());
}

QString FlightSessionService::beginSession(Vehicle *vehicle, const QVariantMap &request, const QVariantMap &readiness,
                                           const QVariantMap &preflightReport, const QJsonObject &snapshot)
{
    const QString requestId = request.value(QStringLiteral("requestId")).toString();
    if (!vehicle || requestId.isEmpty()) return {};
    if (_session.value(QStringLiteral("requestId")).toString() == requestId) {
        return vehicle == _vehicle ? _session.value(QStringLiteral("flightId")).toString() : QString();
    }
    // An unresolved observation must not be silently overwritten by another start.
    if (_observing) return {};
    _detachVehicle();
    _clock.start();
    _heartbeatMs = _landedMs = _takeoffMs = _onGroundMs = _endCandidateMs = -1;
    _landedState = MAV_LANDED_STATE_UNDEFINED;
    _armed = _everArmed = _linkLost = _routeChanged = _missionActiveObserved = false;
    _missionId = 0;
    battery_states_.clear();
    gps_fix_ = -1;
    _vehicleUid = vehicle->vehicleUID();
    _observing = true;
    const QString flightId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    _telemetry.start(flightId);
    const QString now = utcNow();
    _session = {
        {QStringLiteral("schemaVersion"), 1},
        {QStringLiteral("flightId"), flightId},
        {QStringLiteral("requestId"), requestId},
        {QStringLiteral("checkId"), readiness.value(QStringLiteral("checkId"))},
        {QStringLiteral("vehicleSessionId"), readiness.value(QStringLiteral("vehicleSessionId"))},
        {QStringLiteral("vehicleId"), vehicle->id()},
        {QStringLiteral("vehicleIdentity"),
         QVariantMap{{QStringLiteral("systemId"), vehicle->id()},
                     {QStringLiteral("componentId"), vehicle->defaultComponentId()},
                     {QStringLiteral("uid"), _vehicleUid ? QString::number(_vehicleUid) : QString()},
                     {QStringLiteral("firmwareMajor"), vehicle->firmwareMajorVersion()},
                     {QStringLiteral("firmwareMinor"), vehicle->firmwareMinorVersion()},
                     {QStringLiteral("firmwarePatch"), vehicle->firmwarePatchVersion()}}},
        {QStringLiteral("routeContentHash"), routeContentHash(snapshot.value(QStringLiteral("mission")).toObject())},
        {QStringLiteral("mission"), snapshot.value(QStringLiteral("mission")).toObject().toVariantMap()},
        {QStringLiteral("missionUpload"), request.value(QStringLiteral("missionUpload"))},
        {QStringLiteral("returnSetting"), request.value(QStringLiteral("returnSetting"))},
        {QStringLiteral("monitoringTopics"), request.value(QStringLiteral("monitoringTopics"), QStringList{})},
        {QStringLiteral("home"), snapshot.value(QStringLiteral("home")).toObject().toVariantMap()},
        {QStringLiteral("preflightReport"), preflightReport},
        {QStringLiteral("profile"), request.value(QStringLiteral("profile"))},
        {QStringLiteral("missionReadiness"), readiness},
        {QStringLiteral("createdAtUtc"), now},
        {QStringLiteral("confirmedAtUtc"), request.value(QStringLiteral("confirmedAtUtc"), now)},
        {QStringLiteral("state"), QStringLiteral("awaiting_takeoff")},
        {QStringLiteral("startupState"), QStringLiteral("setting_mode")},
        {QStringLiteral("statusText"), tr("Flight session created; waiting for takeoff confirmation.")},
        {QStringLiteral("outcome"), QStringLiteral("unknown")},
        {QStringLiteral("missionCompletion"), QStringLiteral("unknown")},
        {QStringLiteral("observing"), true},
        {QStringLiteral("telemetryFresh"), false},
        {QStringLiteral("routeReferenceValid"), true},
        {QStringLiteral("hadObservationGap"), false},
        {QStringLiteral("landedStableMs"), _landedStableMs},
        {QStringLiteral("stateFreshnessMs"), _freshnessMs},
        {QStringLiteral("storage"), QStringLiteral("memory_only")},
        {QStringLiteral("events"), QVariantList{}}};
    _bindVehicle(vehicle);
    _history.append(_session);
    if (_history.size() > 50) _history.removeFirst();
    _event(QStringLiteral("created"), tr("Flight observation started before sending flight commands."));
    _timer.start();
    _publish();
    emit sessionStarted(vehicle, _session);
    return flightId;
}

void FlightSessionService::_bindVehicle(Vehicle *vehicle)
{
    _vehicle = vehicle;
    _connections.append(connect(vehicle, &Vehicle::mavlinkMessageReceived, this, &FlightSessionService::_observeTelemetry));
    _connections.append(connect(vehicle->vehicleLinkManager(), &VehicleLinkManager::communicationLostChanged, this, [this](bool lost) {
        _linkLost = lost;
        if (lost) _interrupt(tr("Aircraft communication was lost; the flight outcome is unknown."), true);
    }));
    _connections.append(connect(vehicle->vehicleLinkManager(), &VehicleLinkManager::allLinksRemoved, this, [this] {
        _linkLost = true;
        _interrupt(tr("The aircraft disconnected; landing and mission completion are unconfirmed."), true);
    }));
    _connections.append(connect(vehicle->vehicleLinkManager(), &VehicleLinkManager::primaryLinkChanged, this, [this] {
        if (!_vehicle || !_observing) return;
        const auto link = _vehicle->vehicleLinkManager()->primaryLink().lock();
        _linkLost = !link || !link->isConnected() || _vehicle->vehicleLinkManager()->communicationLost();
        _interrupt(tr("The aircraft link changed; waiting for fresh flight-state telemetry."), true);
    }));
    _connections.append(connect(vehicle->missionManager(), &MissionManager::newMissionItemsAvailable, this, [this](bool) { _checkRoute(); }));
    _connections.append(connect(vehicle->missionManager(), &MissionManager::inProgressChanged, this, [this](bool inProgress) {
        if (!_observing) return;
        if (inProgress) {
            _missionActiveObserved = false;
            _session.insert(QStringLiteral("routeReferenceValid"), false);
            _session.insert(QStringLiteral("missionCompletion"), QStringLiteral("unknown"));
            _session.remove(QStringLiteral("missionCompletedAtUtc"));
            _event(QStringLiteral("mission_sync"), tr("Mission synchronization interrupted route verification."));
            _publish();
        } else _checkRoute();
    }));
    _connections.append(connect(vehicle, &Vehicle::homePositionChanged, this, [this] {
        if (!_observing) return;
        _session.insert(QStringLiteral("homeReferenceChanged"), true);
        _event(QStringLiteral("home_changed"), tr("The Home point changed during flight observation."));
        _publish();
    }));
    _connections.append(connect(vehicle, &Vehicle::vehicleUIDChanged, this, [this] {
        if (!_observing || !_vehicle || !_vehicle->vehicleUID()) return;
        if (_vehicleUid && _vehicleUid != _vehicle->vehicleUID()) {
            _finishUnknown(tr("The aircraft identity changed; observation was ended without confirming the outcome."));
        } else _vehicleUid = _vehicle->vehicleUID();
    }));
    _connections.append(connect(vehicle, &QObject::destroyed, this, [this] {
        _finishUnknown(tr("The aircraft connection object was removed; this session will not be merged with a new connection."));
    }));
}

void FlightSessionService::_detachVehicle()
{
    _timer.stop();
    for (const auto &connection : std::as_const(_connections)) disconnect(connection);
    _connections.clear();
    _vehicle = nullptr;
}

void FlightSessionService::updateStartup(const QString &requestId, const QString &state, const QString &text, bool armCommandSent)
{
    if (requestId.isEmpty() || _session.value(QStringLiteral("requestId")).toString() != requestId) return;
    _session.insert(QStringLiteral("startupState"), state);
    _session.insert(QStringLiteral("startupStatusText"), text);
    _session.insert(QStringLiteral("armCommandSent"), armCommandSent);
    _evaluate();
    _publish();
}

void FlightSessionService::_observeTelemetry(const mavlink_message_t &message)
{
    if (!_observing || !_vehicle || _linkLost || message.sysid != _vehicle->id()
        || message.compid != _vehicle->defaultComponentId()) return;
    const qint64 now = _clock.elapsed();
    _telemetry.record(message, utcNow(), now);
    if (message.msgid == MAVLINK_MSG_ID_HEARTBEAT) {
        mavlink_heartbeat_t heartbeat{};
        mavlink_msg_heartbeat_decode(&message, &heartbeat);
        if (heartbeat.type == MAV_TYPE_GCS) return;
        if (_heartbeatMs >= 0 && now - _heartbeatMs >= _freshnessMs) {
            _interrupt(tr("A gap in flight-state telemetry interrupted the stability interval."));
        }
        _heartbeatMs = now;
        const bool armed = heartbeat.base_mode & MAV_MODE_FLAG_SAFETY_ARMED;
        if (armed != _armed) {
            _event(armed ? QStringLiteral("armed") : QStringLiteral("disarmed"),
                   armed ? tr("Arming was observed in flight-controller telemetry.") : tr("Disarming was observed in flight-controller telemetry."));
            if (!armed) _session.insert(QStringLiteral("disarmedAtUtc"), utcNow());
        }
        _armed = armed;
        _everArmed = _everArmed || armed;
        _session.insert(QStringLiteral("armed"), armed);
        const QString mode = _vehicle->firmwarePlugin()->flightMode(heartbeat.base_mode, heartbeat.custom_mode);
        if (_session.value(QStringLiteral("flightMode")).toString() != mode) {
            _session.insert(QStringLiteral("flightMode"), mode);
            _event(QStringLiteral("mode"), tr("Flight mode observed: %1").arg(mode), {{QStringLiteral("mode"), mode}});
        }
    } else if (message.msgid == MAVLINK_MSG_ID_EXTENDED_SYS_STATE) {
        mavlink_extended_sys_state_t state{};
        mavlink_msg_extended_sys_state_decode(&message, &state);
        if (_landedMs >= 0 && now - _landedMs >= _freshnessMs) {
            _interrupt(tr("A gap in flight-state telemetry interrupted the stability interval."));
        }
        if (_landedState != state.landed_state) {
            _event(QStringLiteral("landed_state"), tr("Flight-controller landed state changed."), {{QStringLiteral("landedState"), state.landed_state}});
        }
        _landedState = state.landed_state;
        _landedMs = now;
        _session.insert(QStringLiteral("landedState"), _landedState);
    } else if (message.msgid == MAVLINK_MSG_ID_MISSION_CURRENT) {
        mavlink_mission_current_t current{};
        mavlink_msg_mission_current_decode(&message, &current);
        if (_session.value(QStringLiteral("currentIndex"), -1).toInt() != current.seq) {
            _session.insert(QStringLiteral("currentIndex"), current.seq);
            _event(QStringLiteral("mission_progress"), tr("Mission item observed: %1").arg(current.seq), {{QStringLiteral("sequence"), current.seq}});
        }
        _checkRoute();
        const int count = _session.value(QStringLiteral("mission")).toMap().value(QStringLiteral("itemCount")).toInt();
        if (current.mission_id && _missionId && current.mission_id != _missionId) {
            const bool should_notify = !_routeChanged;
            _routeChanged = true;
            _session.insert(QStringLiteral("routeReferenceValid"), false);
            _session.insert(QStringLiteral("missionCompletion"), QStringLiteral("unknown"));
            _session.remove(QStringLiteral("missionCompletedAtUtc"));
            if (should_notify)
            {
                _event("route_id_changed", tr("The flight controller reported a different mission identity."));
            }
        }
        if (current.mission_id && !_missionId) _missionId = current.mission_id;
        if (current.mission_id) _session.insert(QStringLiteral("observedMissionId"), current.mission_id);
        // A last index is not completion. Require an ACTIVE -> COMPLETE observation
        // after takeoff, with the frozen route still verified and a matching count.
        const bool fresh = _heartbeatMs >= 0 && _landedMs >= 0 && now - _heartbeatMs < _freshnessMs
            && now - _landedMs < _freshnessMs;
        if (_takeoffMs >= 0 && fresh && !_linkLost && _session.value(QStringLiteral("routeReferenceValid")).toBool()
            && count > 0 && current.total == count && current.seq <= current.total) {
            if (current.mission_state == MISSION_STATE_ACTIVE) _missionActiveObserved = true;
            if (current.mission_state == MISSION_STATE_COMPLETE && _missionActiveObserved
                && _session.value(QStringLiteral("missionCompletion")).toString() != QStringLiteral("confirmed")) {
                _session.insert(QStringLiteral("missionCompletion"), QStringLiteral("confirmed"));
                _session.insert(QStringLiteral("missionCompletedAtUtc"), utcNow());
                _event(QStringLiteral("mission_complete"), tr("The flight controller explicitly reported mission completion."));
            }
        }
    }
    else if (observeMonitoringTelemetry(message))
    {
        _publish();
        return;
    }
    else
    {
        return;
    }
    _evaluate();
    _publish();
}

bool FlightSessionService::observeMonitoringTelemetry(const mavlink_message_t &message)
{
    if (message.msgid == MAVLINK_MSG_ID_BATTERY_STATUS)
    {
        mavlink_battery_status_t value{};
        mavlink_msg_battery_status_decode(&message, &value);
        if (battery_states_.value(value.id, -1) == value.charge_state)
        {
            return false;
        }
        battery_states_.insert(value.id, value.charge_state);
        double millivolts = 0.0;
        bool has_voltage = false;
        bool is_voltage_valid = true;
        for (const quint16 voltage : value.voltages)
        {
            if (voltage != UINT16_MAX)
            {
                has_voltage = true;
                is_voltage_valid = is_voltage_valid && voltage > 0;
                millivolts += voltage;
            }
        }
        for (const quint16 voltage : value.voltages_ext)
        {
            if (voltage > 0)
            {
                has_voltage = true;
                millivolts += voltage;
            }
        }
        const bool has_remaining = value.battery_remaining >= 0 && value.battery_remaining <= 100;
        const bool has_charge_state = value.charge_state > MAV_BATTERY_CHARGE_STATE_UNDEFINED &&
                                      value.charge_state < MAV_BATTERY_CHARGE_STATE_ENUM_END;
        _event("battery_state",
               tr("电池 %1 的飞控电池状态为 %2；未配置自定义电压判断门槛。").arg(value.id).arg(value.charge_state),
               {{"source", "MAVLink.BATTERY_STATUS"},
                {"batteryId", value.id},
                {"chargeState", value.charge_state},
                {"chargeStateAvailable", has_charge_state},
                {"voltage",
                 QVariantMap{{"unit", "V"},
                             {"available", has_voltage && is_voltage_valid},
                             {"value", has_voltage && is_voltage_valid ? QVariant(millivolts / 1000.0) : QVariant()}}},
                {"remaining", QVariantMap{{"unit", "%"},
                                          {"available", has_remaining},
                                          {"value", has_remaining ? QVariant(value.battery_remaining) : QVariant()}}}});
        return true;
    }
    if (message.msgid == MAVLINK_MSG_ID_GPS_RAW_INT)
    {
        mavlink_gps_raw_int_t value{};
        mavlink_msg_gps_raw_int_decode(&message, &value);
        if (gps_fix_ == value.fix_type)
        {
            return false;
        }
        gps_fix_ = value.fix_type;
        const bool has_satellites = value.satellites_visible != UINT8_MAX;
        _event("gps_fix", tr("GPS 定位类型为 %1（GPS_FIX_TYPE）；该数值不能单独证明定位精度。").arg(value.fix_type),
               {{"source", "MAVLink.GPS_RAW_INT"},
                {"fixType", value.fix_type},
                {"fixTypeValid", value.fix_type < GPS_FIX_TYPE_ENUM_END},
                {"satellitesVisible",
                 QVariantMap{{"unit", "1"},
                             {"available", has_satellites},
                             {"value", has_satellites ? QVariant(value.satellites_visible) : QVariant()}}}});
        return true;
    }
    if (message.msgid == MAVLINK_MSG_ID_STATUSTEXT)
    {
        mavlink_statustext_t value{};
        mavlink_msg_statustext_decode(&message, &value);
        if (value.severity > MAV_SEVERITY_WARNING)
        {
            return false;
        }
        const QByteArray bytes(value.text, sizeof(value.text));
        const QString text = QString::fromUtf8(bytes.split('\0').first());
        if (text.trimmed().isEmpty())
        {
            return false;
        }
        _event("flight_alert", text,
               {{"source", "MAVLink.STATUSTEXT"},
                {"severity", value.severity},
                {"messageId", value.id},
                {"chunkSequence", value.chunk_seq},
                {"isFragment", value.id != 0}});
        return true;
    }
    if (message.msgid == MAVLINK_MSG_ID_MISSION_ITEM_REACHED)
    {
        mavlink_mission_item_reached_t value{};
        mavlink_msg_mission_item_reached_decode(&message, &value);
        _event("mission_item_reached", tr("飞控报告已到达任务项 %1；这不等于整条航线已完成。").arg(value.seq),
               {{"source", "MAVLink.MISSION_ITEM_REACHED"}, {"sequence", value.seq}});
        return true;
    }
    return false;
}

void FlightSessionService::_checkRoute()
{
    if (!_observing || !_vehicle || _vehicle->missionManager()->inProgress()) return;
    const QJsonObject mission = AIDiagnosticContextBuilder::buildPreflightSnapshot(_vehicle).value(QStringLiteral("mission")).toObject();
    if (!mission.value(QStringLiteral("available")).toBool()) {
        _missionActiveObserved = false;
        _session.insert(QStringLiteral("routeReferenceValid"), false);
        _session.insert(QStringLiteral("missionCompletion"), QStringLiteral("unknown"));
        _session.remove(QStringLiteral("missionCompletedAtUtc"));
    } else if (routeContentHash(mission) != _session.value(QStringLiteral("routeContentHash")).toString()) {
        const bool should_notify = !_routeChanged;
        _routeChanged = true;
        _session.insert(QStringLiteral("routeReferenceValid"), false);
        _session.insert(QStringLiteral("missionCompletion"), QStringLiteral("unknown"));
        _session.remove(QStringLiteral("missionCompletedAtUtc"));
        if (should_notify)
        {
            _event("route_changed",
                   tr("The mission content changed; the initial route is no longer a verified reference."));
        }
    } else _session.insert(QStringLiteral("routeReferenceValid"), !_routeChanged);
    _publish();
}

void FlightSessionService::_evaluate()
{
    if (!_observing) return;
    const qint64 now = _clock.elapsed();
    const bool validLandedState = _landedState >= MAV_LANDED_STATE_ON_GROUND && _landedState <= MAV_LANDED_STATE_LANDING;
    const bool fresh = !_linkLost && _heartbeatMs >= 0 && _landedMs >= 0
        && now - _heartbeatMs < _freshnessMs && now - _landedMs < _freshnessMs && validLandedState;
    _session.insert(QStringLiteral("telemetryFresh"), fresh);
    if (!fresh) {
        _endCandidateMs = _onGroundMs = -1;
        if (_linkLost || now >= _freshnessMs) _interrupt(tr("Flight-state telemetry is unavailable or stale; landing and completion cannot be inferred."));
        _publish();
        return;
    }
    const bool inAir = _landedState == MAV_LANDED_STATE_IN_AIR || _landedState == MAV_LANDED_STATE_TAKEOFF
        || _landedState == MAV_LANDED_STATE_LANDING;
    if (inAir && !_armed) {
        _interrupt(tr("The flight controller reports airborne and disarmed states; waiting for consistent observations."));
        return;
    }
    if (_session.value(QStringLiteral("state")).toString() == QStringLiteral("observation_interrupted")) {
        _event(QStringLiteral("observation_resumed"), tr("Fresh flight-state observations resumed for the same aircraft connection."));
    }
    if (inAir) {
        _onGroundMs = _endCandidateMs = -1;
        _session.remove(QStringLiteral("landedObservedAtUtc"));
        if (_takeoffMs < 0) {
            _takeoffMs = now;
            _session.insert(QStringLiteral("takeoffConfirmedAtUtc"), utcNow());
            _session.insert(QStringLiteral("takeoffConfirmed"), true);
            _event(QStringLiteral("takeoff"), tr("Airborne and armed states confirmed takeoff."));
        }
        _setState(_landedState == MAV_LANDED_STATE_LANDING ? QStringLiteral("landing") : QStringLiteral("airborne"),
                  _landedState == MAV_LANDED_STATE_LANDING ? tr("Landing was observed; waiting for on-ground and disarmed confirmation.")
                                                         : tr("The aircraft is airborne; flight-state observation continues."));
    } else {
        if (_takeoffMs >= 0 && _onGroundMs < 0) {
            _onGroundMs = now;
            _session.insert(QStringLiteral("landedObservedAtUtc"), utcNow());
            _event(QStringLiteral("on_ground"), tr("On-ground state was observed; waiting for stable disarming."));
        }
        const bool startupFinished = !starting(_session.value(QStringLiteral("startupState")).toString());
        if (!_armed && (_takeoffMs >= 0 || startupFinished)) {
            if (_endCandidateMs < 0) _endCandidateMs = now;
            if (now - _endCandidateMs >= _landedStableMs) {
                _observing = false;
                _telemetry.stop(now);
                _timer.stop();
                _session.insert(QStringLiteral("observing"), false);
                _session.insert(QStringLiteral("observationEndedAtUtc"), utcNow());
                _session.insert(QStringLiteral("observationDurationMs"), now);
                if (_takeoffMs >= 0) {
                    _session.insert(QStringLiteral("endedAtUtc"), utcNow());
                    _session.insert(QStringLiteral("observedFlightSpanMs"), _onGroundMs - _takeoffMs);
                    if (!_session.value(QStringLiteral("hadObservationGap")).toBool()) {
                        _session.insert(QStringLiteral("flightDurationMs"), _onGroundMs - _takeoffMs);
                    }
                    const bool completed = _session.value(QStringLiteral("missionCompletion")).toString() == QStringLiteral("confirmed");
                    _session.insert(QStringLiteral("outcome"), completed ? QStringLiteral("landed_completed") : QStringLiteral("landed_completion_unknown"));
                    _setState(QStringLiteral("ended"), completed ? tr("Landed and disarmed; mission completion was confirmed.")
                                                                : tr("Landed and disarmed; mission completion remains unconfirmed."));
                } else {
                    const bool unknown = _everArmed || _session.value(QStringLiteral("armCommandSent")).toBool()
                        || _session.value(QStringLiteral("hadObservationGap")).toBool();
                    _session.insert(QStringLiteral("outcome"), unknown ? QStringLiteral("takeoff_unconfirmed") : QStringLiteral("not_flown"));
                    _setState(unknown ? QStringLiteral("start_unconfirmed") : QStringLiteral("not_flown"),
                              unknown ? tr("On-ground and disarmed states were observed, but takeoff was never confirmed.")
                                      : tr("Mission start ended before takeoff; on-ground and disarmed states were confirmed."));
                }
                _event(QStringLiteral("observation_ended"), _session.value(QStringLiteral("statusText")).toString());
                _saveRecording();
                if (_takeoffMs >= 0) emit flightLanded(_vehicle, _session);
            } else _setState(_takeoffMs >= 0 ? QStringLiteral("landing") : QStringLiteral("awaiting_takeoff"),
                             tr("On-ground and disarmed states observed; waiting for the stability interval."));
        } else {
            _endCandidateMs = -1;
            _setState(_takeoffMs >= 0 ? QStringLiteral("landing") : QStringLiteral("awaiting_takeoff"),
                      _takeoffMs >= 0 ? tr("On-ground state observed; waiting for disarming.") : tr("Waiting for takeoff telemetry."));
        }
    }
    _publish();
}

void FlightSessionService::_interrupt(const QString &reason, bool resetTelemetry)
{
    if (!_observing) return;
    _endCandidateMs = _onGroundMs = -1;
    _missionActiveObserved = false;
    if (resetTelemetry) _heartbeatMs = _landedMs = -1;
    _session.insert(QStringLiteral("hadObservationGap"), true);
    _session.insert(QStringLiteral("telemetryFresh"), false);
    if (_session.value(QStringLiteral("state")).toString() != QStringLiteral("observation_interrupted")) {
        _event(QStringLiteral("observation_interrupted"), reason);
    }
    _setState(QStringLiteral("observation_interrupted"), reason);
    _publish();
}

void FlightSessionService::_finishUnknown(const QString &reason)
{
    if (!_observing) return;
    _interrupt(reason, true);
    _observing = false;
    _telemetry.stop(_clock.elapsed());
    _session.insert(QStringLiteral("observing"), false);
    _session.insert(QStringLiteral("outcome"), QStringLiteral("unknown"));
    _session.insert(QStringLiteral("observationEndedAtUtc"), utcNow());
    _session.insert(QStringLiteral("observationDurationMs"), _clock.elapsed());
    _event(QStringLiteral("observation_ended"), reason);
    _detachVehicle();
    _saveRecording();
    _publish();
}

void FlightSessionService::endObservation(const QString &flightId)
{
    if (!_observing || flightId.isEmpty() || flightId != _session.value(QStringLiteral("flightId")).toString()
        || starting(_session.value(QStringLiteral("startupState")).toString())) return;
    _finishUnknown(tr("Observation was ended by the user. This does not stop or control the aircraft; the flight outcome remains unknown."));
}

void FlightSessionService::retrySave(const QString &flightId)
{
    if (!_observing && !flightId.isEmpty() && flightId == _session.value(QStringLiteral("flightId")).toString()
        && _session.value(QStringLiteral("storage")).toString() == QStringLiteral("error")) _saveRecording();
}

void FlightSessionService::_saveRecording()
{
    if (_observing || _session.isEmpty()) return;
    const QString storage = _session.value(QStringLiteral("storage")).toString();
    if (storage == QStringLiteral("saving") || storage == QStringLiteral("saved")) return;
    const QString flightId = _session.value(QStringLiteral("flightId")).toString();
    QString directory = _storageDirectory;
    if (directory.isEmpty()) {
        const QString root = SettingsManager::instance()->appSettings()->savePath()->rawValue().toString();
        if (!root.isEmpty()) directory = QDir(root).filePath(QStringLiteral("FlightRecords"));
    }
    const QString path = directory.isEmpty() ? QString() : QDir(directory).absoluteFilePath(flightId + QStringLiteral(".json"));
    // Freeze everything before notifications: a listener may begin the next flight.
    _session.insert(QStringLiteral("telemetry"), _telemetry.summary(_clock.elapsed()).toVariantMap());
    const QJsonObject record{{QStringLiteral("schemaVersion"), 1}, {QStringLiteral("format"), QStringLiteral("qgc-flight-record")},
        {QStringLiteral("flightId"), flightId},
        {QStringLiteral("timeSemantics"), QStringLiteral("UTC and offsets are QGC receive times; sourceTime is preserved separately, without assuming clock alignment.")},
        {QStringLiteral("validitySemantics"), QStringLiteral("Field validity checks protocol values and numeric format, not flight health or positioning quality. Raw arrays preserve protocol sentinels.")},
        {QStringLiteral("session"), QJsonObject::fromVariantMap(_session)}, {QStringLiteral("samples"), _telemetry.samples()}};
    auto *watcher = new QFutureWatcher<QVariantMap>(this);
    connect(watcher, &QFutureWatcher<QVariantMap>::finished, this, [this, watcher, flightId] {
        const QVariantMap result = watcher->result();
        watcher->deleteLater();
        _updateStorage(flightId, result);
        if (result.value(QStringLiteral("storage")).toString() == QStringLiteral("saved")) {
            emit recordingSaved(flightId, result.value(QStringLiteral("recordPath")).toString());
        }
    });
    _updateStorage(flightId, {{QStringLiteral("storage"), QStringLiteral("saving")},
                              {QStringLiteral("recordPath"), path}, {QStringLiteral("saveError"), QString()}});
    watcher->setFuture(QtConcurrent::run(&_saveThreadPool, [path, record] { return writeRecording(path, record); }));
}

void FlightSessionService::_updateStorage(const QString &flightId, const QVariantMap &result)
{
    const auto merge = [&result](QVariantMap &session) {
        for (auto it = result.cbegin(); it != result.cend(); ++it) session.insert(it.key(), it.value());
    };
    for (int index = 0; index < _history.size(); ++index) {
        QVariantMap entry = _history.at(index).toMap();
        if (entry.value(QStringLiteral("flightId")).toString() == flightId) {
            merge(entry);
            _history[index] = entry;
            break;
        }
    }
    if (_session.value(QStringLiteral("flightId")).toString() == flightId) {
        merge(_session);
        _publish();
    } else emit sessionChanged(); // Completion of an older save must not alter the active flight.
    emit reportChanged();
}

void FlightSessionService::_setState(const QString &state, const QString &text)
{
    _session.insert(QStringLiteral("state"), state);
    _session.insert(QStringLiteral("statusText"), text);
}

void FlightSessionService::_event(const QString &type, const QString &text, const QVariantMap &data)
{
    QVariantList events = _session.value(QStringLiteral("events")).toList();
    QString source = data.value("source", "QGC.FlightSessionService").toString();
    if (type == "mode" || type == "armed" || type == "disarmed")
    {
        source = "MAVLink.HEARTBEAT";
    }
    else if (type == "mission_progress" || type == "mission_complete")
    {
        source = "MAVLink.MISSION_CURRENT";
    }
    else if (type == "landed_state")
    {
        source = "MAVLink.EXTENDED_SYS_STATE";
    }
    const QVariantMap event{{"eventId", QUuid::createUuid().toString(QUuid::WithoutBraces)},
                            {"type", type},
                            {"text", text},
                            {"source", source},
                            {"atUtc", utcNow()},
                            {"offsetMs", _clock.elapsed()},
                            {"data", data}};
    if (events.size() >= 1000)
    {
        _session.insert(QStringLiteral("eventsTruncated"), true);
    }
    else
    {
        events.append(event);
        _session.insert(QStringLiteral("events"), events);
    }
    // Direct subscribers must see the same message's freshness and route validity, not the prior publication.
    _session.insert("telemetry", _telemetry.summary(_clock.elapsed()).toVariantMap());
    emit eventObserved(_session.value("flightId").toString(), event);
}

void FlightSessionService::setFollowup(const QString &flightId, const QVariantMap &followup)
{
    if (!flightId.isEmpty() && flightId == _session.value("flightId").toString() &&
        followup.value("flightId").toString() == flightId &&
        _session.value("storage").toString() == QStringLiteral("memory_only"))
    {
        // The owning follow-up service notifies its own UI. Do not reenter the session lifecycle here.
        _session.insert("followup", followup);
    }
}

void FlightSessionService::_publish()
{
    if (!_session.isEmpty()) _session.insert(QStringLiteral("telemetry"), _telemetry.summary(_clock.elapsed()).toVariantMap());
    if (_session == _lastPublished) return;
    _lastPublished = _session;
    if (!_history.isEmpty()) _history.last() = _session;
    emit sessionChanged();
}
