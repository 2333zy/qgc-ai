/**
 * @file AIToolSchema.cc
 * @brief Enforce tool contracts even when a model provider does not enforce schemas.
 * @author Codex
 * @date 2026-11-12
 * @ingroup AnalyzeView
 */
#include "AIToolSchema.h"

#include <QtCore/QJsonArray>
#include <cmath>

namespace
{
QString valueError(const QJsonValue &value, const QJsonObject &schema, const QString &path)
{
    const QString type = schema.value("type").toString();
    const bool is_valid_type = (type == "object" && value.isObject()) || (type == "array" && value.isArray()) ||
                               (type == "string" && value.isString()) || (type == "boolean" && value.isBool()) ||
                               (type == "number" && value.isDouble() && std::isfinite(value.toDouble())) ||
                               (type == "integer" && value.isDouble() && std::isfinite(value.toDouble()) &&
                                std::floor(value.toDouble()) == value.toDouble());
    if (!is_valid_type)
    {
        return QStringLiteral("Argument %1 must be a %2.").arg(path, type);
    }
    const QJsonArray allowed = schema.value("enum").toArray();
    if (!allowed.isEmpty() && !allowed.contains(value))
    {
        return QStringLiteral("Argument %1 is outside the allowed values.").arg(path);
    }
    if (value.isObject())
    {
        const QJsonObject object = value.toObject();
        const QJsonObject properties = schema.value("properties").toObject();
        const QString prefix = path.isEmpty() ? QString() : path + '.';
        for (const QJsonValue &required : schema.value("required").toArray())
        {
            if (!object.contains(required.toString()))
            {
                return QStringLiteral("Missing required argument: %1.").arg(prefix + required.toString());
            }
        }
        for (auto it = object.constBegin(); it != object.constEnd(); ++it)
        {
            if (!properties.contains(it.key()))
            {
                return QStringLiteral("Unknown argument: %1.").arg(prefix + it.key());
            }
            const QString error = valueError(it.value(), properties.value(it.key()).toObject(), prefix + it.key());
            if (!error.isEmpty())
            {
                return error;
            }
        }
    }
    else if (value.isArray())
    {
        const QJsonArray array = value.toArray();
        if ((schema.contains("minItems") && array.size() < schema.value("minItems").toInt()) ||
            (schema.contains("maxItems") && array.size() > schema.value("maxItems").toInt()))
        {
            return QStringLiteral("Argument %1 has an invalid item count.").arg(path);
        }
        int index = 0;
        for (const QJsonValue &item : array)
        {
            const QString error =
                valueError(item, schema.value("items").toObject(), QStringLiteral("%1[%2]").arg(path).arg(index++));
            if (!error.isEmpty())
            {
                return error;
            }
        }
    }
    else if (value.isDouble())
    {
        if ((schema.contains("minimum") && value.toDouble() < schema.value("minimum").toDouble()) ||
            (schema.contains("maximum") && value.toDouble() > schema.value("maximum").toDouble()))
        {
            return QStringLiteral("Argument %1 is outside the allowed range.").arg(path);
        }
    }
    else if (value.isString())
    {
        const qsizetype length = value.toString().trimmed().size();
        if ((schema.contains("minLength") && length < schema.value("minLength").toInt()) ||
            (schema.contains("maxLength") && length > schema.value("maxLength").toInt()))
        {
            return QStringLiteral("Argument %1 has an invalid length.").arg(path);
        }
    }
    return {};
}
}  // namespace

QString AIToolSchema::argumentError(const QJsonObject &arguments, const QJsonObject &schema)
{
    return valueError(arguments, schema, {});
}
