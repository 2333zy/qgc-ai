/**
 * @file AIToolSchema.h
 * @brief Validate the bounded JSON Schema subset used by local assistant tools.
 * @author Codex
 * @date 2026-11-12
 * @ingroup AnalyzeView
 */
#pragma once

#include <QtCore/QJsonObject>
#include <QtCore/QString>

namespace AIToolSchema
{
/**
 * @brief Check types, required fields, bounds and nested tool arguments locally.
 * @param arguments Untrusted model arguments, decoded from a JSON object.
 * @param schema Local registry schema; supports objects, arrays and primitive types.
 * @return The first error with its field path, or an empty string on success.
 */
QString argumentError(const QJsonObject &arguments, const QJsonObject &schema);
}  // namespace AIToolSchema
