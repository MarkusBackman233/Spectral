#pragma once
#include "Component.h"
#include "NavigationManager.h"

// Axis aligned box (centered on the object, rotation and scale ignored) that limits the navmesh bake and holds its
// settings. The navmesh is only baked with the Bake button and cached in Scenes/<scene>.navmesh. One per scene is used.
class NavMeshBoundsComponent : public Component
{
public:
	NavMeshBoundsComponent(GameObject* owner);
	NavMeshBoundsComponent(GameObject* owner, NavMeshBoundsComponent* other);

	Component::Type GetComponentType() override { return Component::Type::NavMeshBounds; }

	void SetSize(const Math::Vector3& size);
	Math::Vector3 GetSize() const { return m_size; }
	void GetWorldBounds(Math::Vector3& min, Math::Vector3& max);
	const NavMeshSettings& GetSettings() const { return m_settings; }

	Json::Object SaveComponent() override;
	void LoadComponent(const rapidjson::Value& object) override;

#ifdef EDITOR
	void ComponentEditor() override;
	void DrawGizmos(bool selected) override;
#endif // EDITOR

private:
	void ClampSettings();

	Math::Vector3 m_size = Math::Vector3(40.0f, 10.0f, 40.0f);
	NavMeshSettings m_settings;
};
