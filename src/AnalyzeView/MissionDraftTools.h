/**
 * @file MissionDraftTools.h
 * @brief Expose local mission drafts to the model without application or aircraft commands.
 * @author Codex
 * @date 2026-11-12
 * @ingroup AnalyzeView
 */
#pragma once

#include <QtCore/QJsonArray>
#include <QtCore/QJsonObject>
#include <QtCore/QString>

class MissionPlanningService;

namespace MissionDraftTools
{
/** @return Function definitions for local draft tools, including explicit coordinate and unit contracts. */
QJsonArray definitions();
/** @param name Model function name. @return Whether this name belongs to the local draft registry. */
bool handles(const QString &name);
/**
 * @brief Read local draft facts for a new conversation turn.
 * @param service Local draft owner; null returns an unavailable snapshot.
 * @return Source, availability, current draft version and human application requirement.
 */
QJsonObject snapshot(const MissionPlanningService *service);
/**
 * @brief Validate a tool call and operate only on the isolated local draft.
 * @param name Registered local draft tool name.
 * @param arguments Untrusted structured arguments; unknown fields and invalid values are rejected.
 * @param service Draft owner; null returns unavailable without side effects.
 * @return status, message and data with the actual draft, changes and validation errors.
 */
QJsonObject execute(const QString &name, const QJsonObject &arguments, MissionPlanningService *service);
}  // namespace MissionDraftTools
