#include "GpuSkinning.h"
#include "Mesh.h"
#include "iRender.h"
#include "IOManager.h"

Microsoft::WRL::ComPtr<ID3D11ComputeShader> GpuSkinning::s_computeShader;
Microsoft::WRL::ComPtr<ID3D11Buffer> GpuSkinning::s_constantBuffer;

namespace
{
	constexpr UINT ThreadGroupSize = 64;

	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> CreateStructuredBuffer(ID3D11Device* device, const void* data, UINT stride, UINT count)
	{
		D3D11_BUFFER_DESC bufferDesc{};
		bufferDesc.Usage = D3D11_USAGE_IMMUTABLE;
		bufferDesc.ByteWidth = stride * count;
		bufferDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		bufferDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		bufferDesc.StructureByteStride = stride;

		D3D11_SUBRESOURCE_DATA bufferData{};
		bufferData.pSysMem = data;

		Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
		ThrowIfFailed(device->CreateBuffer(&bufferDesc, &bufferData, &buffer));

		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
		ThrowIfFailed(device->CreateShaderResourceView(buffer.Get(), nullptr, &srv));
		return srv;
	}
}

void GpuSkinning::CreateResources(ID3D11Device* device)
{
	auto buffer = Render::LoadShaderBytecode((IOManager::ExecutableDirectory / "shaders" / "Skinning_CS.cso").string());
	ThrowIfFailed(device->CreateComputeShader(buffer.data(), buffer.size(), nullptr, &s_computeShader));

	D3D11_BUFFER_DESC bufferDesc{};
	bufferDesc.Usage = D3D11_USAGE_DEFAULT;
	bufferDesc.ByteWidth = sizeof(Constants);
	bufferDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	ThrowIfFailed(device->CreateBuffer(&bufferDesc, nullptr, &s_constantBuffer));
}

void GpuSkinning::CreateSourceResources(ID3D11Device* device, Mesh& source)
{
	const UINT vertexCount = static_cast<UINT>(source.vertexes.size());
	source.m_pSkinVerticesSRV = CreateStructuredBuffer(device, source.vertexes.data(), sizeof(Mesh::Vertex), vertexCount);
	source.m_pSkinWeightsSRV = CreateStructuredBuffer(device, source.skinWeights.data(), sizeof(Mesh::SkinWeight), vertexCount);
}

std::shared_ptr<Mesh> GpuSkinning::CreateSkinnedCopy(ID3D11Device* device, Mesh& source)
{
	auto skinnedMesh = std::make_shared<Mesh>(source.GetFilename());
	skinnedMesh->indices32 = source.indices32;
	skinnedMesh->m_pIndexBuffer = source.m_pIndexBuffer;

	// Raw views let the compute shader write the vertex buffer directly
	D3D11_BUFFER_DESC bufferDesc{};
	bufferDesc.Usage = D3D11_USAGE_DEFAULT;
	bufferDesc.ByteWidth = Render::GetVectorSize(source.vertexes);
	bufferDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_UNORDERED_ACCESS;
	bufferDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;

	D3D11_SUBRESOURCE_DATA bufferData{};
	bufferData.pSysMem = source.vertexes.data();
	ThrowIfFailed(device->CreateBuffer(&bufferDesc, &bufferData, &skinnedMesh->m_pVertexBuffer));

	D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
	uavDesc.Format = DXGI_FORMAT_R32_TYPELESS;
	uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
	uavDesc.Buffer.NumElements = bufferDesc.ByteWidth / 4;
	uavDesc.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
	ThrowIfFailed(device->CreateUnorderedAccessView(skinnedMesh->m_pVertexBuffer.Get(), &uavDesc, &skinnedMesh->m_pVertexUAV));

	return skinnedMesh;
}

void GpuSkinning::Skin(ID3D11Device* device, ID3D11DeviceContext* context, Mesh& source, Mesh& target, const Palette& palette, const Math::Matrix& unweightedTransform)
{
	if (!source.m_pSkinVerticesSRV)
	{
		CreateSourceResources(device, source);
	}

	Constants constants{};
	constants.UnweightedTransform = unweightedTransform;
	constants.VertexCount = static_cast<uint32_t>(source.vertexes.size());
	constants.BoneCount = palette.GetBoneCount();
	context->UpdateSubresource(s_constantBuffer.Get(), 0, nullptr, &constants, 0, 0);

	ID3D11ShaderResourceView* srvs[3] = { source.m_pSkinVerticesSRV.Get(), source.m_pSkinWeightsSRV.Get(), palette.GetSRV() };
	ID3D11UnorderedAccessView* uavs[1] = { target.m_pVertexUAV.Get() };

	// The vertex buffer can not be bound for input and output at the same time
	ID3D11Buffer* nullVertexBuffer = nullptr;
	UINT zero = 0;
	context->IASetVertexBuffers(0, 1, &nullVertexBuffer, &zero, &zero);

	context->CSSetShader(s_computeShader.Get(), nullptr, 0);
	context->CSSetConstantBuffers(0, 1, s_constantBuffer.GetAddressOf());
	context->CSSetShaderResources(0, 3, srvs);
	context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
	context->Dispatch((constants.VertexCount + ThreadGroupSize - 1) / ThreadGroupSize, 1, 1);

	ID3D11ShaderResourceView* nullSrvs[3] = {};
	ID3D11UnorderedAccessView* nullUavs[1] = {};
	context->CSSetShaderResources(0, 3, nullSrvs);
	context->CSSetUnorderedAccessViews(0, 1, nullUavs, nullptr);
	context->CSSetShader(nullptr, nullptr, 0);
}

void GpuSkinning::Palette::Upload(ID3D11Device* device, ID3D11DeviceContext* context, const std::vector<Math::Matrix>& skinMatrices)
{
	m_boneCount = static_cast<uint32_t>(skinMatrices.size());
	if (m_boneCount == 0)
	{
		return;
	}

	if (m_boneCount > m_capacity)
	{
		D3D11_BUFFER_DESC bufferDesc{};
		bufferDesc.Usage = D3D11_USAGE_DYNAMIC;
		bufferDesc.ByteWidth = sizeof(Math::Matrix) * m_boneCount;
		bufferDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		bufferDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		bufferDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		bufferDesc.StructureByteStride = sizeof(Math::Matrix);

		m_buffer.Reset();
		m_srv.Reset();
		ThrowIfFailed(device->CreateBuffer(&bufferDesc, nullptr, &m_buffer));
		ThrowIfFailed(device->CreateShaderResourceView(m_buffer.Get(), nullptr, &m_srv));
		m_capacity = m_boneCount;
	}

	Render::MapVectorIntoBuffer(context, m_buffer.Get(), skinMatrices);
}
