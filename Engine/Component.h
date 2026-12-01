#pragma once
#include "pch.h"
#include "rapidjson/document.h"
#include "Json.h"
class GameObject;

class Component
{
public:
	enum class Type : uint8_t
	{
		Rigidbody,
		PhysicsShape,
		Joint,
		Mesh,
		Light,
		Particle,
		Terrain,
		Camera,
		Script,
		CharacterController,
		AudioSource,
		NavmeshActor,
		Vegetation,
		Animator,
		Brush,
		ReflectionProbe,
		GIVolume,
		Ragdoll,
		ArmIK,
		NavMeshBounds,
		Vehicle,
		Grabbable,
		Grabber,
		CompoundBody,
		// Runtime only (TreeCutting.h): not in the factory's list, never saved or added by hand
		TreePiece,
		Rope,

		Num,

		Invalid,
	};

	Component(GameObject* owner);
	virtual Component::Type GetComponentType() { return Component::Type::Invalid; }


	virtual void Start() {};
	virtual void Reset() {};
	// Called when the owner is activated or deactivated, e.g. a scene object destroyed by a script during play
	virtual void OnActiveChanged(bool active) {};
	virtual void Update(float deltaTime) {};
	// After the frame's physics steps (cameras following physics bodies)
	virtual void LateUpdate(float deltaTime) {};
	virtual void Render() {};
	
	virtual Json::Object SaveComponent() { return Json::Object(); }
	virtual void LoadComponent(const rapidjson::Value& object) {}

#ifdef EDITOR
	virtual void ComponentEditor() {};
	// Draws the component's icon on the same line as the last item, e.g. in the scene hierarchy
	virtual void DisplayComponentIcon();
	// Font Awesome glyph (UTF-8) and packed ImGui color used for the component in the hierarchy and viewport
	virtual const char* GetIconGlyph();
	virtual unsigned int GetIconColor();
	// Editor only wireframes, selected is true when the owner or one of its parents is selected
	virtual void DrawGizmos(bool selected) {};
#endif // EDITOR

	GameObject* GetOwner() { return m_owner; }

	virtual std::string GetComponentName();

	template<typename T>
	inline T* Is()
	{
		return dynamic_cast<T*>(this);
	}

protected:

	GameObject* m_owner;
};

