"""Numerical evidence exported from ULog; no model inference or aircraft control."""

from __future__ import annotations

import math
from pathlib import Path

import numpy as np


SCHEMA_VERSION = 1
RULES = {"version": "mvp-1", "gpsMinFix": 3, "gpsMaxEphM": 5.0,
         "gpsMinDurationS": 2.0, "attitudeMaxErrorDeg": 10.0,
         "attitudeMinDurationS": 1.0, "maxSampleGapS": 1.0}


def dataset(ulog, name, instance=0):
    try:
        return ulog.get_dataset(name, instance).data
    except (KeyError, IndexError, ValueError):
        return {}


def finite_number(value):
    try:
        result = float(value)
        return result if math.isfinite(result) else None
    except (TypeError, ValueError, OverflowError):
        return None


def scalar(value):
    if isinstance(value, (str, bool, int)):
        return value
    if isinstance(value, np.integer):
        return int(value)
    return finite_number(value)


def stats(times, values, unit, source, max_gap_s=1.0):
    times, values = np.asarray(times, dtype=float), np.asarray(values, dtype=float)
    good = np.isfinite(values) & np.isfinite(times)
    t, v = times[good], values[good]
    if len(v) == 0:
        return {"available": False, "unit": unit, "source": source, "sampleCount": 0}
    peak = int(np.argmax(np.abs(v)))
    gaps = np.diff(t)
    return {"available": True, "unit": unit, "source": source, "sampleCount": len(v),
            "min": float(v.min()), "max": float(v.max()), "mean": float(v.mean()),
            "rms": float(np.sqrt(np.mean(v ** 2))), "p95Abs": float(np.percentile(np.abs(v), 95)),
            "maxAbs": float(abs(v[peak])), "peakTimeS": float(t[peak]),
            "first": float(v[0]), "last": float(v[-1]),
            "startTimeS": float(t[0]), "endTimeS": float(t[-1]),
            "gapCount": int(np.sum(gaps > max_gap_s)),
            "largestGapS": float(gaps.max()) if len(gaps) else 0.0}


def exceedances(times, values, predicate, min_duration_s, source, rule, threshold, max_gap_s=1.0):
    """Count only contiguous observations; never extend the last sample into a gap."""
    events = []
    start = None
    for i in range(len(times) + 1):
        matches = i < len(times) and np.isfinite(values[i]) and bool(predicate(values[i]))
        adjacent = i > 0 and 0 < times[i] - times[i - 1] <= max_gap_s if i < len(times) else False
        if start is not None and (not matches or not adjacent):
            end = i - 1
            duration = float(times[end] - times[start])
            if duration >= min_duration_s:
                events.append({"type": "threshold_exceedance", "rule": rule,
                               "startTimeS": float(times[start]), "endTimeS": float(times[end]),
                               "durationS": duration, "threshold": threshold,
                               "min": float(np.min(values[start:end + 1])),
                               "max": float(np.max(values[start:end + 1])), "source": source,
                               "interpretation": "超过本版本的参考门槛；单独这一项不构成故障结论。"})
            start = None
        if matches and start is None:
            start = i
    return events


def _time(data, start_us):
    return (np.asarray(data.get("timestamp", []), dtype=float) - start_us) / 1e6


def _align(reference_t, reference_v, times, max_age_s=0.5):
    """Previous value only, bounded in age; no extrapolation across telemetry gaps."""
    result = np.full(len(times), np.nan)
    if not len(reference_t):
        return result
    indices = np.searchsorted(reference_t, times, side="right") - 1
    valid = indices >= 0
    safe = np.maximum(indices, 0)
    valid &= times - reference_t[safe] <= max_age_s
    result[valid] = np.asarray(reference_v)[safe[valid]]
    return result


