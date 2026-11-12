/**
 * @file MissionReturnSettings.cc
 * @brief Explain actual PX4 return settings and validate only the supported return-height parameter.
 * @author Codex
 * @date 2026-11-12
 * @ingroup MissionManager
 */
#include "MissionReturnSettings.h"

#include <QtCore/QJsonDocument>
#include <algorithm>
#include <cmath>
#include <limits>

#include "Fact.h"
#include "ParameterManager.h"
#include "Vehicle.h"
#include "VehicleLinkManager.h"

namespace
{
// Match the ordinary draft domain. These input bounds do not assess route safety.
constexpr double MIN_RETURN_ALTITUDE_M = 1.0;
constexpr double MAX_RETURN_ALTITUDE_M = 500.0;
constexpr double FLOAT_ROUNDTRIP_ULPS = 4.0;

QVariantMap parameterSnapshot(Fact *fact)
{
    if (!fact)
    {
        return {{"available", false}};
    }
    bool is_numeric = false;
    const double value = fact->rawValue().toDouble(&is_numeric);
    if (!is_numeric || !std::isfinite(value))
    {
        return {{"available", false}, {"reason", QObject::tr("参数值不是有限数值。")}};
    }
    QVariantMap result{{"available", true},
                       {"value", value},
                       {"unit", fact->rawUnits()},
                       {"type", static_cast<int>(fact->type())},
                       {"description", fact->shortDescription()},
                       {"details", fact->longDescription()},
                       {"readOnly", fact->readOnly()},
                       {"rebootRequired", fact->vehicleRebootRequired()},
                       {"enumLabels", fact->enumStrings()},
                       {"enumValues", fact->enumValues()}};
    if (!fact->minIsDefaultForType())
    {
        result.insert("minimum", fact->rawMin());
    }
    if (!fact->maxIsDefaultForType())
    {
        result.insert("maximum", fact->rawMax());
    }
    return result;
}
}  // namespace

QStringList MissionReturnSettings::parameterNames()
{
    return {"RTL_RETURN_ALT", "RTL_TYPE", "RTL_CONE_ANG", "RTL_MIN_DIST", "RTL_DESCEND_ALT", "RTL_LAND_DELAY"};
}

bool MissionReturnSettings::equivalent(double left, double right)
{
    const double tolerance =
        FLOAT_ROUNDTRIP_ULPS * std::numeric_limits<float>::epsilon() * std::max({1.0, std::abs(left), std::abs(right)});
    return std::isfinite(left) && std::isfinite(right) && std::abs(left - right) <= tolerance;
}

