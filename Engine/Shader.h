#pragma once
#include "LoadableResource.h"
#include <wrl/client.h>
#include <filesystem>
#include <string>
#include <vector>

#include <d3dcommon.h>

struct ID3D11PixelShader;
struct ID3D11VertexShader;
struct ID3D11InputLayout;

// A shader the project writes in HLSL (.hlsl file in the project), vertex stage VSMain and pixel stage PSMain in the
// same file. Materials that pick it draw their meshes with it instead of the standard G-buffer shaders (without VSMain
// the engine's vertex shader is used). Compiled when loaded, and again whenever the file or one of its
// includes changes on disk (HotReload), so edits show up while the editor or the game runs.
// The shader includes "Spectral.hlsli" (built into the engine, EngineHeader) and declares its own textures, which become
// the material's texture slots, and an optional `cbuffer Material : register(b2)` of float..float4 values, which become
// the material's parameters. Both are read from the compiled shader's reflection, so they can change on every reload.
class Shader : public Resource
{
public:
	struct TextureSlot
	{
		std::string Name;
		// Register in each stage, -1 when the stage doesn't use the texture
		int PixelSlot = -1;
		int VertexSlot = -1;
	};

	struct Parameter
	{
		std::string Name;
		unsigned int Offset = 0; // Bytes into the Material cbuffer
		int Components = 1;		 // float = 1 ... float4 = 4
		float Default[4]{};		 // Initializer in the shader (float Speed = 2.0;), else 0

		// Names with "color"/"colour" in them get a color picker in the editor
		bool IsColor() const;
	};

	ResourceType GetResourceType() override { return ResourceType::Shader; }
	static ResourceType StaticType() { return ResourceType::Shader; }
	bool Load(const std::filesystem::path& file) override;

	// Compiles the file. On failure the previous compiled shader stays in use and GetError has the compiler output
	bool Compile();
	// Recompiles every loaded shader whose file or includes were changed. Called once per frame, checks the files a
	// few times a second
	static void HotReload();

	ID3D11PixelShader* GetPixelShader() const { return m_pixelShader.Get(); }
	// Null when the file has no VSMain
	ID3D11VertexShader* GetVertexShader() const { return m_vertexShader.Get(); }
	ID3D11InputLayout* GetInputLayout() const { return m_inputLayout.Get(); }
	// The pixel stage compiled for the transparent pass (SPECTRAL_TRANSPARENT: SurfaceOutput is float4 and WriteSurface
	// lights the surface). Compiled the first time a transparent material asks for it, then with every reload. Null
	// when it doesn't compile, the material draws with the standard transparent shader then
	ID3D11PixelShader* GetTransparentPixelShader();
	// The pixel stage for shadow maps: compiled with SPECTRAL_SHADOW when the file mentions it (a shader can skip
	// everything but its alpha cut there), otherwise the normal pixel stage
	ID3D11PixelShader* GetShadowPixelShader();
	// Why the transparent variant doesn't compile, empty when it does or wasn't needed yet
	const std::string& GetTransparentError() const { return m_transparentError; }
	bool HasError() const { return !m_error.empty(); }
	// The last compile failed. GetPixelShader is then the last version that compiled, or null
	bool LastCompileFailed() const { return m_lastCompileFailed; }
	const std::string& GetError() const { return m_error; }
	const std::vector<TextureSlot>& GetTextures() const { return m_textures; }
	const std::vector<Parameter>& GetParameters() const { return m_parameters; }
	const Parameter* FindParameter(const std::string& name) const;
	// Size of `cbuffer Material` in bytes (a multiple of 16), 0 when the shader has none
	unsigned int GetParameterBufferSize() const { return m_parameterBufferSize; }
	// Bumped by every successful compile
	unsigned int GetVersion() const { return m_version; }