def _flight_mask(ulog, times, start_us):
    land = dataset(ulog, "vehicle_land_detected")
    if "landed" not in land:
        return np.ones(len(times), dtype=bool), "entire_log_airborne_state_unavailable"
    landed = _align(_time(land, start_us), land["landed"], times, RULES["maxSampleGapS"])
    return np.isfinite(landed) & (landed == 0), "observed_airborne_samples"


def _attitude_angles(data):
    if not all(f"q[{i}]" in data for i in range(4)):
        return None
    w, x, y, z = (np.asarray(data[f"q[{i}]"], dtype=float) for i in range(4))
    norm = np.sqrt(w*w + x*x + y*y + z*z)
    valid = np.isfinite(norm) & (abs(norm - 1) < 0.1)
    norm = np.where(valid, norm, np.nan)
    w, x, y, z = (v / norm for v in (w, x, y, z))
    return np.column_stack((np.arctan2(2*(w*x+y*z), 1-2*(x*x+y*y)),
                            np.arcsin(np.clip(2*(w*y-z*x), -1, 1)),
                            np.arctan2(2*(w*z+x*y), 1-2*(y*y+z*z))))


def _attitude(ulog, start_us, events, plot_data):
    actual = dataset(ulog, "vehicle_attitude")
    desired = dataset(ulog, "vehicle_attitude_setpoint")
    angles = _attitude_angles(actual)
    if angles is None or not desired:
        return {"available": False, "reason": "缺少姿态实际值或姿态目标值。"}
    target_angles = None
    if all(f"q_d[{i}]" in desired for i in range(4)):
        target_angles = _attitude_angles({f"q[{i}]": desired[f"q_d[{i}]"] for i in range(4)})
    elif all(f"{axis}_d" in desired for axis in ("roll", "pitch", "yaw")):
        target_angles = np.column_stack([desired[f"{axis}_d"] for axis in ("roll", "pitch", "yaw")])
    if target_angles is None:
        return {"available": False, "reason": "姿态目标字段不受支持。"}
    t, sp_t = _time(actual, start_us), _time(desired, start_us)
    mask, scope = _flight_mask(ulog, t, start_us)
    result = {"available": True, "scope": scope, "alignment": "previous_setpoint_max_age_0.5s"}
    for i, axis in enumerate(("roll", "pitch", "yaw")):
        target = _align(sp_t, target_angles[:, i], t)
        error = np.rad2deg((angles[:, i] - target + np.pi) % (2*np.pi) - np.pi)
        error[~mask] = np.nan
        source = f"vehicle_attitude.q - vehicle_attitude_setpoint.{axis} (wrapped)"
        result[axis] = stats(t, error, "deg", source)
        if scope == "observed_airborne_samples":
            events.extend(exceedances(t, error, lambda v: abs(v) > RULES["attitudeMaxErrorDeg"],
                                      RULES["attitudeMinDurationS"], source, f"{axis}_tracking_error",
                                      {"absErrorDeg": RULES["attitudeMaxErrorDeg"],
                                       "minDurationS": RULES["attitudeMinDurationS"]}))
        if axis == "roll":
            plot_data["roll"] = (t, np.rad2deg(angles[:, i]), np.rad2deg(target))
    result["interpretation"] = "姿态角跟踪误差；yaw 误差不等于飞行方向与航线的夹角。"
    return result


def _position(ulog, start_us):
    data = dataset(ulog, "vehicle_global_position")
    if not all(field in data for field in ("timestamp", "lat", "lon")):
        return np.array([]), np.empty((0, 2))
    t = _time(data, start_us)
    lat_lon = np.column_stack((data["lat"], data["lon"])).astype(float)
    valid = np.all(np.isfinite(lat_lon), axis=1) & (abs(lat_lon[:, 0]) <= 90) & (abs(lat_lon[:, 1]) <= 180)
    if "lat_lon_valid" in data:
        valid &= np.asarray(data["lat_lon_valid"], dtype=bool)
    if "dead_reckoning" in data:
        valid &= ~np.asarray(data["dead_reckoning"], dtype=bool)
    airborne, _ = _flight_mask(ulog, t, start_us)
    valid &= airborne
    return t[valid], lat_lon[valid]


