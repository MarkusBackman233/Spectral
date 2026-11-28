#include "ParticleRenderer.h"
#include "DeviceResources.h"
#include "Texture.h"
#include "Matrix.h"
#include "iRender.h"
#include "Logger.h"
#include "IOManager.h"
#include "DefaultMaterial.h"
#include "Shader.h"
#include "TimeManager.h"

namespace
{
	// Must match ParticleConstants in Particle.hlsli
	struct ParticleConstants
	{
		Math::Matrix ViewProjection;
		Math::Vector4 Camera;
		Math::Vector4 Right;
		Math::Vector4 Up;
		Math::Vector4 Sheet;
		Math::Vector4 Settings;
		Math::Vector4 Settings2;
		Math::Vector4 Settings3;
		Math::Vector4 Settings4;	// ribbons: meters per pixel per meter of view depth, min pixel width; shape without a texture
	};
	static_assert(sizeof(ParticleConstants) % 16 == 0, "Constant buffer size must be 16-byte aligned");

	constexpr UINT ConstantSlot = 6;
	constexpr UINT ParticleSlot = 20;
	constexpr UINT TextureSlot = 30;
	constexpr UINT SamplerSlot = 10;

	struct Resources
	{
		bool Created = false;
		bool Failed = false;
		Microsoft::WRL::ComPtr<ID3D11VertexShader> VertexShader;
		Microsoft::WRL::ComPtr<ID3D11VertexShader> RibbonVertexShader;
		Microsoft::WRL::ComPtr<ID3D11PixelShader> PixelShader;
		Microsoft::WRL::ComPtr<ID3D11PixelShader> GBufferPixelShader;
		Microsoft::WRL::ComPtr<ID3D11PixelShader> ShadowPixelShader;
		Microsoft::WRL::ComPtr<ID3D11Buffer> Constants;
		// cbuffer Material (b2) of particle shaders
		Microsoft::WRL::ComPtr<ID3D11Buffer> MaterialConstants;
		UINT MaterialConstantsSize = 0;
		Microsoft::WRL::ComPtr<ID3D11RasterizerState> Rasterizer;
		Microsoft::WRL::ComPtr<ID3D11Buffer> Particles;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> ParticleView;
		UINT Capacity = 0;
	};

	Resources& Get()
	{
		static Resources resources;
		return resources;
	}

	bool Create()
	{
		Resources& r = Get();
		if (r.Created || r.Failed)
		{
			return r.Created;
		}
		try
		{
			ID3D11Device* device = Render::GetDevice();
			Render::CreatePixelShader(device, "Particle_PS.cso", r.PixelShader.GetAddressOf());
			Render::CreatePixelShader(device, "Particle_GBuffer_PS.cso", r.GBufferPixelShader.GetAddressOf());
			Render::CreatePixelShader(device, "Particle_Shadow_PS.cso", r.ShadowPixelShader.GetAddressOf());
			// No input layout: the vertex shader reads the particle buffer by SV_VertexID
			const std::filesystem::path file = IOManager::ExecutableDirectory / "shaders" / "Particle_VS.cso";
			const std::vector<char> bytecode = std::filesystem::exists(file) ? Render::LoadShaderBytecode(file.string()) : std::vector<char>();
			if (!bytecode.empty())
			{
				device->CreateVertexShader(bytecode.data(), bytecode.size(), nullptr, r.VertexShader.GetAddressOf());
			}
			const std::filesystem::path ribbonFile = IOManager::ExecutableDirectory / "shaders" / "Ribbon_VS.cso";
			const std::vector<char> ribbonBytecode = std::filesystem::exists(ribbonFile) ? Render::LoadShaderBytecode(ribbonFile.string()) : std::vector<char>();
			if (!ribbonBytecode.empty())
			{
				device->CreateVertexShader(ribbonBytecode.data(), ribbonBytecode.size(), nullptr, r.RibbonVertexShader.GetAddressOf());
			}
			Render::CreateConstantBuffer(device, sizeof(ParticleConstants), r.Constants);
			// Both sides, and clipped at the near plane: the main rasterizers don't clip depth, and a big card
			// reaching behind the camera then projected wrongly and showed as a hard edged block or vanished
			D3D11_RASTERIZER_DESC rasterizer{};
			rasterizer.FillMode = D3D11_FILL_SOLID;
			rasterizer.CullMode = D3D11_CULL_NONE;
			rasterizer.FrontCounterClockwise = TRUE;
			rasterizer.DepthClipEnable = TRUE;
			device->CreateRasterizerState(&rasterizer, r.Rasterizer.GetAddressOf());
			r.Created = r.PixelShader && r.GBufferPixelShader && r.ShadowPixelShader && r.VertexShader && r.Constants;
		}
		catch (const std::exception& e)
		{
			Logger::Error("Particle shaders failed to load: {}", e.what());
		}
		r.Failed = !r.Created;
		return r.Created;
	}

