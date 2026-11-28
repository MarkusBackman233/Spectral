#pragma once
#include "pch.h"
#include "Vector4.h"
#include "Vector2.h"
#include "IMaterial.h"
#include "Shader.h"
#include <map>

class Texture;
class DeviceResources;
class Mesh;
struct ID3D11DeviceContext;
struct ID3D11Device;

class DefaultMaterial : public IMaterial
{
public:
	enum TextureType
	{
		BaseColor,
		Normal,
		Roughness,
		Metallic,
		AmbientOcclusion,

		NumTextures,
	};

	// How the material's surface covers what is behind it
	enum BlendModeType
	{
		Opaque,		 // Into the G-buffer (alpha under 0.1 cut out, or dithered)
		Transparent, // Lit in the transparent pass, blended by alpha. Reflections stay at full strength (glass)
		Additive,	 // Lit in the transparent pass, added to what is behind (glow, fire). Casts no shadow

		NumBlendModes,
	};

	struct MaterialSettings
	{
		float Roughness;
		float Metallic;
		Math::Vector4 Color;
		bool BackfaceCulling;
		bool LinearFiltering;
		bool CombinedMaterialTexture;
		float TexelDensity;
		bool WorldSpaceUV;
		// Added to the texture coordinates after TexelDensity, in texture repeats (1 = one whole texture)
		Math::Vector2 UVOffset;
		// Alpha (base color texture alpha * Color.w) drawn as a screen door pattern of opaque pixels, also in the
		// shadows. Off = pixels under 0.1 alpha are cut out
		bool DitheredAlpha;
		int BlendMode = Opaque; // BlendModeType
	};
	DefaultMaterial();

	ResourceType GetResourceType() override { return ResourceType::Material; }
	static ResourceType StaticType() { return ResourceType::Material; }
	bool Load(const std::filesystem::path& file) override;
	void Save() override;

	void Render(ID3D11DeviceContext* context, const DeviceResources& deviceResources, std::shared_ptr<Mesh> mesh, InstanceManager::InstanceData instanceData) override;
	// The transparent pass: instances [first, first + count) of the batch with the forward shaders. The caller sets the
	// blend state (GetBlendMode) and binds the lighting (PbrRender)
	void RenderTransparent(ID3D11DeviceContext* context, const DeviceResources& deviceResources, std::shared_ptr<Mesh> mesh, const InstanceManager::InstanceData& instanceData, UINT first, UINT count);
	bool IsTransparent() const override { return m_settings.BlendMode != Opaque; }
	BlendModeType GetBlendMode() const { return static_cast<BlendModeType>(m_settings.BlendMode); }
	static const char* GetBlendModeName(int mode);

	static void CreateResources(ID3D11Device* device);
	// The mesh vertex + instance matrix layout of the G-buffer pass, project vertex shaders are checked against it
	static const D3D11_INPUT_ELEMENT_DESC* GetVertexLayout(UINT& count);

	void SetTexture(int index, std::shared_ptr<Texture> texture);
	std::shared_ptr<Texture> GetTexture(int index) { return m_textures[index]; };

	MaterialSettings& GetMaterialSettings() { return m_settings; }

	// Tiny meshes (pebbles, twigs, leaves) a terrain scatters where this material is painted on one of its layers. Only
	// drawn near the camera, no physics. The model is kept by file name and looked up when a terrain uses it: loading it
	// with the material could load this material again through the model's own materials
	struct GroundDetail
	{
		std::string Model;
		float Density = 2.0f;		// Copies per square meter where the layer is fully painted
		float ScaleMin = 0.7f;
		float ScaleMax = 1.3f;
		float AlignToGround = 0.8f;	// 0 = upright, 1 = follows the slope
		float Sink = 0.0f;			// Meters into the ground, at scale 1
		bool CastShadows = false;

		bool operator==(const GroundDetail& other) const
		{
			return Model == other.Model && Density == other.Density && ScaleMin == other.ScaleMin && ScaleMax == other.ScaleMax &&
				AlignToGround == other.AlignToGround && Sink == other.Sink && CastShadows == other.CastShadows;
		}
	};
	std::vector<GroundDetail>& GetGroundDetails() { return m_groundDetails; }
	const std::vector<GroundDetail>& GetGroundDetails() const { return m_groundDetails; }