def _planned_route(session):
    if session.get("routeReferenceValid") is not True:
        return [], "QGC 未确认保存的航线在本次飞行期间保持有效。"
    points = []
    home = session.get("home", {}).get("coordinate", {}).get("rawValue", {})
    for item in session.get("mission", {}).get("items", []):
        command = item.get("command")
        if command == 20:  # MAV_CMD_NAV_RETURN_TO_LAUNCH
            coordinate = home
        elif command in (16, 21, 22):
            coordinate = item.get("coordinate", {})
            if item.get("frame") not in (0, 3, 5, 6, 10, 11):
                return [], "首版仅支持全球坐标航点。"
        elif command in (178,):  # speed setting has no geometric segment
            continue
        else:
            return [], "航线含首版尚未支持的指令；不推算其飞行路径。"
        lat, lon = finite_number(coordinate.get("latitude")), finite_number(coordinate.get("longitude"))
        if lat is None or lon is None or abs(lat) > 90 or abs(lon) > 180:
            return [], "航线坐标或返航点不完整。"
        if lat == 0 and lon == 0 and command in (21, 22):
            return [], "起降指令使用当前位置，缺少可验证的对应位置。"
        if not points or [lat, lon] != points[-1]:
            points.append([lat, lon])
    return (points, "") if len(points) >= 2 else ([], "至少需要两个有效计划航点。")


def _route(ulog, session, start_us, plot_data):
    points, reason = _planned_route(session)
    t, actual = _position(ulog, start_us)
    if reason or len(actual) == 0:
        return {"available": False, "reason": reason or "缺少有效的全球位置记录。"}
    plan = np.array(points)
    origin = plan[0]
    scale = np.array([111195.08, 111195.08 * math.cos(math.radians(origin[0]))])
    plan_xy, actual_xy = (plan-origin)*scale, (actual-origin)*scale
    if abs(origin[0]) > 85 or max(np.max(np.abs(plan_xy)), np.max(np.abs(actual_xy))) > 20000:
        return {"available": False, "reason": "超出首版本地平面近似的 20 km 范围。"}
    nearest = np.full(len(actual), np.inf)
    for a, b in zip(plan_xy[:-1], plan_xy[1:]):
        segment = b-a
        fraction = np.clip(np.sum((actual_xy-a)*segment, axis=1) / np.dot(segment, segment), 0, 1)
        distance = np.linalg.norm(actual_xy-(a+fraction[:, None]*segment), axis=1)
        nearest = np.minimum(nearest, distance)
    plot_data["route"] = (plan_xy, actual_xy)
    return {"available": True, "nearestPlannedSegmentDistance": stats(t, nearest, "m", "vehicle_global_position + QGC frozen mission"),
            "method": "distance_to_nearest_segment_of_frozen_plan_2d_local_plane",
            "plannedPointCount": len(plan), "actualPointCount": len(actual),
            "scope": _flight_mask(ulog, t, start_us)[1],
            "limitations": "二维几何对比，未匹配当前执行航段，交叉航线可能低估偏离；不用于调参评分或故障判定。",
            "courseDeviation": {"available": False, "reason": "尚未实现当前航段与飞行方向的可靠匹配。"}}


