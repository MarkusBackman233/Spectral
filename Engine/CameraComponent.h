#pragma once
#include "Component.h"
#include "Camera.h"

class GameObject;

class CameraComponent :
    public Component
{
public:
    CameraComponent(GameObject* owner);
    CameraComponent(GameObject* owner, CameraComponent* camera);
    Component::Type GetComponentType() override { return Component::Type::Camera; };

    void Render() override;
    Json::Object SaveComponent() override;
    void LoadComponent(const rapidjson::Value& object) override;
#ifdef EDITOR
    void DrawGizmos(bool selected) override;
    void ComponentEditor() override;
#endif // EDITOR

    float GetFov() const;
    const AutoExposureSettings& GetAutoExposure() const { return m_autoExposure; }

private:
    float m_fov = 90.0f;
    AutoExposureSettings m_autoExposure;
};

