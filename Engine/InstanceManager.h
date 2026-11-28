#pragma once
#include <d3d11.h>
#include <unordered_map>
#include <wrl.h>
#include "Matrix.h"
#include "ParticleRenderer.h"
#include <variant>
#include <cfloat>
#include <algorithm>
#include <cmath>
#include <vector>

class Mesh;
class IMaterial;
class TerrainComponent;

class BillboardVertexData
{
public:
	Microsoft::WRL::ComPtr<ID3D11Buffer> Buffer;
	uint32_t NbVertices;
};

using DrawableGeometry = std::variant<
	std::shared_ptr<Mesh>,
	std::shared_ptr<BillboardVertexData>
>;

struct DrawableInstance
{
	DrawableGeometry Geometry;
	std::shared_ptr<IMaterial> Material;

	bool IsBillboard() const
	{
		return std::holds_alternative<std::shared_ptr<BillboardVertexData>>(Geometry);
	}

	bool IsMesh() const
	{
		return std::holds_alternative<std::shared_ptr<Mesh>>(Geometry);
	}

	std::shared_ptr<Mesh> GetMesh() const
	{
		if (auto mesh = std::get_if<std::shared_ptr<Mesh>>(&Geometry))
			return *mesh;

		return nullptr;
	}

	std::shared_ptr<BillboardVertexData> GetBillboard() const
	{
		if (auto billboard = std::get_if<std::shared_ptr<BillboardVertexData>>(&Geometry))
			return *billboard;

		return nullptr;
	}

	bool operator==(const DrawableInstance& other) const
	{
		return Geometry == other.Geometry &&
			Material == other.Material;
	}
};

namespace std
{
	template<>
	struct hash<DrawableInstance>
	{
		size_t operator()(const DrawableInstance& instance) const
		{
			size_t geometryHash = std::visit(
				[](const auto& ptr)
			{
				return std::hash<std::decay_t<decltype(ptr)>>{}(ptr);
			},
				instance.Geometry
			);

			size_t materialHash =
				std::hash<std::shared_ptr<IMaterial>>{}(instance.Material);

			return geometryHash ^ (materialHash << 1);
		}
	};
}


class InstanceManager
{
public:

	struct InstanceData
	{
		Microsoft::WRL::ComPtr<ID3D11Buffer> Buffer;
		uint32_t CurrentInstanceCount;
		uint32_t MaxInstanceCount;
		// Where the batch's matrices start in Buffer (several batches can share one buffer, StartInstanceLocation)
		uint32_t FirstInstance = 0;
		// World space box around every instance of the batch, lets shadow passes skip batches out of a light's reach.
		// Unbounded when it isn't known (static buffers, billboards)
		Math::Vector3 BoundsMin = Math::Vector3(-FLT_MAX, -FLT_MAX, -FLT_MAX);
		Math::Vector3 BoundsMax = Math::Vector3(FLT_MAX, FLT_MAX, FLT_MAX);
		// World space center of each instance (the mesh box's center), the transparent pass sorts by them. Empty for
		// static buffers
		std::vector<Math::Vector3> Positions;
		// CPU copy of the batch's matrices (Matrices[0] is the one at FirstInstance), valid until the next Map. Passes
		// cull single instances with it. Null for static buffers
		const Math::Matrix* Matrices = nullptr;
		// Off: shadow maps skip the batch (tiny ground details)
		bool CastShadows = true;
	};

	// Per instance culling of a batch for one pass. Reject(center, radius) gets each instance's bounding sphere
	enum class CullResult { None, All, Some };
	template<class Reject>
	CullResult CullInstances(ID3D11DeviceContext* context, const Mesh& mesh, const InstanceData& in, InstanceData& out, Reject reject) const;


	void Map(ID3D11DeviceContext* context, ID3D11Device* device);
	void AddInstance(DrawableInstance drawable, const Math::Matrix& matrix);
	void AddInstance(DrawableInstance drawable, const InstanceData& staticInstanceData);


	InstanceData CreateStaticInstanceBuffer(const std::vector<Math::Matrix>& matrices);


