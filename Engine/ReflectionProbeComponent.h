#pragma once
#include "Component.h"
#include "ReflectionProbeManager.h"

// A box or sphere of space that gets its ambient light and reflections from a capture of the scene at the object,
// instead of from the sky. Put one in every room (or let ReflectionProbePlacement do it): light from the room's lamps
// then bounces onto its walls, and the sky no longer lights interiors it can't reach. Boxes are axis aligned, the
// object's rotation is ignored
class ReflectionProbeComponent : public Component
{
public:
	ReflectionProbeComponent(GameObject* owner);
	ReflectionProbeComponent(GameObject* owner, ReflectionProbeComponent* other);

	Component::Type GetComponentType() override { return Component::Type::ReflectionProbe; }
	void Render() override;

	// Full size of the box in world units
	void SetSize(const Math::Vector3& size);
	Math::Vector3 GetSize() const { return m_probe.Extents * 2.0f; }
	// Captures every probe in the scene again, e.g. after lights were moved or switched
	void RequestBake() { m_probe.BakeRequested = true; }
	// Fits the box to the walls, floor and ceiling around the object with physics raycasts. Returns false if nothing was hit
	bool AutoFit();
	// Everything but the position, which is the object's
	const ReflectionProbe& GetProbe() const { return m_probe; }
	void SetProbe(const ReflectionProbe& probe);

	Json::Object SaveComponent() override;
	void LoadComponent(const rapidjson::Value& object) override;

#ifdef EDITOR
	void ComponentEditor() override;
	void DrawGizmos(bool selected) override;
#endif // EDITOR

private:
	ReflectionProbe m_probe;
};
