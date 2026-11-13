/****************************************************************************
 *
 * (c) 2009-2024 QGROUNDCONTROL PROJECT <http://www.qgroundcontrol.org>
 *
 * QGroundControl is licensed according to the terms in the file
 * COPYING.md in the root of the source code directory.
 *
 ****************************************************************************/

/**
 * @file AIAssistantSettings.h
 * @brief Persistent AI connection preferences and explicit credential reset.
 * @author QGroundControl contributors; Codex
 * @date 2026-11-13
 * @ingroup Settings
 */
#pragma once

#include "SettingsGroup.h"

class AIAssistantSettings : public SettingsGroup
{
    Q_OBJECT

   public:
    /**
     * @brief Load AI settings for the current user.
     * @param parent Optional Qt owner.
     */
    explicit AIAssistantSettings(QObject *parent = nullptr);

    /**
     * @brief Clear the saved endpoint, model and key and restore the Custom provider.
     * @return True when the cleared connection settings were saved to disk.
     */
    Q_INVOKABLE bool clearConnectionSettings();

    DEFINE_SETTING_NAME_GROUP()

    DEFINE_SETTINGFACT(providerPreset)
    DEFINE_SETTINGFACT(endpointUrl)
    DEFINE_SETTINGFACT(modelName)
    DEFINE_SETTINGFACT(apiKey)
    DEFINE_SETTINGFACT(postflightAnalysisEnabled)
};
