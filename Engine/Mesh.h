#pragma once
#include "pch.h"
#include "Vector3.h"
#include "Vector2.h"
#include <d3d11.h>
#include <wrl/client.h>


class DefaultMaterial;

class Mesh
{
public:
	struct Vertex {
		Math::Vector3 position;
		uint32_t color;
		Math::Vector2 uv;
		Math::Vector3 normal;
		Math::Vector3 tangent;
	};

	// Up to four bones per vertex, indices point into the model's bone palette
	struct SkinWeight {
		uint32_t boneIndices[4];
		float weights[4];
	};

	Mesh(const std::string& name);


	const std::string& GetFilename();

	void CalculateBoundingBox();
	Math::Vector3 GetBoundingBoxMin() const { return m_minBounds; }
	Math::Vector3 GetBoundingBoxMax() const { return m_maxBounds; }

	void CreateVertexAndIndexBuffer(ID3D11Device* device);
	// Goes up every time the GPU buffers are made from vertexes and indices32, which every change to them needs to show.
	// Caches built from the CPU data (the GI volume's BVHs) compare it
	uint32_t GetVersion() const { return m_version; }
	bool IsSkinned() const { return !skinWeights.empty(); }

	// Shadow passes draw this instead when set: the next LOD of a generated tree, tagged as this one's LOD (fewer
	// triangles in the shadow maps, the cross fade still matches). Model::LinkShadowProxies
	std::shared_ptr<Mesh> ShadowProxy;
	// The same from the coarsest geometry LOD, for shadow maps with coarse texels (the second sun cascade)
	std::shared_ptr<Mesh> ShadowProxyFar;
	// Shadow maps that need no detail (far sun cascades, point and spot lights) draw the tree's impostor instead:
	// the first mesh of each LOD stands for the tree, the others are skipped
	std::shared_ptr<Mesh> ShadowImpostor;
	std::shared_ptr<DefaultMaterial> ShadowImpostorMaterial;
	bool SkipInImpostorShadows = false;

	std::vector<Vertex> vertexes;
	std::vector<uint32_t> indices32;
	// Empty for static meshes, otherwise one entry per vertex
	std::vector<SkinWeight> skinWeights;

	Microsoft::WRL::ComPtr<ID3D11Buffer> m_pVertexBuffer = nullptr;
	Microsoft::WRL::ComPtr<ID3D11Buffer> m_pIndexBuffer = nullptr;

	// GPU skinning, see GpuSkinning. The source mesh holds its vertices and weights,
	// the per object copy holds the view the compute shader writes its vertex buffer through
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_pSkinVerticesSRV = nullptr;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_pSkinWeightsSRV = nullptr;
	Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> m_pVertexUAV = nullptr;

private:

	std::string m_name;
	uint32_t m_version = 0;

	Math::Vector3 m_maxBounds;
	Math::Vector3 m_minBounds;
};