	void AddInstance(TerrainComponent* terrain);
	// The frame's batches with instances, sorted by material (then mesh), built by Map. Valid until Clear
	const std::vector<std::pair<DrawableInstance, InstanceData>>& GetInstances() const { return m_frameInstances; }

	std::vector<TerrainComponent*> m_terrainsToRender;
	// Particle batches (an effect emitter's sprite renderer) with particles this frame: drawn by
	// DeferredPipeline::RenderTransparent, opaque ones by RenderGBuffer and the shadow passes
	void AddInstance(ParticleRenderer::Batch* particles) { m_particlesToRender.push_back(particles); }
	std::vector<ParticleRenderer::Batch*> m_particlesToRender;

	void Clear();

private:

	void CreateInstanceBuffer(
		ID3D11Device* device, 
		const DrawableInstance& drawable,
		const std::vector<Math::Matrix>& matrices,
		uint32_t maxInstances
	);

	// The local bounding sphere CullInstances uses (the box padded like the batch bounds). False when the mesh has none
	static bool GetCullSphere(const Mesh& mesh, Math::Vector3& center, float& radius);
	// Writes the kept matrices to the ring buffer the culled draws read
	void UploadCulled(ID3D11DeviceContext* context, InstanceData& out) const;

	std::vector<std::pair<DrawableInstance, InstanceData>> m_pendingStaticInstances;
	std::vector<std::pair<DrawableInstance, InstanceData>> m_frameInstances;
	std::unordered_map<DrawableInstance, std::vector<Math::Matrix>> m_pendingInstances;
	// Last Map's matrices, the frame's InstanceData::Matrices point into them
	std::unordered_map<DrawableInstance, std::vector<Math::Matrix>> m_mappedMatrices;
	std::unordered_map<DrawableInstance, InstanceData> m_instanceBuffers;

	// Culling scratch, passes get the manager as const
	mutable std::vector<Math::Matrix> m_culledMatrices;
	mutable Microsoft::WRL::ComPtr<ID3D11Buffer> m_culledBuffer;
	mutable uint32_t m_culledCapacity = 0;
	mutable uint32_t m_culledUsed = 0;
	// Discarded once a frame (Map), appended without waiting after that
	mutable bool m_culledDiscard = true;
	// The most a frame wrote, the buffer grows to it
	mutable uint32_t m_culledFrameNeed = 0;
};

template<class Reject>
InstanceManager::CullResult InstanceManager::CullInstances(ID3D11DeviceContext* context, const Mesh& mesh, const InstanceData& in, InstanceData& out, Reject reject) const
{
	Math::Vector3 local;
	float localRadius = 0.0f;
	if (!in.Matrices || in.CurrentInstanceCount < 2 || !GetCullSphere(mesh, local, localRadius))
	{
		return CullResult::All;
	}
	m_culledMatrices.clear();
	for (uint32_t i = 0; i < in.CurrentInstanceCount; i++)
	{
		const Math::Matrix& m = in.Matrices[i];
		// Row vectors: world = local * m. The largest row length is the largest scale
		const float scaleSquared = std::max(m.data[0][0] * m.data[0][0] + m.data[0][1] * m.data[0][1] + m.data[0][2] * m.data[0][2],
			std::max(m.data[1][0] * m.data[1][0] + m.data[1][1] * m.data[1][1] + m.data[1][2] * m.data[1][2],
				m.data[2][0] * m.data[2][0] + m.data[2][1] * m.data[2][1] + m.data[2][2] * m.data[2][2]));
		const Math::Vector3 center(
			local.x * m.data[0][0] + local.y * m.data[1][0] + local.z * m.data[2][0] + m.data[3][0],
			local.x * m.data[0][1] + local.y * m.data[1][1] + local.z * m.data[2][1] + m.data[3][1],
			local.x * m.data[0][2] + local.y * m.data[1][2] + local.z * m.data[2][2] + m.data[3][2]);
		if (!reject(center, localRadius * std::sqrt(scaleSquared)))
		{
			m_culledMatrices.push_back(m);
		}
	}
	if (m_culledMatrices.empty())
	{
		return CullResult::None;
	}
	if (m_culledMatrices.size() == in.CurrentInstanceCount)
	{
		return CullResult::All;
	}
	UploadCulled(context, out);
	return CullResult::Some;
}

