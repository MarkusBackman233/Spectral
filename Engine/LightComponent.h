#pragma once
#include <memory>
#include "Component.h"
#include "Light.h"
struct Light;

class LightComponent : public Component
{
public:
	LightComponent(GameObject* owner);
	LightComponent(GameObject* owner, LightComponent* meshComponent);

	Component::Type GetComponentType() override { return Component::Type::Light; };
	void Update(float deltaTime) override;
	void Render() override;

	std::shared_ptr<Light> GetLight() { return m_light; }
	void SetLight(std::shared_ptr<Light> light);

	void SetColor(int r, int g, int b);
	void SetAttenuation(float attenuation);
	float GetAttenuation() const;
	// Degrees, the outer angle is clamped below 90 and the inner angle to the outer one
	void SetConeAngles(float innerDegrees, float outerDegrees);
	float GetInnerConeAngle() const { return m_light->InnerConeAngle; }
	float GetOuterConeAngle() const { return m_light->OuterConeAngle; }
	void SetCastShadows(bool castShadows) { m_light->CastShadows = castShadows; }
	bool GetCastShadows() const { return m_light->CastShadows; }
	void SetEnabled(bool enabled) { m_enabled = enabled; }
	bool IsEnabled() const { return m_enabled; }
	void Reset() override;

	Json::Object SaveComponent() override;

	void LoadComponent(const rapidjson::Value& object) override;

#ifdef EDITOR
	void ComponentEditor() override;
	const char* GetIconGlyph() override;
	unsigned int GetIconColor() override;
	void DrawGizmos(bool selected) override;
#endif // EDITOR

private:
	std::shared_ptr<Light> m_light;
	bool m_enabled = true;

	// Scripts can change the light at runtime, restore it when the simulation is reset
	Light m_initialLight{};
	bool m_hasInitialLight = false;
	void Start() override;
};

