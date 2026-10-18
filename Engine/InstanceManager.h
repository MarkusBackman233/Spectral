#pragma once
#include <d3d11.h>
#include <unordered_map>
#include <wrl.h>
#include "Matrix.h"
#include <variant>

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
	};


	void Map(ID3D11DeviceContext* context, ID3D11Device* device);
	void AddInstance(DrawableInstance drawable, const Math::Matrix& matrix);
	void AddInstance(DrawableInstance drawable, const InstanceData& staticInstanceData);


	InstanceData CreateStaticInstanceBuffer(const std::vector<Math::Matrix>& matrices);


	void AddInstance(TerrainComponent* terrain);
	std::vector<std::pair<DrawableInstance, InstanceData>> GetInstances() const;

	std::vector<TerrainComponent*> m_terrainsToRender;

	void Clear();

private:

	void CreateInstanceBuffer(
		ID3D11Device* device, 
		const DrawableInstance& drawable,
		const std::vector<Math::Matrix>& matrices,
		uint32_t maxInstances
	);

	std::vector<std::pair<DrawableInstance, InstanceData>> m_pendingStaticInstances;
	std::unordered_map<DrawableInstance, std::vector<Math::Matrix>> m_pendingInstances;
	std::unordered_map<DrawableInstance, InstanceData> m_instanceBuffers;
};