def build_analysis(ulog, session=None, decoded_events=(), event_decode_error=""):
    session = session or {}
    start_us = int(ulog.start_timestamp)
    events, missing, plots = [], [], {}
    result = {"schemaVersion": SCHEMA_VERSION, "format": "qgc-ulog-analysis", "flightId": session.get("flightId", ""),
              "timeReference": "seconds_since_log_start", "rules": RULES.copy(),
              "summary": {"logDurationS": max(0, (int(ulog.last_timestamp)-start_us)/1e6),
                          "vehicleUuid": str(ulog.msg_info_dict.get("sys_uuid", "")),
                          "hardware": str(ulog.msg_info_dict.get("ver_hw", "")),
                          "firmwareGit": str(ulog.msg_info_dict.get("ver_sw", "")),
                          "firstAirborneObservedTimeS": None, "landingObservedTimeS": None, "airborneDurationS": None},
              "metrics": {}, "events": events}
    land = dataset(ulog, "vehicle_land_detected")
    if "landed" in land:
        lt = _time(land, start_us)
        airborne = np.asarray(land["landed"]) == 0
        if airborne.any():
            result["summary"]["firstAirborneObservedTimeS"] = float(lt[np.flatnonzero(airborne)[0]])
            after = np.flatnonzero(~airborne & (lt > lt[np.flatnonzero(airborne)[-1]]))
            if len(after):
                result["summary"]["landingObservedTimeS"] = float(lt[after[0]])
            intervals = np.diff(lt)
            valid = (intervals > 0) & (intervals <= RULES["maxSampleGapS"])
            result["summary"]["airborneDurationS"] = float(intervals[valid & airborne[:-1]].sum())
    else:
        missing.append("vehicle_land_detected.landed")
    batteries = []
    for topic in ulog.data_list:
        if topic.name != "battery_status":
            continue
        data, entry = topic.data, {"instance": int(topic.multi_id)}
        t = _time(data, start_us)
        mask, scope = _flight_mask(ulog, t, start_us)
        entry["scope"] = scope
        for field, unit in (("voltage_v", "V"), ("current_a", "A"), ("remaining", "fraction"), ("temperature", "degC")):
            if field not in data:
                continue
            values = np.asarray(data[field], dtype=float).copy()
            values[~mask] = np.nan
            if field == "voltage_v":
                values[values <= 0] = np.nan
                plots.setdefault("battery", (t, values))
            if field == "remaining":
                values[(values < 0) | (values > 1)] = np.nan
            entry[field] = stats(t, values, unit, f"battery_status[{topic.multi_id}].{field}")
        if "warning" in data:
            entry["warning"] = stats(t[mask], np.asarray(data["warning"])[mask], "enum", f"battery_status[{topic.multi_id}].warning")
        batteries.append(entry)
        if not entry.get("voltage_v", {}).get("available", False):
            missing.append(f"battery_status[{topic.multi_id}].valid_airborne_voltage")
    if not batteries:
        missing.append("battery_status")
    result["metrics"]["batteries"] = batteries

    gps_name = "vehicle_gnss" if dataset(ulog, "vehicle_gnss") else "vehicle_gps_position"
    gps = dataset(ulog, gps_name)
    prefix = "receiver." if gps_name == "vehicle_gnss" else ""
    gps_result = {"available": bool(gps), "source": gps_name}
    if gps:
        t = _time(gps, start_us)
        mask, scope = _flight_mask(ulog, t, start_us)
        gps_result["scope"] = scope
        for field, unit in (("fix_type", "enum"), ("satellites_used", "count"), ("eph", "m"), ("epv", "m")):
            key = prefix+field
            if key not in gps:
                missing.append(f"{gps_name}.{key}")
                continue
            v = np.asarray(gps[key], dtype=float).copy()
            v[~mask] = np.nan
            v[v < 0] = np.nan
            gps_result[field] = stats(t, v, unit, f"{gps_name}.{key}")
            if scope == "observed_airborne_samples" and field in ("fix_type", "eph"):
                limit = RULES["gpsMinFix"] if field == "fix_type" else RULES["gpsMaxEphM"]
                events.extend(exceedances(t, v, lambda value, f=field, l=limit: value < l if f == "fix_type" else value > l,
                                          RULES["gpsMinDurationS"], f"{gps_name}.{key}", f"gps_{field}",
                                          {"value": limit, "unit": unit, "minDurationS": RULES["gpsMinDurationS"]}))
    else:
        missing.append("vehicle_gnss / vehicle_gps_position")
    result["metrics"]["gps"] = gps_result
    result["metrics"]["attitudeTracking"] = _attitude(ulog, start_us, events, plots)
    result["metrics"]["routeComparison"] = _route(ulog, session, start_us, plots)
    for metric in ("attitudeTracking", "routeComparison"):
        if not result["metrics"][metric]["available"]:
            missing.append(metric)
    if result["metrics"]["attitudeTracking"].get("available"):
        if not any(result["metrics"]["attitudeTracking"].get(axis, {}).get("available") for axis in ("roll", "pitch", "yaw")):
            missing.append("attitudeTracking.valid_aligned_samples")

    messages = [(m.timestamp, m.log_level_str(), m.message) for m in ulog.logged_messages
                if not m.message.endswith("\t")]
    messages += list(decoded_events)
    messages = sorted(set(messages), key=lambda m: m[0])
    warnings = [m for m in messages if m[1].upper() in ("EMERGENCY", "ALERT", "CRITICAL", "ERROR", "WARNING", "WARN")]
    chosen = sorted(set(warnings[-150:] + messages[-50:]), key=lambda m: m[0])
    result["messages"] = {"totalCount": len(messages), "warningOrErrorCount": len(warnings),
                          "omittedCount": len(messages)-len(chosen),
                          "items": [{"timeS": (int(t)-start_us)/1e6, "level": level, "text": text}
                                    for t, level, text in chosen]}
    initial = {key: scalar(value) for key, value in sorted(ulog.initial_parameters.items())}
    relevant = {key: value for key, value in initial.items()
                if key.startswith(("BAT", "COM_", "EKF2_", "GPS_", "MPC_", "MC_", "NAV_", "RTL_", "SYS_"))}
    changes = [{"timeS": (int(t)-start_us)/1e6, "name": name, "value": scalar(value)}
               for t, name, value in ulog.changed_parameters]
    result["parameters"] = {"initialCount": len(initial), "initialValues": initial, "relevantValues": relevant,
                            "changes": changes, "defaultComparison": "not_evaluated"}
    drops = [{"timeS": (int(d.timestamp)-start_us)/1e6, "durationMs": int(d.duration)} for d in ulog.dropouts]
    result["dataQuality"] = {"missingItems": missing, "dropouts": drops,
                             "eventDecodeError": event_decode_error,
                             "state": "partial" if missing or drops or event_decode_error else "available",
                             "interpretation": "未触发门槛或未记录告警，不等于飞机无故障；缺少数据的项目不判定为通过。"}
    return result, plots


def render_charts(plot_data, output_directory):
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    charts = []
    for name, values in plot_data.items():
        fig, ax = plt.subplots(figsize=(10, 4), dpi=120)
        if name == "route":
            planned, actual = values
            ax.plot(planned[:, 1], planned[:, 0], "--o", label="QGC planned route")
            # Bounded drawing; all samples were retained for numerical metrics.
            stride = max(1, len(actual)//10000)
            ax.plot(actual[::stride, 1], actual[::stride, 0], label="Estimated position")
            ax.set(xlabel="East [m]", ylabel="North [m]", title="Planned and estimated path (2D)")
            ax.axis("equal")
        else:
            t = values[0]
            stride = max(1, len(t)//10000)
            for series, label in zip(values[1:], ("Actual", "Setpoint")):
                ax.plot(t[::stride], series[::stride], label=label)
            ax.set(xlabel="Seconds since log start", ylabel="V" if name == "battery" else "deg", title=name.capitalize())
        ax.grid(True, alpha=0.25)
        ax.legend()
        fig.tight_layout()
        file_name = f"{name}.png"
        fig.savefig(Path(output_directory)/file_name)
        plt.close(fig)
        charts.append({"name": name, "file": file_name, "role": "auxiliary_same_log_data"})
    return charts
