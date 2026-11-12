/**
 * @file MissionDraftBuilder.h
 * @brief Build ordinary missions using QGC's native editable mission items.
 * @author Codex
 * @date 2026-11-12
 * @ingroup MissionManager
 */
#pragma once

#include <QtCore/QJsonObject>
#include <memory>

class PlanMasterController;
class QString;

class MissionDraftBuilder
{
   public:
    /**
     * @brief Generate an isolated PX4 multicopter plan without tracking the active aircraft.
     * @param mission Fully validated, normalized SI-unit request from MissionPlanningService.
     * @param error Receives a native item-generation error if generation fails.
     * @return Owned native controller on success, or null; no current plan or settings are modified.
     */
    static std::unique_ptr<PlanMasterController> build(const QJsonObject &mission, QString &error);
};
