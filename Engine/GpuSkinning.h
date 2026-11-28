#pragma once
#include "pch.h"
#include <d3d11.h>
#include <wrl/client.h>
#include "Matrix.h"

class Mesh;

// Skins meshes with a compute shader into a per object copy of the vertex buffer,
// every render pass then draws the copy like a static mesh
class GpuSkinning
{
public:
	// Bone matrices of one animated object, shared by all of its meshes
	class Palette
	{
	public:
		void Upload(ID3D11Device* device, ID3D11DeviceContext* context, const std::vector<Math::Matrix>& skinMatrices);
		ID3D11ShaderResourceView* GetSRV() const { return m_srv.Get(); }
		uint32_t GetBoneCount() const { return m_boneCount; }

	private:
		Microsoft::WRL::ComPtr<ID3D11Buffer> m_buffer;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_srv;
		uint32_t m_capacity = 0;
		uint32_t m_boneCount = 0;
	};

	static void CreateResources(ID3D11Device* device);

	// Mesh that shares the source's indices and owns a vertex buffer the compute shader writes to
	static std::shared_ptr<Mesh> CreateSkinnedCopy(ID3D11Device* device, Mesh& source);

	static void Skin(ID3D11Device* device, ID3D11DeviceContext* context, Mesh& source, Mesh& target, const Palette& palette, const Math::Matrix& unweightedTransform);

private:
	struct Constants
	{
		Math::Matrix UnweightedTransform;
		uint32_t VertexCount;
		uint32_t BoneCount;
		uint32_t Padding[2];
	};
	static_assert((sizeof(Constants) % 16) == 0, "Constant Buffer size must be 16-byte aligned");

	static void CreateSourceResources(ID3D11Device* device, Mesh& source);

	static Microsoft::WRL::ComPtr<ID3D11ComputeShader> s_computeShader;
	static Microsoft::WRL::ComPtr<ID3D11Buffer> s_constantBuffer;
};