	// Contents of a new shader file (asset browser Create > HLSL Shader), with VSMain and PSMain
	static const char* TemplateSource();
	// "Spectral.hlsli": inputs, samplers, engine constants and the Surface helpers
	static const char* EngineHeader();
	// "SpectralTerrain.hlsli": the terrain's maps, layers, vertex stage, standard surface and grass (TerrainShaderSource.cpp)
	static const char* TerrainHeader();
	// The engine's terrain pixel shader (TerrainSurface), and the file a new terrain shader starts as
	static const char* TerrainBuiltInSource();
	static const char* TerrainTemplateSource();
	// Texture registers from here up are the engine's (terrain), they are never material slots
	static constexpr unsigned int EngineTextureRegisters = 64;
	// Compiles engine source with the project shaders' includes (Spectral.hlsli, SpectralTerrain.hlsli). Null on failure
	static Microsoft::WRL::ComPtr<ID3DBlob> CompileBuiltIn(const char* source, const char* name, const char* entry, const char* profile, std::string& errors);
	// Includes SpectralTerrain.hlsli: a terrain shader (pixel stage only, drawn by TerrainRenderer)
	bool IsTerrainShader() const { return m_isTerrainShader; }
	// Includes SpectralParticle.hlsli: a particle shader (effects' renderers with a Material). The file writes
	// ParticleMain, the header's PSMain wraps it for each pass. GetPixelShader is the reflection compile
	bool IsParticleShader() const { return m_isParticleShader; }
	// The source reads the scene behind (SceneBehind, Refract, SceneColorAt): particle batches with it get a fresh
	// copy of the target, with the transparent surfaces drawn before them
	bool ReadsSceneColor() const { return m_readsSceneColor; }
	// The pixel stage for a particle pass (ParticleRenderer::Pass: 0 transparent, 1 G-buffer, 2 shadow), compiled the
	// first time it is asked for after every reload. Null when it doesn't compile
	ID3D11PixelShader* GetParticlePixelShader(int pass);
	// "SpectralParticle.hlsli": the particle inputs, surface, flip book and scene helpers, the passes' PSMain
	static const char* ParticleHeader();

	// VS Code IntelliSense for the project's shaders (HLSL Tools extension): writes Spectral.hlsli to
	// <project>/.vscode/hlsl (the compiler keeps using the built-in copy), adds that folder and the engine's shader
	// headers to <project>/shadertoolsconfig.json and recommends the extension in .vscode/extensions.json. Existing
	// entries in those files are kept. Called when a project is opened
	static void WriteEditorSupportFiles();

private:
	bool ChangedOnDisk() const;
	bool CompileTransparent();
	bool CompileShadow();
	static void Reflect(ID3DBlob* code, bool vertexStage, std::vector<TextureSlot>& textures, std::vector<Parameter>& parameters,
		unsigned int& parameterBufferSize, std::string& problems);

	Microsoft::WRL::ComPtr<ID3D11PixelShader> m_pixelShader;
	Microsoft::WRL::ComPtr<ID3D11VertexShader> m_vertexShader;
	Microsoft::WRL::ComPtr<ID3D11InputLayout> m_inputLayout;
	Microsoft::WRL::ComPtr<ID3D11PixelShader> m_transparentPixelShader;
	Microsoft::WRL::ComPtr<ID3D11PixelShader> m_shadowPixelShader;
	bool m_shadowRequested = false;
	bool m_transparentRequested = false;
	std::string m_transparentError;
	std::string m_error;
	std::vector<TextureSlot> m_textures;
	std::vector<Parameter> m_parameters;
	unsigned int m_parameterBufferSize = 0;
	unsigned int m_version = 0;
	bool m_lastCompileFailed = false;
	bool m_isTerrainShader = false;
	bool m_isParticleShader = false;
	bool m_readsSceneColor = false;
	Microsoft::WRL::ComPtr<ID3D11PixelShader> m_particleShaders[3];
	unsigned int m_particleVersions[3] = {};
	// The shader file and every file it included, with their write times at the last compile
	std::vector<std::pair<std::filesystem::path, std::filesystem::file_time_type>> m_dependencies;
};