	bool Reserve(UINT count)
	{
		Resources& r = Get();
		if (count <= r.Capacity && r.Particles)
		{
			return true;
		}
		r.Capacity = std::max(count, std::max(r.Capacity * 2, 1024u));
		D3D11_BUFFER_DESC desc{};
		desc.ByteWidth = r.Capacity * sizeof(ParticleRenderer::GpuParticle);
		desc.Usage = D3D11_USAGE_DYNAMIC;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		desc.StructureByteStride = sizeof(ParticleRenderer::GpuParticle);
		r.Particles.Reset();
		r.ParticleView.Reset();
		if (FAILED(Render::GetDevice()->CreateBuffer(&desc, nullptr, r.Particles.GetAddressOf())) ||
			FAILED(Render::GetDevice()->CreateShaderResourceView(r.Particles.Get(), nullptr, r.ParticleView.GetAddressOf())))
		{
			r.Capacity = 0;
			r.Particles.Reset();
			r.ParticleView.Reset();
			return false;
		}
		return true;
	}
}

bool ParticleRenderer::Batch::UsesShader() const
{
	return Material && Material->GetShader() && Material->GetShader()->IsParticleShader() && Material->GetShader()->GetPixelShader();
}

void ParticleRenderer::Upload(ID3D11DeviceContext* context, const std::vector<Batch*>& batches)
{
	UINT total = 0;
	for (Batch* batch : batches)
	{
		batch->GpuFirst = total;
		total += static_cast<UINT>(batch->Particles.size());
	}
	if (total == 0 || !Create() || !Reserve(total))
	{
		return;
	}
	D3D11_MAPPED_SUBRESOURCE mapped;
	if (FAILED(context->Map(Get().Particles.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
	{
		return;
	}
	auto* out = static_cast<GpuParticle*>(mapped.pData);
	for (Batch* batch : batches)
	{
		std::copy(batch->Particles.begin(), batch->Particles.end(), out + batch->GpuFirst);
	}
	context->Unmap(Get().Particles.Get(), 0);
}

std::vector<ParticleRenderer::Batch*> ParticleRenderer::GetOpaque(const std::vector<Batch*>& batches)
{
	std::vector<Batch*> opaque;
	for (Batch* batch : batches)
	{
		if (batch->IsOpaque() && !batch->Particles.empty())
		{
			opaque.push_back(batch);
		}
	}
	return opaque;
}

bool ParticleRenderer::IsOutsideView(const Math::Matrix& viewProjection, const Batch& batch)
{
	const Math::Vector3& low = batch.BoundsMin;
	const Math::Vector3& high = batch.BoundsMax;
	for (int plane = 0; plane < 4; plane++)
	{
		const int axis = plane / 2;
		const float sign = plane % 2 == 0 ? 1.0f : -1.0f;
		float p[4];
		for (int i = 0; i < 4; i++)
		{
			p[i] = viewProjection.data[3][i] + sign * viewProjection.data[axis][i];
		}
		// The box corner furthest along the plane's normal
		const float x = p[0] >= 0.0f ? high.x : low.x;
		const float y = p[1] >= 0.0f ? high.y : low.y;
		const float z = p[2] >= 0.0f ? high.z : low.z;
		if (p[0] * x + p[1] * y + p[2] * z + p[3] < 0.0f)
		{
			return true;
		}
	}
	return false;
}

void ParticleRenderer::Draw(ID3D11DeviceContext* context, const DeviceResources& deviceResources, const Batch& batch, Pass pass, const Math::Matrix* viewProjection,
	uint32_t first, uint32_t requested)
{
	Resources& r = Get();
	const UINT total = static_cast<UINT>(batch.Particles.size());
	if (batch.Kind == 1)
	{
		first = 0; // a ribbon is one strip
	}
	first = std::min(first, total);
	const UINT count = batch.Kind == 1 ? total : std::min(requested, total - first);
	const UINT start = batch.GpuFirst + first;
	if (count == 0 || !r.Created || !r.ParticleView || start + count > r.Capacity || (batch.Kind == 1 && (count < 2 || !r.RibbonVertexShader)))
	{
		return;
	}
	const Math::Matrix& cameraWorld = Render::GetCamera()->GetWorldMatrix();
	const Math::Vector3 right = Math::Vector3(cameraWorld.data[0][0], cameraWorld.data[0][1], cameraWorld.data[0][2]).GetNormal();
	const Math::Vector3 up = Math::Vector3(cameraWorld.data[1][0], cameraWorld.data[1][1], cameraWorld.data[1][2]).GetNormal();
	ID3D11ShaderResourceView* textureView = batch.Image ? batch.Image->GetResourceView().Get() : nullptr;

	ParticleConstants constants;
	constants.ViewProjection = viewProjection ? *viewProjection : Render::GetViewProjectionMatrix();
	constants.Camera = Math::Vector4(Render::GetCameraPosition(), 1.0f);
	constants.Right = Math::Vector4(right, 0.0f);
	constants.Up = Math::Vector4(up, 0.0f);
	constants.Sheet = Math::Vector4(static_cast<float>(std::max(batch.Columns, 1)), static_cast<float>(std::max(batch.Rows, 1)), static_cast<float>(std::max(batch.Frames, 1)), textureView ? 1.0f : 0.0f);
	// Ribbons have no facing: y is the strip's last particle, so a tangent never reads the next batch's particles
	const float facingOrLast = batch.Kind == 1 ? static_cast<float>(start + count - 1) : static_cast<float>(batch.Facing);
	// Lit sprites in the transparent pass are lit per vertex (2, Particle_VS). Particle shader materials stay per pixel
	// (their normal is per pixel), ribbons too
	const bool litPerVertex = batch.Lit && pass == Pass::Transparent && batch.Kind == 0 && !batch.UsesShader();
	const float lit = !batch.Lit ? 0.0f : litPerVertex ? 2.0f : 1.0f;
	constants.Settings = Math::Vector4(static_cast<float>(start), facingOrLast, std::max(batch.SoftDistance, 0.0f), lit);
	constants.Settings2 = Math::Vector4(batch.IsAdditive() ? 1.0f : 0.0f, std::clamp(batch.Translucency, 0.0f, 1.0f), batch.IsOpaque() ? 0.0f : 0.6f, std::clamp(batch.TextureCurve, 0.05f, 8.0f));
	constants.Settings3 = Math::Vector4(std::clamp(batch.AlphaCutoff, 0.0f, 1.0f), std::clamp(batch.Roughness, 0.0f, 1.0f), TimeManager::GetLifeTime(), batch.BlendFrames ? 1.0f : 0.0f);
	// A ribbon thinner than a pixel only lights the pixels whose centers it covers: a far tracer fell apart into dashes
	// stacked along the line. Only for the camera's own view (not shadow maps)
	const float projectionScale = Render::GetProjectionMatrix().data[1][1];
	const float viewportHeight = Render::GetViewportSizef().y;
	const bool widen = batch.Kind == 1 && pass == Pass::Transparent && batch.MinPixelWidth > 0.0f && projectionScale > 0.0f && viewportHeight > 0.0f;
	constants.Settings4 = Math::Vector4(widen ? 2.0f / (viewportHeight * projectionScale) : 0.0f, widen ? batch.MinPixelWidth : 0.0f, static_cast<float>(std::clamp(batch.Shape, 0, 3)), 0.0f);
	// Render::CreateConstantBuffer makes default usage buffers, they are updated, not mapped
	context->UpdateSubresource(r.Constants.Get(), 0, nullptr, &constants, 0, 0);

	context->VSSetShader(batch.Kind == 1 ? r.RibbonVertexShader.Get() : r.VertexShader.Get(), nullptr, 0);
	ID3D11PixelShader* pixelShader = pass == Pass::GBuffer ? r.GBufferPixelShader.Get() : pass == Pass::Shadow ? r.ShadowPixelShader.Get() : r.PixelShader.Get();
	// A particle shader material: its own pixel stage for the pass, its textures and cbuffer Material (b2). The b2 the
	// pass had is put back after the draw
	std::vector<UINT> boundSlots;
	Microsoft::WRL::ComPtr<ID3D11Buffer> previousMaterialConstants;
	const bool custom = batch.UsesShader();
	if (custom)
	{
		Shader& shader = *batch.Material->GetShader();
		if (ID3D11PixelShader* variant = shader.GetParticlePixelShader(static_cast<int>(pass)))
		{
			pixelShader = variant;
		}
		for (const Shader::TextureSlot& slot : shader.GetTextures())
		{
			if (slot.PixelSlot < 0)
			{
				continue;
			}
			const std::shared_ptr<Texture> texture = batch.Material->FindShaderTexture(slot.Name);
			ID3D11ShaderResourceView* view = texture ? texture->GetResourceView().Get() : nullptr;
			context->PSSetShaderResources(static_cast<UINT>(slot.PixelSlot), 1, &view);
			boundSlots.push_back(static_cast<UINT>(slot.PixelSlot));
		}
		const UINT size = shader.GetParameterBufferSize();
		if (size > 0)
		{
			if (!r.MaterialConstants || r.MaterialConstantsSize < size)
			{
				r.MaterialConstants.Reset();
				Render::CreateConstantBuffer(Render::GetDevice(), size, r.MaterialConstants);
				r.MaterialConstantsSize = size;
			}
			std::vector<float> values(r.MaterialConstantsSize / 4, 0.0f);
			for (const Shader::Parameter& parameter : shader.GetParameters())
			{
				const Math::Vector4 value = batch.Material->GetShaderParameter(parameter);
				for (int c = 0; c < parameter.Components && parameter.Offset / 4 + c < values.size(); c++)
				{
					values[parameter.Offset / 4 + c] = (&value.x)[c];
				}
			}
			context->UpdateSubresource(r.MaterialConstants.Get(), 0, nullptr, values.data(), 0, 0);
			context->PSGetConstantBuffers(2, 1, previousMaterialConstants.GetAddressOf());
			context->PSSetConstantBuffers(2, 1, r.MaterialConstants.GetAddressOf());
		}
	}
	context->PSSetShader(pixelShader, nullptr, 0);
	context->IASetInputLayout(nullptr);
	context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	context->VSSetConstantBuffers(ConstantSlot, 1, r.Constants.GetAddressOf());
	context->PSSetConstantBuffers(ConstantSlot, 1, r.Constants.GetAddressOf());
	context->VSSetShaderResources(ParticleSlot, 1, r.ParticleView.GetAddressOf());
	context->PSSetShaderResources(TextureSlot, 1, &textureView);
	ID3D11SamplerState* sampler = deviceResources.GetDefaultSamplerState();
	context->PSSetSamplers(SamplerSlot, 1, &sampler);
	if (pass != Pass::Shadow)
	{
		context->RSSetState(r.Rasterizer ? r.Rasterizer.Get() : deviceResources.GetNoCullingRasterizer());
	}

	// Six vertices per card, or per segment between two particles of a ribbon
	context->Draw((batch.Kind == 1 ? count - 1 : count) * 6, 0);

	ID3D11ShaderResourceView* nullView = nullptr;
	context->VSSetShaderResources(ParticleSlot, 1, &nullView);
	context->PSSetShaderResources(TextureSlot, 1, &nullView);
	for (UINT slot : boundSlots)
	{
		context->PSSetShaderResources(slot, 1, &nullView);
	}
	if (previousMaterialConstants)
	{
		context->PSSetConstantBuffers(2, 1, previousMaterialConstants.GetAddressOf());
	}
}
