#include "UndoSceneSettings.h"
#include "SceneManager.h"

UndoSceneSettings::UndoSceneSettings(const Scene::LightingSettings& previousSettings)
    : m_previousSettings(previousSettings)
{
}

UndoSceneSettings::~UndoSceneSettings()
{
}

void UndoSceneSettings::Execute()
{
    SceneManager::GetInstance()->GetCurrentScene().GetLightingSettings() = m_previousSettings;
}
