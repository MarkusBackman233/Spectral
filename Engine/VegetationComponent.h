#pragma once
#include "Component.h"
#include "TreeGenerator.h"
#include <filesystem>
#include <memory>
#include <string>

class Model;

// A procedural tree or bush (TreeGenerator): the object's tree is grown from its settings and seed, drawn with
// automatic LODs, bends in the scene's wind and takes rain and snow. "Save Tree Asset" writes it as a model with its
// materials and textures (plus the impostor for the far distance), which the terrain's detail brush paints and mesh
// components show. Docs/Vegetation.md
class VegetationComponent :
	public Component
{
public:
	VegetationComponent(GameObject* owner);
	VegetationComponent(GameObject* owner, VegetationComponent* vegetationComponent);
	Component::Type GetComponentType() override { return Component::Type::Vegetation; };
	~VegetationComponent();
	void Start() override;

	Json::Object SaveComponent() override;
	void LoadComponent(const rapidjson::Value& object) override;
#ifdef EDITOR
	void ComponentEditor() override;
#endif // EDITOR

	void Render() override;

	const TreeGen::TreeSettings& GetSettings() const { return m_settings; }
	void SetSettings(const TreeGen::TreeSettings& settings);
	// The drawn model (generated, or the saved asset while it matches the settings). Builds it when needed
	std::shared_ptr<Model> GetModel();
	// Writes the tree as files into <project>/Vegetation/Trees/<name> and uses them from then on. Returns the model
	// file name, empty on failure
	std::string SaveAsset(const std::string& name);
	const std::string& GetAssetFile() const { return m_assetFile; }
	// The folder trees are saved to
	static std::filesystem::path GetTreeFolder(const std::string& name);

private:
	void EnsureBuilt(bool force);

	TreeGen::TreeSettings m_settings;
	// The saved asset (Save Tree Asset), used instead of generating while the settings still hash to m_assetHash
	std::string m_assetFile;
	std::string m_assetHash;

	std::shared_ptr<TreeGen::TreeAsset> m_tree;
	std::shared_ptr<Model> m_model;
	uint64_t m_builtHash = 0;
	bool m_built = false;
	float m_lastBuildTime = -1.0f;

#ifdef EDITOR
	char m_assetName[64] = "";
#endif
};