	// A project HLSL shader replaces the standard G-buffer pixel shader (see Shader.h). Null = standard shader.
	// The settings above still apply: they are the shader's SpectralMaterial constants
	void SetShader(std::shared_ptr<Shader> shader) { m_shader = shader; }
	std::shared_ptr<Shader> GetShader() const { return m_shader; }
	// Textures and parameter values of the shader's slots, by the names declared in the HLSL. Values for names the
	// shader doesn't declare (any more) are kept and saved, so a slot that is compiled away for a moment comes back filled
	std::map<std::string, std::shared_ptr<Texture>>& GetShaderTextures() { return m_shaderTextures; }
	const std::map<std::string, std::shared_ptr<Texture>>& GetShaderTextures() const { return m_shaderTextures; }
	std::map<std::string, Math::Vector4>& GetShaderParameters() { return m_shaderParameters; }
	const std::map<std::string, Math::Vector4>& GetShaderParameters() const { return m_shaderParameters; }
	// The material's value, or the shader's default when the material has none
	Math::Vector4 GetShaderParameter(const Shader::Parameter& parameter) const;

	// A copy for one object (Lua per object shader values, MeshComponent::MakeMaterialsUnique). It keeps the asset's
	// file name, so the scene still refers to the asset, and is never saved. It holds only the shader values and
	// textures set on it, the rest come from the source, so later changes to the asset still show on the object
	static std::shared_ptr<DefaultMaterial> CreateInstance(const std::shared_ptr<DefaultMaterial>& source);
	// Shadow passes: an opaque material whose project shader has a vertex stage (wind, vertex animation) draws the
	// instances with its own stages into the bound depth target, so the shadow moves with the mesh and alpha cut outs
	// show. The caller puts its shaders back afterwards. False (nothing drawn) for every other material
	bool DrawShadowWithShader(ID3D11DeviceContext* context, const std::shared_ptr<Mesh>& mesh, const InstanceManager::InstanceData& instanceData);
	bool IsInstance() const { return m_isInstance; }
	// The texture for a shader slot: the material's, else (copies) the source's. Null = none
	std::shared_ptr<Texture> FindShaderTexture(const std::string& name) const;
	// A value the material or (copies) its source has for the name, without the shader's default
	bool FindShaderParameter(const std::string& name, Math::Vector4& value) const;

	// Lua changes while the game runs. A shared material (an asset) remembers its shader values and textures on its
	// first change, RestoreRuntimeChanges puts them back when the game stops. Copies of one object are just changed.
	// Names the shader doesn't declare are kept (a later reload may add them) and warned about once
	static void SetRuntimeShaderParameter(const std::shared_ptr<DefaultMaterial>& material, const std::string& name, const Math::Vector4& value);
	static void SetRuntimeShaderTexture(const std::shared_ptr<DefaultMaterial>& material, const std::string& name, std::shared_ptr<Texture> texture);
	static void RestoreRuntimeChanges();

	struct PixelConstantBuffer
	{
		Math::Vector4 data; // x = Shininess,  w = num lights
		Math::Vector4 data2; // x = hasBaseColor, y = hasNormal, z = linearFiltering, w = combined materials texture
		Math::Vector4 materialColor;
		float texelDensity;
		float worldSpaceUV;
		Math::Vector2 uvOffset;
		Math::Vector4 data3; // x = dithered alpha
	};
	// SpectralMaterial (b1) of project shaders, see Shader::EngineHeader
	struct CustomConstantBuffer
	{
		Math::Vector4 color;
		float roughness;
		float metallic;
		float texelDensity;
		float time;
		Math::Vector2 uvOffset;
		float worldSpaceUV;
		float ditheredAlpha;
		// The drawn mesh's bounding box in its own vertex space (MeshBoundsMin/Max), w unused
		Math::Vector4 boundsMin;
		Math::Vector4 boundsMax;
		Math::Vector4 viewSize; // xy = the viewport's pixels (ScreenSize)
		// The scene's weather (Scene::LightingSettings), see FillWeather
		Math::Vector4 wind;		// xy = direction the wind blows to (world xz), z = strength, w = gustiness
		Math::Vector4 weather;	// x = wetness, y = snow, z = wind time (advances faster in strong wind), w = Model::LodBias
		Math::Vector4 viewer;	// xyz = the main camera, also while a shadow map is drawn (LOD decisions)
	};
	// Puts the current scene's wind and weather into the engine constants (b1) every shader can read
	static void FillWeather(CustomConstantBuffer& constants);
	static struct MaterialGlobals
	{
		Microsoft::WRL::ComPtr<ID3D11InputLayout>       m_pInputLayout;
		Microsoft::WRL::ComPtr<ID3D11VertexShader>      m_pVertexShader;
		Microsoft::WRL::ComPtr<ID3D11PixelShader>       m_pPixelShader;
		Microsoft::WRL::ComPtr<ID3D11PixelShader>       m_pTransparentPixelShader;
		Microsoft::WRL::ComPtr<ID3D11Buffer>            m_pPixelConstantBufferData;