QVariantMap MissionReturnSettings::snapshot(Vehicle *vehicle)
{
    const bool is_supported = vehicle && vehicle->px4Firmware() && vehicle->multiRotor();
    ParameterManager *manager = vehicle ? vehicle->parameterManager() : nullptr;
    QVariantMap parameters;
    QStringList unknowns;
    QStringList lines;
    for (const QString &name : parameterNames())
    {
        Fact *fact = is_supported && manager && manager->parameterExists(ParameterManager::defaultComponentId, name)
                         ? manager->getParameter(ParameterManager::defaultComponentId, name)
                         : nullptr;
        const QVariantMap parameter = parameterSnapshot(fact);
        parameters.insert(name, parameter);
        if (!parameter.value("available").toBool())
        {
            unknowns.append(name);
            lines.append(QObject::tr("%1：未知（未收到有效参数）。").arg(name));
            continue;
        }
        QString text = QString::number(parameter.value("value").toDouble(), 'g', 8);
        if (fact && !fact->enumStrings().isEmpty())
        {
            const int index = fact->enumValues().indexOf(fact->rawValue());
            if (index >= 0 && index < fact->enumStrings().size())
            {
                text += " / " + fact->enumStrings().at(index);
            }
        }
        lines.append(QStringLiteral("%1：%2 %3").arg(name, text, parameter.value("unit").toString()).trimmed());
    }
    const QStringList caveats{
        QObject::tr("RTL_RETURN_ALT 是返航目标上方的默认最低返航高度；目标可能是 Home、安全点或任务降落点。"),
        QObject::tr("实际目标和路线由 RTL_TYPE 等现有设置决定，不能仅凭此高度保证返回起飞点。"),
        QObject::tr("若进入返航时已更高，通常不会先下降到设定值；近距离和返航锥角也会影响实际高度。"),
        QObject::tr("降落与等待由 RTL_DESCEND_ALT、RTL_LAND_DELAY 等设置决定；缺失参数按未知处理。"),
        QObject::tr("本功能仅设置 RTL_RETURN_ALT，写入会保留在飞机上并影响之后的任务和返航。")};
    return {{"source", "vehicle_parameter_cache"},
            {"available", is_supported && parameters.value("RTL_RETURN_ALT").toMap().value("available").toBool()},
            {"vehicleId", vehicle ? QVariant(vehicle->id()) : QVariant()},
            {"vehicleUid", vehicle ? QString::number(vehicle->vehicleUID()) : QString()},
            {"firmwareMajor", vehicle ? vehicle->firmwareMajorVersion() : -1},
            {"firmwareMinor", vehicle ? vehicle->firmwareMinorVersion() : -1},
            {"firmwarePatch", vehicle ? vehicle->firmwarePatchVersion() : -1},
            {"parametersReady", manager && manager->parametersReady()},
            {"pendingWrites", manager && manager->pendingWrites()},
            {"communicationLost", !vehicle || vehicle->vehicleLinkManager()->communicationLost()},
            {"parameters", parameters},
            {"unknownParameters", unknowns},
            {"summaryText", lines.join('\n')},
            {"caveats", caveats},
            {"exactReturnAltitudeGuaranteed", false},
            {"parameterWritePerformed", false}};
}

QByteArray MissionReturnSettings::signature(Vehicle *vehicle)
{
    return QJsonDocument::fromVariant(snapshot(vehicle).value("parameters")).toJson(QJsonDocument::Compact);
}

QString MissionReturnSettings::altitudeError(Vehicle *vehicle, double altitude)
{
    if (!vehicle || !vehicle->px4Firmware() || !vehicle->multiRotor())
    {
        return QObject::tr("返航设置仅支持当前连接的 PX4 多旋翼。");
    }
    if (!std::isfinite(altitude) || altitude < MIN_RETURN_ALTITUDE_M || altitude > MAX_RETURN_ALTITUDE_M)
    {
        qWarning("MissionReturnSettings: rejected invalid return altitude");
        return QObject::tr("返航高度必须为 %1 至 %2 米的有限数值。")
            .arg(MIN_RETURN_ALTITUDE_M)
            .arg(MAX_RETURN_ALTITUDE_M);
    }
    ParameterManager *manager = vehicle->parameterManager();
    if (!manager->parameterExists(ParameterManager::defaultComponentId, "RTL_RETURN_ALT"))
    {
        return QObject::tr("飞机未提供 RTL_RETURN_ALT，不能核实或写入返航高度。");
    }
    Fact *fact = manager->getParameter(ParameterManager::defaultComponentId, "RTL_RETURN_ALT");
    if (!fact || !fact->metaData() || fact->type() != FactMetaData::valueTypeFloat || fact->rawUnits() != "m" ||
        fact->longDescription().isEmpty() || fact->readOnly() || fact->vehicleRebootRequired())
    {
        return QObject::tr("返航高度的类型、单位、元数据或写入权限不适用于本功能，请在参数页核对。");
    }
    if ((!fact->minIsDefaultForType() && altitude < fact->rawMin().toDouble()) ||
        (!fact->maxIsDefaultForType() && altitude > fact->rawMax().toDouble()))
    {
        return QObject::tr("返航高度超出当前飞机参数元数据允许的范围。");
    }
    return {};
}
