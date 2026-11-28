#pragma once
#include "Undo.h"
#include "Scene.h"

// Restores the lighting, fog and shadow settings of the open scene
class UndoSceneSettings :
    public Undo
{
public:
    UndoSceneSettings(const Scene::LightingSettings& previousSettings);
    ~UndoSceneSettings() override;

    void Execute() override;

private:
    Scene::LightingSettings m_previousSettings;
};