		static_assert((sizeof(PixelConstantBuffer) % 16) == 0, "Constant Buffer size must be 16-byte aligned");

		PixelConstantBuffer m_pixelConstantBuffer;

		Microsoft::WRL::ComPtr<ID3D11Buffer>            m_pCustomConstantBufferData;
		static_assert((sizeof(CustomConstantBuffer) % 16) == 0, "Constant Buffer size must be 16-byte aligned");
		// Bound to project shader texture slots without a texture: white, or a flat normal for names containing "normal"
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_whiteTexture;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_flatNormalTexture;
	} m_materialGlobals;
private:





	std::array<std::shared_ptr<Texture>, TextureType::NumTextures> m_textures{};

	MaterialSettings m_settings;
	std::vector<GroundDetail> m_groundDetails;

public:
	// What BindCustomShader changed, put back by UnbindCustomShader after the draw
	struct CustomBinding
	{
		std::vector<unsigned int> PixelSlots;
		std::vector<unsigned int> VertexSlots;
		bool VertexStage = false;
		ID3D11Buffer* PreviousPixelConstants[3]{};
		ID3D11Buffer* PreviousVertexConstants[3]{};
		ID3D11SamplerState* PreviousVertexSamplers[5]{};
		CustomConstantBuffer Constants{}; // b1 as uploaded, only the mesh bounds change between a batch's draws
	};
	// Several draws with the material bound once: passes sort their batches by material and draw a run of them
	// between BeginBatch and EndBatch (binding a project shader per draw cost more than the draws)
	struct Batch
	{
		bool Custom = false;
		bool Forward = false;
		bool Shadow = false;
		CustomBinding Binding;
	};
	void BeginBatch(ID3D11DeviceContext* context, const DeviceResources& deviceResources, Batch& batch, bool forward, const Mesh* firstMesh);
	void DrawInBatch(ID3D11DeviceContext* context, Batch& batch, const Mesh& mesh, const InstanceManager::InstanceData& instanceData, UINT first, UINT count);
	void EndBatch(ID3D11DeviceContext* context, const DeviceResources& deviceResources, Batch& batch);
	// Shadow passes, like DrawShadowWithShader: false = the material draws with the pass's own shaders (nothing bound)
	bool BeginShadowBatch(ID3D11DeviceContext* context, Batch& batch, const Mesh* firstMesh);
	void EndShadowBatch(ID3D11DeviceContext* context, Batch& batch);
	// The project shader's stages need nothing of the pass's own (opaque, a vertex stage, compiled)
	bool UsesShaderInShadows() const;

private:
	// Binds the project shader's stages, their constants and textures. forward = the transparent variant of the pixel stage
	void BindCustomShader(ID3D11DeviceContext* context, CustomBinding& binding, bool forward, const Mesh* mesh);
	// Changes b1's mesh bounds for the next draw of a batch, only when they differ
	void SetCustomMeshBounds(ID3D11DeviceContext* context, CustomBinding& binding, const Mesh* mesh);
	void Draw(ID3D11DeviceContext* context, const DeviceResources& deviceResources, const std::shared_ptr<Mesh>& mesh, const InstanceManager::InstanceData& instanceData, bool forward, UINT first, UINT count);
	void UnbindCustomShader(ID3D11DeviceContext* context, CustomBinding& binding);

	static void RememberBeforeRuntimeChange(const std::shared_ptr<DefaultMaterial>& material);
	static void WarnUndeclared(const DefaultMaterial& material, const std::string& name, bool texture);

	bool m_isInstance = false;
	std::shared_ptr<DefaultMaterial> m_instanceSource;
	std::shared_ptr<Shader> m_shader;
	std::map<std::string, std::shared_ptr<Texture>> m_shaderTextures;
	std::map<std::string, Math::Vector4> m_shaderParameters;
	Microsoft::WRL::ComPtr<ID3D11Buffer> m_shaderParameterBuffer;
	unsigned int m_shaderParameterBufferSize = 0;

	bool m_combinedMaterialTexture;
};

