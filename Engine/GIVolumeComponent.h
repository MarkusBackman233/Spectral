#pragma once
#include "Component.h"
#include "IrradianceVolumeManager.h"

// A box around the level (or part of it) that is filled with a sparse grid of light probes (dense near geometry,
// coarse in open air), giving everything inside soft bounced light from the lamps and the sky. Light doesn't leak through walls, and there is nothing to place per room.
// Boxes are axis aligned, only one volume per scene is used
class GIVolumeComponent : public Component
{
public:
	GIVolumeComponent(GameObject* owner);
	GIVolumeComponent(GameObject* owner, GIVolumeComponent* other);

	Component::Type GetComponentType() override { return Component::Type::GIVolume; }
	void Render() override;

	void SetSize(const Math::Vector3& size);
	Math::Vector3 GetSize() const { return m_volume.Extents * 2.0f; }
	void SetSpacing(float spacing);
	// How far from geometry the probes keep the full spacing
	void SetDetailDistance(float distance);
	// Rounded to a step of 256 rays
	void SetRaysPerProbe(int rays);

	Json::Object SaveComponent() override;
	void LoadComponent(const rapidjson::Value& object) override;

#ifdef EDITOR
	void ComponentEditor() override;
	void DrawGizmos(bool selected) override;
#endif // EDITOR

private:
	IrradianceVolume m_volume;
#ifdef EDITOR
	// Editor only, not saved: draws every probe near the camera with the light it holds (see DrawProbes)
	bool m_showProbes = false;
	bool m_showUnusedProbes = true;
	float m_probeDisplayDistance = 25.0f;
	void DrawProbes();
#endif
};
