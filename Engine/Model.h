#pragma once
#include <vector>
#include <memory>
#include <algorithm>
#include "LoadableResource.h"
#include "Matrix.h"
#include "BillboardRenderer.h"
class Mesh;
class WriteObject;
class ReadObject;
class DefaultMaterial;

struct SubMesh
{
	std::shared_ptr<Mesh> m_mesh;
	uint8_t m_materialIndex = 0;
	std::vector<SubMesh> m_submeshes;
	// For models with a skeleton this is the bind pose, animated vertices are already in model space
	Math::Matrix m_localMatrix;
	// Skeleton node the mesh belongs to, animations move the mesh with it
	int32_t m_nodeIndex = -1;
};

struct SkeletonNode
{
	std::string Name;
	int32_t Parent = -1;
	Math::Matrix LocalBind;
	int32_t BoneIndex = -1; // -1 for nodes that only move their children
};

struct SkeletonPose
{
	// Model space transform of every skeleton node
	std::vector<Math::Matrix> NodeTransforms;
	// Bone palette, mesh space to animated model space
	std::vector<Math::Matrix> SkinMatrices;
};

struct Skeleton
{
	// Node hierarchy of the imported file, parents are always stored before their children
	std::vector<SkeletonNode> Nodes;
	// Mesh space to bone space in the bind pose, indexed by SkeletonNode::BoneIndex
	std::vector<Math::Matrix> BoneOffsets;

	int32_t FindNode(const std::string& name) const;
	// Local transforms are relative to the parent node, one per node
	void EvaluatePose(const std::vector<Math::Matrix>& localTransforms, SkeletonPose& pose) const;
};



class Model : public Resource
{
public:
	bool Load(const std::filesystem::path& file) override;
	void Save() override;
	ResourceType GetResourceType() override { return ResourceType::Model; }
	static ResourceType StaticType() { return ResourceType::Model; }
	SubMesh m_root;
	std::vector<BillboardVertex> m_billboardVertices;
	std::shared_ptr<BillboardVertexData> m_billboardBuffer;

	Math::Vector3 GetBoundingBoxMin() const { return m_minBounds; }
	Math::Vector3 GetBoundingBoxMax() const { return m_maxBounds; }
	void CalculateBoundingBox();

	std::vector<std::shared_ptr<DefaultMaterial>>& GetMaterials();

	// Lower detail versions (the tree generator's LODs and impostor). LOD 0 is m_root, m_lods[i] is LOD i + 1.
	// m_lodDistances has one entry per LOD: LOD i is drawn while the camera is closer than m_lodDistances[i]
	// (meters for the model at scale 1, times LodBias), beyond the last one the model isn't drawn
	std::vector<SubMesh> m_lods;
	std::vector<float> m_lodDistances;
	bool HasLods() const { return !m_lods.empty() && m_lodDistances.size() == m_lods.size() + 1; }
	int GetLodCount() const { return HasLods() ? static_cast<int>(m_lods.size()) + 1 : 1; }
	const SubMesh& GetLodRoot(int lod) const { return lod <= 0 || !HasLods() ? m_root : m_lods[std::min(lod, static_cast<int>(m_lods.size())) - 1]; }
	// The LOD for a camera that far away from a copy scaled by scale, -1 = too far, not drawn. 0 for models without LODs
	int SelectLod(float distance, float scale) const;
	// Where LOD lod starts / ends for a copy at that scale (meters), the cull distance for the last one
	float GetLodStart(int lod, float scale) const;
	float GetLodEnd(int lod, float scale) const;
	// Scales every model's LOD distances (quality setting), 1 = as authored
	static float LodBias;
	// Gives the meshes of every geometry LOD but the last a shadow proxy made from the next LOD (generated trees, whose
	// LOD index is in the tangent's length). Called after loading and by the tree generator
	void LinkShadowProxies();
	// Neighbouring LODs cross fade over this share of their switch distance to either side (the shaders' LodFade)
	static constexpr float LodFade = 0.12f;
	// Where LOD lod is (partly) drawn, fade bands included
	float GetLodDrawStart(int lod, float scale) const { return lod <= 0 ? 0.0f : GetLodStart(lod, scale) * (1.0f - LodFade); }
	float GetLodDrawEnd(int lod, float scale) const { return lod >= GetLodCount() - 1 ? GetLodEnd(lod, scale) : GetLodEnd(lod, scale) * (1.0f + LodFade); }

	// A skeleton is imported for files with bones or animations, bones are only needed for skinned meshes
	bool HasSkeleton() const { return !m_skeleton.Nodes.empty(); }
	bool IsSkinned() const { return !m_skeleton.BoneOffsets.empty(); }
	Skeleton m_skeleton;

private:



	void AddSubMeshBound(SubMesh& subMesh, const Math::Matrix& parent = Math::Matrix());


	void LoadSubmesh(ReadObject& readObject,  SubMesh& subMesh);
	void SaveSubmesh(WriteObject& writeObject, const SubMesh& subMesh);
	void LoadSkin(ReadObject& readObject);
	void LoadLods(ReadObject& readObject);
	void SaveLods(WriteObject& writeObject);
	void SaveSkin(WriteObject& writeObject);
	void LoadSkinnedSubmesh(ReadObject& readObject, SubMesh& subMesh);
	void SaveSkinnedSubmesh(WriteObject& writeObject, const SubMesh& subMesh);

	std::vector<std::shared_ptr<DefaultMaterial>> m_materials;


	Math::Vector3 m_minBounds;
	Math::Vector3 m_maxBounds;

};

