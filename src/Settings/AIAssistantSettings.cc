/****************************************************************************
 *
 * (c) 2009-2024 QGROUNDCONTROL PROJECT <http://www.qgroundcontrol.org>
 *
 * QGroundControl is licensed according to the terms in the file
 * COPYING.md in the root of the source code directory.
 *
 ****************************************************************************/

/**
 * @file AIAssistantSettings.cc
 * @brief Store per-user AI preferences with a scoped connection reset.
 * @author QGroundControl contributors; Codex
 * @date 2026-11-13
 * @ingroup Settings
 */
#include "AIAssistantSettings.h"

#include <QtCore/QSettings>
#include <QtQml/QQmlEngine>

// Keep the legacy QSettings group so existing experimental-build credentials and
// model selections survive the UI/controller rename.
DECLARE_SETTINGGROUP(AIAssistant, "AIConsole")
{
    qmlRegisterUncreatableType<AIAssistantSettings>("QGroundControl.SettingsManager", 1, 0, "AIAssistantSettings",
                                                    "Reference only");
}

DECLARE_SETTINGSFACT(AIAssistantSettings, providerPreset)
DECLARE_SETTINGSFACT(AIAssistantSettings, endpointUrl)
DECLARE_SETTINGSFACT(AIAssistantSettings, modelName)
DECLARE_SETTINGSFACT(AIAssistantSettings, apiKey)
DECLARE_SETTINGSFACT(AIAssistantSettings, postflightAnalysisEnabled)

bool AIAssistantSettings::clearConnectionSettings()
{
    // Select Custom first so connected controllers cannot refill an endpoint while clearing it.
    providerPreset()->setRawValue(providerPreset()->rawDefaultValue());
    endpointUrl()->setRawValue(QString());
    modelName()->setRawValue(QString());
    apiKey()->setRawValue(QString());

    QSettings settings;
    settings.sync();
    if (settings.status() != QSettings::NoError)
    {
        qCWarning(SettingsFactLog) << "Failed to save cleared AI connection settings";
        return false;
    }
    return true;
}
