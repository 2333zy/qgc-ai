/**
 * @file MissionDraftBuilder.cc
 * @brief Generate speed, takeoff, waypoint and end items through native QGC editing APIs.
 * @author Codex
 * @date 2026-11-12
 * @ingroup MissionManager
 */
#include "MissionDraftBuilder.h"

#include <QtCore/QJsonArray>

#include "MissionSettingsItem.h"
#include "PlanMasterController.h"
#include "SimpleMissionItem.h"
#include "SpeedSection.h"
#include "Vehicle.h"

namespace
{
void configurePosition(SimpleMissionItem &item, const QJsonObject &coordinate, double altitude)
{
    item.setWizardMode(false);
    item.setCoordinate(
        QGeoCoordinate(coordinate.value("latitude").toDouble(), coordinate.value("longitude").toDouble()));
    item.setAltitudeMode(QGroundControlQmlGlobal::AltitudeModeRelative);
    item.altitude()->setRawValue(altitude);
    item.missionItem().setAutoContinue(true);
}
}  // namespace

std::unique_ptr<PlanMasterController> MissionDraftBuilder::build(const QJsonObject &mission, QString &error)
{
    const QJsonArray points = mission.value("waypoints").toArray();
    if (points.isEmpty() || !mission.value("origin_coordinate").isObject())
    {
        error = QObject::tr("无法生成任务：缺少已校验的航点或起点。");
        return nullptr;
    }
    auto controller = std::make_unique<PlanMasterController>();
    controller->setFlyView(false);
    Vehicle *offline_vehicle = controller->controllerVehicle();
    if (!offline_vehicle)
    {
        error = QObject::tr("无法创建离线规划飞行器。");
        return nullptr;
    }
    // Do not call start(): a draft must not subscribe to the active vehicle or load its mission.
    offline_vehicle->stopTrackingFirmwareVehicleTypeChanges();
    offline_vehicle->_offlineVehicleTypeSettingChanged(MAV_TYPE_QUADROTOR);
    offline_vehicle->_offlineFirmwareTypeSettingChanged(MAV_AUTOPILOT_PX4);
    MissionController *mission_controller = controller->missionController();
    mission_controller->start(false);
    mission_controller->setGlobalAltitudeMode(QGroundControlQmlGlobal::AltitudeModeRelative);
    QmlObjectListModel *items = mission_controller->visualItems();
    if (!items || items->count() < 1)
    {
        error = QObject::tr("无法创建任务起始设置。");
        return nullptr;
    }
    auto *settings = qobject_cast<MissionSettingsItem *>(items->get(0));
    if (!settings)
    {
        error = QObject::tr("任务首项不是起始设置。");
        return nullptr;
    }
    const QJsonObject origin = mission.value("origin_coordinate").toObject();
    const QGeoCoordinate home(origin.value("latitude").toDouble(), origin.value("longitude").toDouble(),
                              origin.value("altitude_amsl_m").toDouble());
    settings->setInitialHomePositionFromUser(home);
    settings->plannedHomePositionAltitude()->setRawValue(home.altitude());
    settings->speedSection()->flightSpeed()->setRawValue(mission.value("mission_speed_m_s").toDouble());
    settings->speedSection()->setSpecifyFlightSpeed(true);
    auto *takeoff = qobject_cast<SimpleMissionItem *>(mission_controller->insertTakeoffItem(home, -1));
    if (!takeoff)
    {
        error = QObject::tr("无法创建起飞任务项。");
        return nullptr;
    }
    configurePosition(*takeoff, origin, mission.value("takeoff_altitude_m").toDouble());
    for (const QJsonValue &value : points)
    {
        const QJsonObject point = value.toObject();
        const QGeoCoordinate coordinate(point.value("latitude").toDouble(), point.value("longitude").toDouble());
        auto *item = qobject_cast<SimpleMissionItem *>(mission_controller->insertSimpleMissionItem(coordinate, -1));
        if (!item)
        {
            error = QObject::tr("无法创建航点任务项。");
            return nullptr;
        }
        configurePosition(*item, point, point.value("altitude_m").toDouble());
    }
    const QJsonObject last = points.last().toObject();
    const QGeoCoordinate destination(last.value("latitude").toDouble(), last.value("longitude").toDouble());
    auto *end = qobject_cast<SimpleMissionItem *>(mission_controller->insertLandItem(destination, -1));
    if (!end)
    {
        error = QObject::tr("无法创建结束任务项。");
        return nullptr;
    }
    if (mission.value("end_action").toString() == QStringLiteral("land"))
    {
        end->setMapCenterHintForCommandChange(destination);
        end->setCommand(MAV_CMD_NAV_LAND);
        configurePosition(*end, last, mission.value("landing_altitude_m").toDouble());
    }
    end->setWizardMode(false);
    if (mission_controller->readyForSaveState() != VisualMissionItem::ReadyForSave)
    {
        error = QObject::tr("生成的任务仍有未完成项目。");
        return nullptr;
    }
    mission_controller->setDirty(false);
    return controller;
}
