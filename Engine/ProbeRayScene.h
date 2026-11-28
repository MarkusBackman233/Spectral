#pragma once
#include <vector>
#include <memory>
#include <unordered_map>
#include <array>
#include <d3d11.h>
#include <wrl.h>
#include "Vector3.h"

class Mesh;

// The static scene as a two level BVH, for ray tracing the GI volume's probes in a compute shader (IrradianceTrace_CS).
// Every mesh has its own BVH in local space, cached across bakes and built again when the mesh changes (Mesh::GetVersion)
// or is gone. The top level is built every bake over the instances: static mesh components (no rigid body that moves,
// no skeleton), brushes and terrains. Each material is reduced to one diffuse color and how much of it is not cut out
class ProbeRayScene
{
public:
	// Layouts shared with IrradianceTrace_CS
	struct Node
	{
		float Min[3];
		uint32_t LeftOrFirst;	// inner node: left child, the right child follows it. Leaf: first triangle or instance
		float Max[3];
		uint32_t Count;			// triangles or instances of a leaf, 0 for inner nodes
	};
	// In the mesh's local space
	struct Triangle
	{
		float Vertex[4];
		float Edge1[4];
		float Edge2[4];
		float Normal[4];		// front side, picked by the vertex normals so it doesn't depend on winding
	};
	struct Instance
	{
		float WorldToLocal[3][4];	// rows of the affine world to local transform, local = rows * (world, 1)
		uint32_t NodeOffset;		// the mesh's nodes and triangles in the shared buffers
		uint32_t TriangleOffset;
		uint32_t Material;
		uint32_t Unused;
	};

	void Build(ID3D11Device* device, ID3D11DeviceContext* context);
	// The GPU data of the last build. The meshes' BVHs stay cached
	void Release();
	bool IsBuilt() const { return m_built; }

	ID3D11ShaderResourceView* GetTopNodeSRV() const { return m_topNodeSRV.Get(); }
	ID3D11ShaderResourceView* GetInstanceSRV() const { return m_instanceSRV.Get(); }
	ID3D11ShaderResourceView* GetNodeSRV() const { return m_nodeSRV.Get(); }
	ID3D11ShaderResourceView* GetTriangleSRV() const { return m_triangleSRV.Get(); }
	ID3D11ShaderResourceView* GetMaterialSRV() const { return m_materialSRV.Get(); }
	// Longest a ray inside the scene's box can be
	float GetDiagonal() const { return m_diagonal; }
	// CPU test against the same BVH: does solid geometry cross the segment? Materials that are partly cut out
	// (leaves, fences) don't block. Only valid while built
	bool IsSegmentBlocked(const Math::Vector3& from, const Math::Vector3& to) const;
	// Closest (or any) solid hit along origin + direction * t for t in (0, maxT). backFace: the ray hit the surface
	// from behind, it started inside or behind geometry
	bool Trace(const Math::Vector3& origin, const Math::Vector3& direction, float maxT, bool anyHit, float& hitT, bool& backFace) const;
	// Box around every instance, false if the scene is empty
	bool GetBounds(Math::Vector3& min, Math::Vector3& max) const;
	// Does any triangle (cut out materials too) touch the world space box? The GI volume refines its probe grid
	// where it does. Only valid while built
	bool OverlapsBox(const Math::Vector3& min, const Math::Vector3& max) const;

	struct MeshBvh
	{
		std::weak_ptr<Mesh> Source;
		uint32_t Version = 0;
		size_t VertexCount = 0;
		size_t IndexCount = 0;
		uint32_t LastBuild = 0;		// the last scene build that used it
		std::vector<Node> Nodes;
		std::vector<Triangle> Triangles;
	};

private:
	// The cached BVH of a mesh, built if it is missing or out of date
	const MeshBvh& GetMeshBvh(const std::shared_ptr<Mesh>& mesh);

	std::unordered_map<const Mesh*, MeshBvh> m_meshCache;
	uint32_t m_buildIndex = 0;
	int m_meshesBuilt = 0;	// this build, for the log

	bool m_built = false;
	float m_diagonal = 1.0f;

	// CPU copies of what the GPU buffers hold, for IsSegmentBlocked
	std::vector<Node> m_topNodes;
	std::vector<Instance> m_instances;
	// Per instance (same order), rows of local to world: world = float3(dot(row.xyz, local) + row.w, ...)
	std::vector<std::array<float, 12>> m_localToWorld;
	std::vector<Node> m_nodes;
	std::vector<Triangle> m_triangles;
	std::vector<float> m_coverage;	// per material

	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_topNodeSRV;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_instanceSRV;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_nodeSRV;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_triangleSRV;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_materialSRV;
};
