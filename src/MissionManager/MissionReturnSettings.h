/**
 * @file MissionReturnSettings.h
 * @brief Read PX4 return settings without assuming missing parameters have default values.
 * @author Codex
 * @date 2026-11-12
 * @ingroup MissionManager
 */
#pragma once

#include <QtCore/QStringList>
#include <QtCore/QVariantMap>

class Vehicle;

class MissionReturnSettings
{
   public:
    /** @return Supported parameter names; only RTL_RETURN_ALT can be written by M5. */
    static QStringList parameterNames();
    /** @param vehicle Aircraft or null. @return Cached values, metadata, unknowns and return caveats. */
    static QVariantMap snapshot(Vehicle *vehicle);
    /** @param vehicle Aircraft or null. @return Stable value/metadata identity, excluding observation time. */
    static QByteArray signature(Vehicle *vehicle);
    /**
     * @param vehicle Aircraft with parameter metadata; null is rejected.
     * @param altitude Requested minimum return height in metres above the return destination.
     * @return Empty when supported and within metadata/feature bounds; otherwise a user-facing error.
     */
    static QString altitudeError(Vehicle *vehicle, double altitude);
    /** @param left First value. @param right Second value. @return Equality at float32 transmission precision. */
    static bool equivalent(double left, double right);
};
