#pragma once
#ifdef EDITOR
#include "pch.h"
class Mesh;
class MeshComponent;
class Texture;
class DefaultMaterial;
class GameObject;
class Script;
class ScriptComponent;
class AudioSourceComponent;
class Model;


class PropertyWindowFactory
{
public:
	static void SelectMesh(std::shared_ptr<Model>& selectMesh);
	static void SelectTexture(std::shared_ptr<Texture>& selectTexture, const std::string& currentSelectedTextureName = "");
	// For textures that are not stored in a member that outlives the window
	static void SelectTexture(std::function<void(std::shared_ptr<Texture>)> onSelectedTexture, const std::string& currentSelectedTextureName = "");
	static void SelectMaterial(std::shared_ptr<DefaultMaterial>& material);
	static void SelectComponent(GameObject* gameObject);
	static void SelectScript(ScriptComponent* selectScriptComponent);
	static void SelectAudioSource(AudioSourceComponent* audioSourceComponent);
};

#endif