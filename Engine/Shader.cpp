#include "Shader.h"
#include "Logger.h"
#include "iRender.h"
#include "IOManager.h"
#include "ResourceManager.h"
#include "DefaultMaterial.h"
#include <algorithm>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <thread>
#include <functional>
#include <d3d11shader.h>
#include <fstream>
#include <sstream>
#include <cstring>
#include <set>
#include <rapidjson/document.h>
#include <rapidjson/prettywriter.h>
#include <rapidjson/stringbuffer.h>

#pragma comment(lib, "d3dcompiler")
#pragma comment(lib, "dxguid") // IID_ID3D11ShaderReflection

namespace fs = std::filesystem;

namespace
{
    bool ReadText(const fs::path& path, std::string& text)
    {
        std::ifstream file(path, std::ios::binary);
        if (!file.is_open())
        {
            return false;
        }
        std::stringstream stream;
        stream << file.rdbuf();
        text = stream.str();
        return true;
    }

    // ---- Compiled bytecode cache (<exe>/shadercache): particle pass variants include the whole forward lighting
    // and took ~1 s each, compiled on the render thread when first drawn. StarterVFX (18 particle shaders) spent
    // 25 s in its first frames. Key = the source, the variant and every engine header's text, so engine or file
    // changes miss the cache. Files including anything but engine headers aren't cached (their includes could change)

    const std::string& EngineHeaderText()
    {
        static const std::string text = []
        {
            std::string result = std::string(Shader::EngineHeader()) + Shader::TerrainHeader() + Shader::ParticleHeader();
            for (const char* name : { "Lighting.hlsli", "common.hlsli", "IrradianceVolume.hlsli", "Particle.hlsli" })
            {
                std::ifstream file(IOManager::ExecutableDirectory / "shaders" / name, std::ios::binary);
                std::stringstream stream;
                stream << file.rdbuf();
                result += stream.str();
            }
            return result;
        }();
        return text;
    }

    bool OnlyEngineIncludes(const std::string& source)
    {
        static const char* const engine[] = { "Spectral.hlsli", "SpectralParticle.hlsli", "SpectralTerrain.hlsli", "Lighting.hlsli", "common.hlsli", "Particle.hlsli", "IrradianceVolume.hlsli" };
        size_t at = 0;
        while ((at = source.find("#include", at)) != std::string::npos)
        {
            const size_t open = source.find('"', at);
            const size_t close = open == std::string::npos ? open : source.find('"', open + 1);
            at += 8;
            if (close == std::string::npos)
            {
                return false;
            }
            const std::string name = source.substr(open + 1, close - open - 1);
            if (std::none_of(std::begin(engine), std::end(engine), [&](const char* e) { return _stricmp(e, name.c_str()) == 0; }))
            {
                return false;
            }
        }
        return true;
    }

    fs::path ShaderCachePath(const std::string& source, const std::string& variant)
    {
        const size_t key = std::hash<std::string>{}(source + '\n' + variant + '\n' + EngineHeaderText());
        char name[32];
        snprintf(name, sizeof(name), "%016llx.cso", static_cast<unsigned long long>(key));
        return IOManager::ExecutableDirectory / "shadercache" / name;
    }

    bool ReadCachedShader(const fs::path& path, std::vector<char>& code)
    {
        std::ifstream file(path, std::ios::binary);
        if (!file.is_open())
        {
            return false;
        }
        code.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
        return !code.empty();
    }

    void WriteCachedShader(const fs::path& path, const void* data, size_t size)
    {
        std::error_code error;
        fs::create_directories(path.parent_path(), error);
        // Written under a temporary name and renamed, so a parallel load never reads half a file
        const fs::path temporary = path.string() + "." + std::to_string(std::hash<std::thread::id>{}(std::this_thread::get_id())) + ".tmp";
        {
            std::ofstream file(temporary, std::ios::binary);
            file.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
        }
        fs::rename(temporary, path, error);
        if (error)
        {
            fs::remove(temporary, error);
        }
    }

    bool ContainsCaseInsensitive(std::string text, std::string part)
    {
        for (char& c : text) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        for (char& c : part) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        return text.find(part) != std::string::npos;
    }

    // Serves "Spectral.hlsli" from memory, other includes from the shader's folder, the project folder, the engine's
    // shader headers (copied next to the compiled shaders: Lighting.hlsli, common.hlsli...), or any file of that name
    // in the project (like assets, file names are unique in a project). Includes of engine headers look in the engine's
    // folder first, so a project file named common.hlsli doesn't replace the engine's. Included project files are
    // recorded so a change to them reloads the shader too
    class IncludeHandler : public ID3DInclude
    {
    public:
        IncludeHandler(const fs::path& directory, std::vector<fs::path>& files)
            : m_directory(directory), m_files(files)
        {
        }

        HRESULT __stdcall Open(D3D_INCLUDE_TYPE, LPCSTR fileName, LPCVOID parent, LPCVOID* data, UINT* bytes) override
        {
            if (_stricmp(fileName, "Spectral.hlsli") == 0)
            {
                *data = Shader::EngineHeader();
                *bytes = static_cast<UINT>(strlen(Shader::EngineHeader()));
                return S_OK;
            }
            if (_stricmp(fileName, "SpectralTerrain.hlsli") == 0)
            {
                *data = Shader::TerrainHeader();
                *bytes = static_cast<UINT>(strlen(Shader::TerrainHeader()));
                return S_OK;
            }
            if (_stricmp(fileName, "SpectralParticle.hlsli") == 0)
            {
                *data = Shader::ParticleHeader();
                *bytes = static_cast<UINT>(strlen(Shader::ParticleHeader()));
                return S_OK;
            }

            fs::path found;
            std::error_code error;
            const fs::path engineDirectory = IOManager::ExecutableDirectory / "shaders";
            const bool fromEngine = parent == Shader::EngineHeader() || parent == Shader::TerrainHeader() || parent == Shader::ParticleHeader() || m_engineBuffers.count(parent);
            std::vector<fs::path> candidates = { m_directory / fileName, IOManager::ProjectDirectory / fileName, engineDirectory / fileName };
            if (fromEngine)
            {
                candidates.insert(candidates.begin(), engineDirectory / fileName);
            }
            bool isEngineFile = false;
            for (const fs::path& candidate : candidates)
            {
                if (fs::is_regular_file(candidate, error))
                {
                    found = candidate;
                    isEngineFile = candidate.parent_path() == engineDirectory;
                    break;
                }
            }
            if (found.empty())
            {
                const fs::path name = fs::path(fileName).filename();
                for (fs::recursive_directory_iterator it(IOManager::ProjectDirectory, fs::directory_options::skip_permission_denied, error), end; !error && it != end; it.increment(error))
                {
                    if (it->is_regular_file(error) && it->path().filename() == name)
                    {
                        found = it->path();
                        break;
                    }
                }
            }

            std::string text;
            if (found.empty() || !ReadText(found, text))
            {
                return E_FAIL;
            }
            char* buffer = new char[text.size() + 1];
            memcpy(buffer, text.c_str(), text.size() + 1);
            if (isEngineFile)
            {
                m_engineBuffers.insert(buffer);
            }
            else
            {
                m_files.push_back(found);
            }
            *data = buffer;
            *bytes = static_cast<UINT>(text.size());
            return S_OK;
        }

        HRESULT __stdcall Close(LPCVOID data) override
        {
            if (data != Shader::EngineHeader() && data != Shader::TerrainHeader() && data != Shader::ParticleHeader())
            {
                m_engineBuffers.erase(data);
                delete[] static_cast<const char*>(data);
            }
            return S_OK;
        }

    private:
        fs::path m_directory;
        std::vector<fs::path>& m_files;
        std::set<const void*> m_engineBuffers;
    };
}

bool Shader::Parameter::IsColor() const
{
    return Components >= 3 && (ContainsCaseInsensitive(Name, "color") || ContainsCaseInsensitive(Name, "colour"));
}

bool Shader::Load(const fs::path& file)
{
    m_path = file;
    // A shader that doesn't compile is still a loaded asset: materials keep the reference and pick it up once it compiles
    Compile();
    return true;
}

const Shader::Parameter* Shader::FindParameter(const std::string& name) const
{
    for (const Parameter& parameter : m_parameters)
    {
        if (parameter.Name == name)
        {
            return &parameter;
        }
    }
    return nullptr;
}

namespace
{
    std::string BlobText(ID3DBlob* blob)
    {
        std::string text = blob ? std::string(static_cast<const char*>(blob->GetBufferPointer()), blob->GetBufferSize()) : std::string();
        while (!text.empty() && (text.back() == '\0' || text.back() == '\n'))
        {
            text.pop_back();
        }
        return text;
    }

    // Whole word, so "MyVSMainHelper" doesn't count as the entry point
    bool DeclaresFunction(const std::string& source, const char* name)
    {
        const size_t length = strlen(name);
        for (size_t at = source.find(name); at != std::string::npos; at = source.find(name, at + 1))
        {
            const bool startOk = at == 0 || !(isalnum(static_cast<unsigned char>(source[at - 1])) || source[at - 1] == '_');
            const size_t end = at + length;
            const bool endOk = end >= source.size() || !(isalnum(static_cast<unsigned char>(source[end])) || source[end] == '_');
            if (startOk && endOk)
            {
                return true;
            }
        }
        return false;
    }
}

// Reads one stage's textures and Material cbuffer into the shader's lists. The stages see the same declarations, but
// each only keeps what it uses: a texture or the cbuffer can be in either stage or both
void Shader::Reflect(ID3DBlob* code, bool vertexStage, std::vector<TextureSlot>& textures, std::vector<Parameter>& parameters,
    unsigned int& parameterBufferSize, std::string& problems)
{
    Microsoft::WRL::ComPtr<ID3D11ShaderReflection> reflection;
    if (FAILED(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_ID3D11ShaderReflection, reinterpret_cast<void**>(reflection.GetAddressOf()))))
    {
        problems += std::string(vertexStage ? "VSMain" : "PSMain") + ": could not reflect the compiled shader\n";
        return;
    }

    bool badMaterialRegister = false;
    D3D11_SHADER_DESC shaderDesc{};
    reflection->GetDesc(&shaderDesc);
    for (UINT i = 0; i < shaderDesc.BoundResources; i++)
    {
        D3D11_SHADER_INPUT_BIND_DESC bind{};
        reflection->GetResourceBindingDesc(i, &bind);
        // Registers from t64 up belong to the engine (the terrain's maps and layers, SpectralTerrain.hlsli)
        if (bind.Type == D3D_SIT_TEXTURE && bind.BindPoint >= EngineTextureRegisters)
        {
            continue;
        }
        if (bind.Type == D3D_SIT_TEXTURE)
        {
            if (bind.Dimension != D3D_SRV_DIMENSION_TEXTURE2D)
            {
                problems += std::string(bind.Name) + ": only Texture2D can be a material texture\n";
                continue;
            }
            // Texture arrays (Texture2D Layers[3]) are one slot per element
            for (UINT element = 0; element < bind.BindCount; element++)
            {
                std::string name = bind.Name;
                if (bind.BindCount > 1)
                {
                    name += "[" + std::to_string(element) + "]";
                }
                auto it = std::find_if(textures.begin(), textures.end(), [&](const TextureSlot& slot) { return slot.Name == name; });
                if (it == textures.end())
                {
                    textures.push_back({ name });
                    it = textures.end() - 1;
                }
                (vertexStage ? it->VertexSlot : it->PixelSlot) = static_cast<int>(bind.BindPoint + element);
            }
        }
        else if (bind.Type == D3D_SIT_CBUFFER && strcmp(bind.Name, "Material") == 0 && bind.BindPoint != 2)
        {
            badMaterialRegister = true;
            if (problems.find("register(b2)") == std::string::npos)
            {
                problems += "cbuffer Material has to use register(b2)\n";
            }
        }
    }

    // The compiler keeps a cbuffer's layout even when some of it is unused, so every parameter is listed
    ID3D11ShaderReflectionConstantBuffer* buffer = reflection->GetConstantBufferByName("Material");
    D3D11_SHADER_BUFFER_DESC bufferDesc{};
    if (badMaterialRegister || !buffer || FAILED(buffer->GetDesc(&bufferDesc)))
    {
        return;
    }
    parameterBufferSize = std::max(parameterBufferSize, static_cast<unsigned int>(bufferDesc.Size));
    for (UINT i = 0; i < bufferDesc.Variables; i++)
    {
        ID3D11ShaderReflectionVariable* variable = buffer->GetVariableByIndex(i);
        D3D11_SHADER_VARIABLE_DESC variableDesc{};
        D3D11_SHADER_TYPE_DESC typeDesc{};
        variable->GetDesc(&variableDesc);
        variable->GetType()->GetDesc(&typeDesc);
        if (std::any_of(parameters.begin(), parameters.end(), [&](const Parameter& p) { return p.Name == variableDesc.Name; }))
        {
            continue; // Already read from the other stage
        }
        const bool isFloatVector = typeDesc.Type == D3D_SVT_FLOAT && typeDesc.Elements == 0 && typeDesc.Rows == 1 &&
            (typeDesc.Class == D3D_SVC_SCALAR || typeDesc.Class == D3D_SVC_VECTOR);
        if (!isFloatVector)
        {
            const std::string problem = std::string(variableDesc.Name) + ": material parameters can be float, float2, float3 or float4\n";
            if (problems.find(problem) == std::string::npos)
            {
                problems += problem;
            }
            continue;
        }
        Parameter parameter;
        parameter.Name = variableDesc.Name;
        parameter.Offset = variableDesc.StartOffset;
        parameter.Components = static_cast<int>(typeDesc.Columns);
        if (variableDesc.DefaultValue)
        {
            memcpy(parameter.Default, variableDesc.DefaultValue, sizeof(float) * parameter.Components);
        }
        parameters.push_back(parameter);
    }
}

bool Shader::Compile()
{
    m_lastCompileFailed = true; // Until it gets through
    std::vector<fs::path> files{ m_path };
    std::string source;
    const bool readFile = ReadText(m_path, source);

    // Recorded before compiling, so a file saved during the compile is compiled again
    auto recordDependencies = [&]()
    {
        m_dependencies.clear();
        for (const fs::path& path : files)
        {
            std::error_code error;
            if (std::none_of(m_dependencies.begin(), m_dependencies.end(), [&](const auto& entry) { return entry.first == path; }))
            {
                m_dependencies.emplace_back(path, fs::last_write_time(path, error));
            }
        }
    };

    if (!readFile)
    {
        recordDependencies();
        m_error = "Could not read " + m_path.string();
        Logger::Error("Shader {}: could not read the file", GetFilename());
        return false;
    }

    // Both stages live in the file: VSMain and PSMain. Without VSMain the engine's G-buffer vertex shader is used,
    // files from before the vertex stage existed call their pixel shader main
    // Terrain shaders draw the terrain's patches, which have no mesh vertices: no vertex stage of their own
    m_isTerrainShader = ContainsCaseInsensitive(source, "SpectralTerrain.hlsli");
    // Particle shaders: the engine's particle vertex stages, PSMain comes from the header. The reflection compile
    // (SPECTRAL_PARTICLE_REFLECT) leaves out the lighting's resources, which aren't material slots
    m_isParticleShader = ContainsCaseInsensitive(source, "SpectralParticle.hlsli");
    m_readsSceneColor = source.find("SceneBehind") != std::string::npos || source.find("Refract(") != std::string::npos || source.find("SceneColorAt") != std::string::npos;
    const bool hasVertexStage = !m_isTerrainShader && !m_isParticleShader && DeclaresFunction(source, "VSMain");
    const char* pixelEntry = m_isParticleShader || DeclaresFunction(source, "PSMain") || !DeclaresFunction(source, "main") ? "PSMain" : "main";
    const D3D_SHADER_MACRO particleReflect[] = { { "SPECTRAL_PARTICLE_REFLECT", "1" }, { nullptr, nullptr } };

    IncludeHandler includes(m_path.parent_path(), files);
    // The full path, so compiler messages point at the real file (editors can jump to file(line,column))
    const std::string sourceName = m_path.string();
    auto compileStage = [&](const char* entry, const char* profile, Microsoft::WRL::ComPtr<ID3DBlob>& code, std::string& messages, const std::string* text = nullptr)
    {
        const std::string& stageSource = text ? *text : source;
        Microsoft::WRL::ComPtr<ID3DBlob> errors;
        const HRESULT hr = D3DCompile(stageSource.data(), stageSource.size(), sourceName.c_str(), m_isParticleShader ? particleReflect : nullptr, &includes, entry, profile,
            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
        if (FAILED(hr) || !code)
        {
            messages = BlobText(errors.Get());
            if (messages.empty())
            {
                messages = "Compile failed";
            }
            code.Reset();
            return false;
        }
        return true;
    };

    std::string pixelErrors;
    std::string vertexErrors;
    Microsoft::WRL::ComPtr<ID3DBlob> pixelCode;
    Microsoft::WRL::ComPtr<ID3DBlob> vertexCode;
    const bool pixelOk = compileStage(pixelEntry, "ps_5_0", pixelCode, pixelErrors);
    const bool vertexOk = !hasVertexStage || compileStage("VSMain", "vs_5_0", vertexCode, vertexErrors);
    // Without VSMain the file still gets DefaultVertex as its vertex stage: PSInput has more than the engine's G-buffer
    // vertex shader writes (object space position, normal...). Appended, so line numbers stay. Files that don't include
    // Spectral.hlsli fail here quietly and keep the engine's vertex shader
    if (pixelOk && !hasVertexStage && !m_isTerrainShader && !m_isParticleShader)
    {
        const std::string withDefault = source + "\n#ifdef SPECTRAL_HLSLI\nPSInput SpectralDefaultVSMain(VSInput input) { return DefaultVertex(input); }\n#endif\n";
        std::string ignored;
        compileStage("SpectralDefaultVSMain", "vs_5_0", vertexCode, ignored, &withDefault);
    }
    recordDependencies();

    if (!pixelOk || !vertexOk)
    {
        // A syntax error fails both stages with the same message, shown once
        if (!pixelOk && !vertexOk && pixelErrors == vertexErrors)
        {
            m_error = pixelErrors;
        }
        else
        {
            m_error.clear();
            if (!pixelOk)
            {
                m_error += std::string(pixelEntry) + ":\n" + pixelErrors + "\n";
            }
            if (!vertexOk)
            {
                m_error += "VSMain:\n" + vertexErrors + "\n";
            }
        }
        while (!m_error.empty() && m_error.back() == '\n')
        {
            m_error.pop_back();
        }
        Logger::Error("Shader {} failed to compile:\n{}", GetFilename(), m_error);
        return false;
    }

    std::vector<TextureSlot> textures;
    std::vector<Parameter> parameters;
    unsigned int parameterBufferSize = 0;
    std::string problems;
    Reflect(pixelCode.Get(), false, textures, parameters, parameterBufferSize, problems);
    if (vertexCode)
    {
        Reflect(vertexCode.Get(), true, textures, parameters, parameterBufferSize, problems);
    }

    ID3D11Device* device = Render::GetDevice();
    Microsoft::WRL::ComPtr<ID3D11PixelShader> pixelShader;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> vertexShader;
    Microsoft::WRL::ComPtr<ID3D11InputLayout> inputLayout;
    std::string createError;
    if (FAILED(device->CreatePixelShader(pixelCode->GetBufferPointer(), pixelCode->GetBufferSize(), nullptr, &pixelShader)))
    {
        createError = "CreatePixelShader failed";
    }
    else if (vertexCode)
    {
        UINT elementCount = 0;
        const D3D11_INPUT_ELEMENT_DESC* elements = DefaultMaterial::GetVertexLayout(elementCount);
        if (FAILED(device->CreateVertexShader(vertexCode->GetBufferPointer(), vertexCode->GetBufferSize(), nullptr, &vertexShader)))
        {
            createError = "CreateVertexShader failed";
        }
        // The meshes' vertex buffers are fixed, VSMain's input has to be (a part of) VSInput
        else if (FAILED(device->CreateInputLayout(elements, elementCount, vertexCode->GetBufferPointer(), vertexCode->GetBufferSize(), &inputLayout)))
        {
            createError = "VSMain's input doesn't match the mesh vertices, take a VSInput (Spectral.hlsli)";
        }
    }
    if (!createError.empty())
    {
        m_error = createError;
        Logger::Error("Shader {}: {}", GetFilename(), m_error);
        return false;
    }

    m_pixelShader = pixelShader;
    m_vertexShader = vertexShader;
    m_inputLayout = inputLayout;
    m_textures = std::move(textures);
    m_parameters = std::move(parameters);
    m_parameterBufferSize = parameterBufferSize;
    m_version++;
    m_lastCompileFailed = false;
    // Particle shaders: every pass variant now, while project files load in parallel (or from the cache), instead
    // of one by one on the render thread when first drawn
    if (m_isParticleShader)
    {
        for (int pass = 0; pass < 3; pass++)
        {
            GetParticlePixelShader(pass);
        }
    }
    if (m_transparentRequested)
    {
        CompileTransparent();
    }
    if (m_shadowRequested)
    {
        CompileShadow();
    }
    // Unsupported declarations don't stop the shader, they are shown like errors so they get noticed
    m_error = problems;
    if (!problems.empty())
    {
        Logger::Warning("Shader {}:\n{}", GetFilename(), problems);
    }
    else
    {
        Logger::Info("Compiled shader {}{}", GetFilename(), m_vertexShader ? " (vertex + pixel)" : " (pixel)");
    }
    return true;
}

ID3D11PixelShader* Shader::GetTransparentPixelShader()
{
    if (!m_transparentRequested)
    {
        m_transparentRequested = true;
        if (m_pixelShader)
        {
            CompileTransparent();
        }
    }
    return m_transparentPixelShader.Get();
}

ID3D11PixelShader* Shader::GetShadowPixelShader()
{
    if (!m_shadowRequested)
    {
        m_shadowRequested = true;
        if (m_pixelShader)
        {
            CompileShadow();
        }
    }
    return m_shadowPixelShader ? m_shadowPixelShader.Get() : m_pixelShader.Get();
}

ID3D11PixelShader* Shader::GetParticlePixelShader(int pass)
{
    if (!m_isParticleShader || pass < 0 || pass > 2 || m_lastCompileFailed && !m_pixelShader)
    {
        return nullptr;
    }
    if (m_particleVersions[pass] == m_version && m_particleVersions[pass] != 0)
    {
        return m_particleShaders[pass].Get();
    }
    m_particleVersions[pass] = m_version;
    m_particleShaders[pass].Reset();
    std::string source;
    if (!ReadText(m_path, source))
    {
        return nullptr;
    }
    static const char* const passDefines[3] = { "SPECTRAL_PARTICLE_TRANSPARENT", "SPECTRAL_PARTICLE_GBUFFER", "SPECTRAL_SHADOW" };
    const D3D_SHADER_MACRO defines[] = { { passDefines[pass], "1" }, { nullptr, nullptr } };
    const bool cacheable = OnlyEngineIncludes(source);
    const fs::path cachePath = cacheable ? ShaderCachePath(source, std::string("particle ps_5_0 ") + passDefines[pass]) : fs::path();
    std::vector<char> cached;
    if (cacheable && ReadCachedShader(cachePath, cached)
        && SUCCEEDED(Render::GetDevice()->CreatePixelShader(cached.data(), cached.size(), nullptr, m_particleShaders[pass].GetAddressOf())))
    {
        return m_particleShaders[pass].Get();
    }
    std::vector<fs::path> files;
    IncludeHandler includes(m_path.parent_path(), files);
    const std::string sourceName = m_path.string();
    Microsoft::WRL::ComPtr<ID3DBlob> code;
    Microsoft::WRL::ComPtr<ID3DBlob> errors;
    if (FAILED(D3DCompile(source.data(), source.size(), sourceName.c_str(), defines, &includes, "PSMain", "ps_5_0",
        D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors)) || !code)
    {
        Logger::Error("Particle shader {} ({}) doesn't compile:\n{}", GetFilename(), passDefines[pass], BlobText(errors.Get()));
        return nullptr;
    }
    Render::GetDevice()->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, m_particleShaders[pass].GetAddressOf());
    if (cacheable)
    {
        WriteCachedShader(cachePath, code->GetBufferPointer(), code->GetBufferSize());
    }
    return m_particleShaders[pass].Get();
}

bool Shader::CompileShadow()
{
    m_shadowPixelShader.Reset();
    std::string source;
    if (!ReadText(m_path, source) || source.find("SPECTRAL_SHADOW") == std::string::npos)
    {
        return false;
    }
    const char* pixelEntry = DeclaresFunction(source, "PSMain") || !DeclaresFunction(source, "main") ? "PSMain" : "main";
    std::vector<fs::path> files;
    IncludeHandler includes(m_path.parent_path(), files);
    const D3D_SHADER_MACRO defines[] = { { "SPECTRAL_SHADOW", "1" }, { nullptr, nullptr } };
    const std::string sourceName = m_path.string();
    Microsoft::WRL::ComPtr<ID3DBlob> code;
    Microsoft::WRL::ComPtr<ID3DBlob> errors;
    if (FAILED(D3DCompile(source.data(), source.size(), sourceName.c_str(), defines, &includes, pixelEntry, "ps_5_0",
        D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors)) || !code)
    {
        Logger::Warning("Shader {} (shadow variant) doesn't compile, shadows use the normal pixel stage:\n{}", GetFilename(), BlobText(errors.Get()));
        return false;
    }
    // The material binds textures where the normal variant has them: a texture that moved means the normal stage
    Microsoft::WRL::ComPtr<ID3D11ShaderReflection> reflection;
    if (FAILED(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_ID3D11ShaderReflection, reinterpret_cast<void**>(reflection.GetAddressOf()))))
    {
        return false;
    }
    D3D11_SHADER_DESC shaderDesc{};
    reflection->GetDesc(&shaderDesc);
    for (UINT i = 0; i < shaderDesc.BoundResources; i++)
    {
        D3D11_SHADER_INPUT_BIND_DESC bind{};
        reflection->GetResourceBindingDesc(i, &bind);
        if (bind.Type != D3D_SIT_TEXTURE || bind.BindPoint >= 32)
        {
            continue;
        }
        auto it = std::find_if(m_textures.begin(), m_textures.end(), [&](const TextureSlot& slot) { return slot.Name == bind.Name; });
        if (it == m_textures.end() || it->PixelSlot != static_cast<int>(bind.BindPoint))
        {
            return false;
        }
    }
    Microsoft::WRL::ComPtr<ID3D11PixelShader> pixelShader;
    if (FAILED(Render::GetDevice()->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &pixelShader)))
    {
        return false;
    }
    m_shadowPixelShader = pixelShader;
    return true;
}

bool Shader::CompileTransparent()
{
    std::string source;
    if (!ReadText(m_path, source))
    {
        return false;
    }
    const char* pixelEntry = DeclaresFunction(source, "PSMain") || !DeclaresFunction(source, "main") ? "PSMain" : "main";
    std::vector<fs::path> files;
    IncludeHandler includes(m_path.parent_path(), files);
    const D3D_SHADER_MACRO defines[] = { { "SPECTRAL_TRANSPARENT", "1" }, { nullptr, nullptr } };
    const std::string sourceName = m_path.string();
    Microsoft::WRL::ComPtr<ID3DBlob> code;
    Microsoft::WRL::ComPtr<ID3DBlob> errors;
    const HRESULT hr = D3DCompile(source.data(), source.size(), sourceName.c_str(), defines, &includes, pixelEntry, "ps_5_0",
        D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);

    auto fail = [&](const std::string& message)
    {
        m_transparentError = message;
        Logger::Error("Shader {} (transparent):\n{}", GetFilename(), message);
        return false;
    };
    if (FAILED(hr) || !code)
    {
        const std::string text = BlobText(errors.Get());
        return fail(text.empty() ? "Compile failed" : text);
    }

    Microsoft::WRL::ComPtr<ID3D11ShaderReflection> reflection;
    if (FAILED(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_ID3D11ShaderReflection, reinterpret_cast<void**>(reflection.GetAddressOf()))))
    {
        return fail("Could not reflect the transparent variant");
    }
    // uint4 is the G-buffer's format, a transparent surface returns a color
    D3D11_SIGNATURE_PARAMETER_DESC output{};
    if (SUCCEEDED(reflection->GetOutputParameterDesc(0, &output)) && output.ComponentType != D3D_REGISTER_COMPONENT_FLOAT32)
    {
        return fail(std::string(pixelEntry) + " returns uint4. Return SurfaceOutput so it also works on transparent materials");
    }
    // The material binds textures where the opaque variant has them
    D3D11_SHADER_DESC shaderDesc{};
    reflection->GetDesc(&shaderDesc);
    for (UINT i = 0; i < shaderDesc.BoundResources; i++)
    {
        D3D11_SHADER_INPUT_BIND_DESC bind{};
        reflection->GetResourceBindingDesc(i, &bind);
        if (bind.Type != D3D_SIT_TEXTURE || bind.BindPoint >= 32)
        {
            continue; // The lighting's own resources are from t32 up
        }
        auto it = std::find_if(m_textures.begin(), m_textures.end(), [&](const TextureSlot& slot) { return slot.Name == bind.Name; });
        if (it != m_textures.end() && it->PixelSlot >= 0 && it->PixelSlot != static_cast<int>(bind.BindPoint))
        {
            return fail(std::string(bind.Name) + " moved to another register in the transparent variant, give it one: register(t" + std::to_string(it->PixelSlot) + ")");
        }
    }

    Microsoft::WRL::ComPtr<ID3D11PixelShader> pixelShader;
    if (FAILED(Render::GetDevice()->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &pixelShader)))
    {
        return fail("CreatePixelShader failed");
    }
    m_transparentPixelShader = pixelShader;
    m_transparentError.clear();
    return true;
}

bool Shader::ChangedOnDisk() const
{
    for (const auto& [path, writeTime] : m_dependencies)
    {
        std::error_code error;
        const auto current = fs::last_write_time(path, error);
        // Missing for a moment while an editor replaces the file, checked again next time
        if (!error && current != writeTime)
        {
            return true;
        }
    }
    return false;
}

void Shader::HotReload()
{
    static auto nextCheck = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    if (now < nextCheck)
    {
        return;
    }
    nextCheck = now + std::chrono::milliseconds(250);

    for (const std::shared_ptr<Shader>& shader : ResourceManager::GetInstance()->GetResources<Shader>())
    {
        if (shader && shader->ChangedOnDisk())
        {
            shader->Compile();
        }
    }
}

namespace
{
    // Leaves the file alone (and its write time) when it already has the text
    void WriteIfChanged(const fs::path& path, const std::string& text)
    {
        std::string existing;
        if (ReadText(path, existing) && existing == text)
        {
            return;
        }
        std::ofstream file(path, std::ios::binary);
        if (!file.is_open())
        {
            Logger::Warning("Could not write {}", path.string());
            return;
        }
        file << text;
    }

    // The JSON object in the file, an empty one when it is missing or can't be read
    void ReadJsonObject(const fs::path& path, rapidjson::Document& document)
    {
        std::string text;
        if (ReadText(path, text))
        {
            document.Parse(text.c_str());
        }
        if (document.HasParseError() || !document.IsObject())
        {
            if (!text.empty())
            {
                Logger::Warning("{} isn't a JSON object, it is replaced", path.string());
            }
            document.SetObject();
        }
    }

    // Adds the strings that aren't in the array yet (named member of the object, created when missing)
    void AddToArray(rapidjson::Document& document, const char* name, const std::vector<std::string>& values)
    {
        auto& allocator = document.GetAllocator();
        if (!document.HasMember(name) || !document[name].IsArray())
        {
            document.RemoveMember(name);
            document.AddMember(rapidjson::Value(name, allocator), rapidjson::Value(rapidjson::kArrayType), allocator);
        }
        rapidjson::Value& array = document[name];
        for (const std::string& value : values)
        {
            bool found = false;
            for (const auto& entry : array.GetArray())
            {
                found |= entry.IsString() && _stricmp(entry.GetString(), value.c_str()) == 0;
            }
            if (!found)
            {
                array.PushBack(rapidjson::Value(value.c_str(), allocator), allocator);
            }
        }
    }

    std::string ToJsonText(const rapidjson::Document& document)
    {
        rapidjson::StringBuffer buffer;
        rapidjson::PrettyWriter<rapidjson::StringBuffer> writer(buffer);
        writer.SetIndent(' ', 4);
        document.Accept(writer);
        return std::string(buffer.GetString()) + "\n";
    }
}

void Shader::WriteEditorSupportFiles()
{
    const fs::path project = IOManager::ProjectDirectory;
    std::error_code error;
    if (project.empty() || !fs::is_directory(project, error))
    {
        return;
    }

    // The header shaders include. Absolute paths below: HLSL Tools doesn't document what relative ones are relative to
    const fs::path headerFolder = project / ".vscode" / "hlsl";
    fs::create_directories(headerFolder, error);
    WriteIfChanged(headerFolder / "Spectral.hlsli", std::string(
        "// Generated by Spectral for VS Code IntelliSense (HLSL Tools). The engine compiles shaders with its built-in\n"
        "// copy of this file, edits here change nothing and are replaced when the project is opened.\n") + EngineHeader());
    WriteIfChanged(headerFolder / "SpectralTerrain.hlsli", std::string(
        "// Generated by Spectral for VS Code IntelliSense (HLSL Tools). The engine compiles shaders with its built-in\n"
        "// copy of this file, edits here change nothing and are replaced when the project is opened.\n") + TerrainHeader());

    // HLSL Tools reads shadertoolsconfig.json from the shader's folder and every parent folder
    const fs::path configPath = project / "shadertoolsconfig.json";
    rapidjson::Document config;
    ReadJsonObject(configPath, config);
    AddToArray(config, "hlsl.additionalIncludeDirectories", {
        headerFolder.lexically_normal().make_preferred().string(),
        // Lighting.hlsli and what it includes, for code under #ifdef SPECTRAL_TRANSPARENT
        (IOManager::ExecutableDirectory / "shaders").lexically_normal().make_preferred().string() });
    if (!config.HasMember("hlsl.preprocessorDefinitions"))
    {
        config.AddMember("hlsl.preprocessorDefinitions", rapidjson::Value(rapidjson::kObjectType), config.GetAllocator());
    }
    WriteIfChanged(configPath, ToJsonText(config));

    const fs::path extensionsPath = project / ".vscode" / "extensions.json";
    rapidjson::Document extensions;
    ReadJsonObject(extensionsPath, extensions);
    AddToArray(extensions, "recommendations", { "TimGJones.hlsltools" });
    WriteIfChanged(extensionsPath, ToJsonText(extensions));
}

Microsoft::WRL::ComPtr<ID3DBlob> Shader::CompileBuiltIn(const char* source, const char* name, const char* entry, const char* profile, std::string& errors)
{
    std::vector<fs::path> files;
    IncludeHandler includes(IOManager::ExecutableDirectory / "shaders", files);
    Microsoft::WRL::ComPtr<ID3DBlob> code;
    Microsoft::WRL::ComPtr<ID3DBlob> messages;
    const HRESULT hr = D3DCompile(source, strlen(source), name, nullptr, &includes, entry, profile, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &messages);
    if (FAILED(hr) || !code)
    {
        errors = BlobText(messages.Get());
        if (errors.empty())
        {
            errors = "Compile failed";
        }
        return nullptr;
    }
    return code;
}

const char* Shader::EngineHeader()
{
    // Several raw strings, each under MSVC's 16 KB string literal limit
    static const std::string header = std::string(R"HLSL(// Spectral.hlsli: built into the engine, see Docs/Shaders.md
#ifndef SPECTRAL_HLSLI
#define SPECTRAL_HLSLI

// PSMain returns SurfaceOutput: the G-buffer (uint4) on opaque materials. Transparent and additive materials compile the
// file again with SPECTRAL_TRANSPARENT, SurfaceOutput is the lit color then (float4) and the engine's lighting is here
#ifdef SPECTRAL_TRANSPARENT
#define LIGHTING_FORWARD
#include "Lighting.hlsli"
#define SurfaceOutput float4
#else
#define SurfaceOutput uint4
#endif

// A mesh vertex with its instance's world matrix, the input of VSMain
struct VSInput
{
    float3 position : POSITION;    // Object space
    float4 color : COLOR;
    float2 textureUV : TEXCOORD;
    float3 normal : NORMAL;
    float3 tangent : TANGENT;
    row_major float4x4 transform : Transform; // Object to world
};

// What VSMain returns and PSMain receives (world space)
struct PSInput
{
    float4 position : SV_POSITION; // Pixel position in xy
    half4 color : COLOR;           // Vertex color
    float3 worldPos : TEXCOORD0;
    float3 normal : TEXCOORD1;
    float3 tangent : TEXCOORD2;
    float3 binormal : TEXCOORD3;
    float2 texcoord : TEXCOORD4;   // The mesh's UV, MaterialUV applies the material's tiling
    float3 objectPos : TEXCOORD5;  // Object space: the mesh's vertex position before the transform (see BoundsUVW)
    float3 objectNormal : TEXCOORD6;
    nointerpolation float3 objectOrigin : TEXCOORD7; // World position of the object's pivot
    nointerpolation float3 objectScale : TEXCOORD8;  // The object's scale per axis
};

SamplerState DefaultSampler : register(s0); // Wrapping, anisotropic (16x), point filtered when the material turns off Linear Filtering
SamplerState ClampSampler : register(s3);
SamplerState PointSampler : register(s4);

#ifdef SPECTRAL_TRANSPARENT
// The lighting's constants have the camera (and ViewProjection)
#define CameraPosition float4(cameraPosition, 1.0)
#else
cbuffer SpectralCamera : register(b0)
{
    float4x4 ViewProjection;
    float4 CameraPosition;
};
#endif

// The material's standard settings (Color, Roughness, ... in the material editor) and the time
cbuffer SpectralMaterial : register(b1)
{
    float4 MaterialColor;
    float MaterialRoughness;
    float MaterialMetallic;
    float TexelDensity;
    float Time;          // Seconds since the engine started
    float2 UVOffset;
    float WorldSpaceUV;  // 1 = planar projection from world space
    float DitheredAlpha; // 1 = alpha as a dither pattern, 0 = alpha under 0.1 is cut out
    float3 MeshBoundsMin; // The drawn mesh's bounding box in object space (input.objectPos), see BoundsUVW
    float SpectralPad0;
    float3 MeshBoundsMax;
    float SpectralPad1;
    float2 SpectralViewSize; // Pixels of the view being drawn, use ScreenSize()
    float2 SpectralPad2;
    // The scene's wind and weather (Scene Settings > Wind and Weather), see the Vegetation helpers
    float4 WindParams;    // xy = direction the wind blows to (world xz), z = strength (0 calm, 1 breeze, 3 storm), w = gustiness
    float4 WeatherParams; // x = wetness (rain), y = snow cover, z = wind time (seconds, faster in strong wind), w = LOD bias
    float4 ViewerPosition; // xyz = the main camera, also while shadow maps are drawn (pick LODs by it, not CameraPosition)
};

// What the lighting pass needs for a pixel. Normal is in world space
struct Surface
{
    float3 Albedo;
    float Alpha;
    float3 Normal;
    float Roughness;
    float Metallic;
    float AO;
    float3 Emission; // Light added on top, not lit (transparent and additive materials only, the G-buffer has no room)
    // Reflection of what is on screen, premultiplied: rgb = color * confidence, a = confidence (ScreenSpaceReflection).
    // Replaces that share of the environment reflection (probes, sky). Transparent and additive materials only
    float4 Reflection;
    // How much of the reflected light (environment and Reflection) the surface shows, -1 = the engine's own Fresnel.
    // Set it to your own Fresnel term for water and glass. Transparent and additive materials only
    float ReflectionAmount;
};

// World space position to SV_POSITION. Call it again after moving output.worldPos in VSMain
float4 WorldToClip(float3 worldPos)
{
    return mul(float4(worldPos, 1.0), ViewProjection);
}

// What the engine's vertex shader does: world space position, normal, tangent and binormal, the mesh's UV
PSInput DefaultVertex(VSInput input)
{
    PSInput output;
    output.worldPos = mul(float4(input.position, 1.0), input.transform).xyz;
    output.position = WorldToClip(output.worldPos);
    float3x3 normalMatrix = (float3x3) input.transform;
    output.normal = normalize(mul(input.normal, normalMatrix));
    output.tangent = normalize(mul(input.tangent, normalMatrix));
    output.binormal = normalize(cross(output.normal, output.tangent));
    output.texcoord = input.textureUV;
    output.color = input.color;
    output.objectPos = input.position;
    output.objectNormal = input.normal;
    output.objectOrigin = input.transform[3].xyz;
    output.objectScale = float3(length(input.transform[0].xyz), length(input.transform[1].xyz), length(input.transform[2].xyz));
    return output;
}

// The material's settings with the mesh normal
Surface DefaultSurface(PSInput input)
{
    Surface s;
    s.Albedo = MaterialColor.rgb;
    s.Alpha = MaterialColor.a;
    s.Normal = normalize(input.normal);
    s.Roughness = MaterialRoughness;
    s.Metallic = MaterialMetallic;
    s.AO = 1.0;
    s.Emission = 0.0;
    s.Reflection = 0.0;
    s.ReflectionAmount = -1.0;
    return s;
}

// Texture coordinates with the material's Texel Density, World Space UV and UV Offset
float2 MaterialUV(PSInput input)
{
    float2 uv = input.texcoord * TexelDensity;
    if (WorldSpaceUV > 0.5)
    {
        float3 n = abs(normalize(input.normal));
        if (n.y >= n.x && n.y >= n.z)
            uv = input.worldPos.xz * TexelDensity;
        else if (n.x >= n.z)
            uv = input.worldPos.zy * TexelDensity;
        else
            uv = input.worldPos.xy * TexelDensity;
    }
    return uv + UVOffset;
}

// A normal map sample (0..1) to a tangent space normal. Two channel maps (BC5) get z rebuilt
float3 UnpackNormal(float4 normalSample)
{
    float3 n = normalSample.xyz * 2.0 - 1.0;
    if (n.z <= -0.999)
        n.z = sqrt(saturate(1.0 - dot(n.xy, n.xy)));
    return normalize(n);
}

// Tangent space normal to world space
float3 TangentToWorld(PSInput input, float3 tangentNormal)
{
    float3 normal = normalize(input.normal);
    float3 tangent = normalize(input.tangent);
    float3 binormal = normalize(cross(normal, tangent));
    return normalize(mul(tangentNormal, float3x3(tangent, binormal, normal)));
}

// Sampled normal map to world space normal
float3 SampleNormalMap(Texture2D normalMap, PSInput input, float2 uv)
{
    return TangentToWorld(input, UnpackNormal(normalMap.Sample(DefaultSampler, uv)));
}

float3 ViewDirection(PSInput input)
{
    return normalize(CameraPosition.xyz - input.worldPos);
}

// ---- The opaque scene behind a transparent surface (water depth, soft edges, foam). Only transparent and additive
// materials can read it, on opaque ones (where the depth is being written) these say "far away" (SCENE_FAR)
#define SCENE_FAR 100000.0

// Size of the view in pixels (SV_POSITION's units)
float2 ScreenSize()
{
#ifdef SPECTRAL_TRANSPARENT
    return depthParameters.zw;
#else
    return SpectralViewSize;
#endif
}

// World position of the opaque surface seen through this pixel. Sky: SCENE_FAR along the view ray
float3 SceneBehindPosition(PSInput input)
{
#ifdef SPECTRAL_TRANSPARENT
    float3 position;
    if (SceneWorldPositionAt(input.position.xy, position))
        return position;
#endif
    return input.worldPos - normalize(CameraPosition.xyz - input.worldPos) * SCENE_FAR;
}

// Distance from this surface to the opaque one behind it, along the view ray: how much water you look through
float DistanceToSceneBehind(PSInput input)
{
    return distance(SceneBehindPosition(input), input.worldPos);
}

// How far below this surface the opaque one behind it is, straight down in world space: the water's depth here
float DepthBelow(PSInput input)
{
    return input.worldPos.y - SceneBehindPosition(input).y;
}

// The lit opaque scene (HDR, linear) seen through this pixel, moved by offset pixels for refraction. Where the moved
// point is in front of this surface (an object sticking out of the water) the unmoved one is used, so nothing above
// the surface bleeds into it. position = that scene point's world position (SCENE_FAR away for sky). Put the result in
// Surface.Emission with Alpha = 1 to replace the background with your own (absorbed, refracted) version of it.
// Opaque materials: black, SCENE_FAR
float3 SceneBehindColor(PSInput input, float2 offset, out float3 position)
{
#ifdef SPECTRAL_TRANSPARENT
    const float2 size = depthParameters.zw;
    float2 pixel = clamp(input.position.xy + offset, 0.5, size - 0.5);
    const float surfaceDistance = distance(CameraPosition.xyz, input.worldPos);
    bool hit = SceneWorldPositionAt(pixel, position);
    if (hit && distance(CameraPosition.xyz, position) < surfaceDistance)
    {
        pixel = input.position.xy;
        hit = SceneWorldPositionAt(pixel, position);
    }
    if (!hit)
        position = input.worldPos - normalize(CameraPosition.xyz - input.worldPos) * SCENE_FAR;
    return SceneColorAt(pixel);
#else
    position = input.worldPos - normalize(CameraPosition.xyz - input.worldPos) * SCENE_FAR;
    return 0.0;
#endif
}

// Screen space reflection of the opaque scene: marches the mirrored view ray (around normal) up to maxDistance meters
// through the scene's depth. rgb = reflected color * confidence, a = confidence (0 where the ray leaves the screen,
// goes into the sky or finds nothing). Put it in Surface.Reflection, the environment reflection fills the rest.
// Opaque materials: 0
float4 ScreenSpaceReflection(PSInput input, float3 normal, float maxDistance)
{
#ifdef SPECTRAL_TRANSPARENT
    const float3 direction = reflect(normalize(input.worldPos - CameraPosition.xyz), normalize(normal));
    const float2 size = ScreenSize();
    const int Steps = 48;
    float previous = 0.0;
    [loop]
    for (int i = 1; i <= Steps; i++)
    {
        // Steps grow with the distance, fine close to the surface
        const float t = maxDistance * (float) (i * i) / (float) (Steps * Steps);
        const float3 position = input.worldPos + direction * t;
        const float4 clip = WorldToClip(position);
        if (clip.w <= 0.0001)
            break;
        const float2 ndc = clip.xy / clip.w;
        if (any(abs(ndc) > 1.0))
            break;
        float2 pixel = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5) * size;
        float3 scene;
        const bool hit = SceneWorldPositionAt(pixel, scene);
        const float rayDistance = distance(CameraPosition.xyz, position);
        const float sceneDistance = hit ? distance(CameraPosition.xyz, scene) : SCENE_FAR;
        // Behind the scene, but not far behind (passing behind an object is not a hit)
        if (rayDistance > sceneDistance && rayDistance - sceneDistance < (t - previous) * 1.5 + 0.1)
        {
            // Refine between the last two steps
            float low = previous;
            float high = t;
            [unroll]
            for (int j = 0; j < 5; j++)
            {
                const float middle = (low + high) * 0.5;
                const float3 p = input.worldPos + direction * middle;
                const float4 c = WorldToClip(p);
                const float2 m = float2(c.x / c.w * 0.5 + 0.5, 0.5 - c.y / c.w * 0.5) * size;
                float3 s;
                const bool h = SceneWorldPositionAt(m, s);
                if (h && distance(CameraPosition.xyz, p) > distance(CameraPosition.xyz, s))
                {
                    high = middle;
                    pixel = m;
                }
                else
                {
                    low = middle;
                }
            }
            // Fade towards the screen's edges and the end of the ray
            const float2 border = min(pixel, size - pixel) / (size.y * 0.08);
            const float confidence = saturate(min(border.x, border.y)) * (1.0 - (float) (i * i) / (float) (Steps * Steps));
            return float4(SceneColorAt(pixel) * confidence, confidence);
        }
        previous = t;
    }
#endif
    return 0.0;
}

float SpectralDitherThreshold(float2 pixel)
{
    static const float bayer[16] =
    {
         0.0,  8.0,  2.0, 10.0,
        12.0,  4.0, 14.0,  6.0,
         3.0, 11.0,  1.0,  9.0,
        15.0,  7.0, 13.0,  5.0
    };
    const uint2 cell = uint2(pixel) % 4;
    return (bayer[cell.y * 4 + cell.x] + 0.5) / 16.0;
}

float2 SpectralOctWrap(float2 v)
{
    return (1.0 - abs(v.yx)) * (v.xy >= 0.0 ? 1.0 : -1.0);
}

float2 SpectralEncodeNormal(float3 n)
{
    n /= (abs(n.x) + abs(n.y) + abs(n.z));
    n.xy = n.z >= 0.0 ? n.xy : SpectralOctWrap(n.xy);
    return n.xy * 0.5 + 0.5;
}

#ifdef SPECTRAL_TRANSPARENT
// Transparent and additive materials: the surface lit like the G-buffer's pixels. Premultiplied, reflections stay at
// full strength however clear the surface is. Back faces (two sided materials) are lit from their side
SurfaceOutput WriteSurface(PSInput input, Surface s)
{
    float3 normal = normalize(s.Normal);
    if (dot(input.normal, ViewDirection(input)) < 0.0)
        normal = -normal;
    const float alpha = saturate(s.Alpha);
    LitColor lit = ShadeSurface(input.worldPos, normal, pow(saturate(s.Albedo), 2.2), saturate(s.Roughness), saturate(s.Metallic), saturate(s.AO), 1.0, s.Reflection, false);
    const float3 specular = s.ReflectionAmount >= 0.0 ? lit.Environment * s.ReflectionAmount : lit.Specular;
    return float4(lit.Diffuse * alpha + specular + s.Emission, alpha);
}
#else
#ifdef SPECTRAL_TERRAIN
// SpectralTerrain.hlsli: cuts the terrain's holes and draws the editor's brush
void SpectralTerrainClipAndOverlay(PSInput input, inout Surface s);
#endif
// Packs the surface into the G-buffer. Return it from PSMain: `return WriteSurface(input, s);`
SurfaceOutput WriteSurface(PSInput input, Surface s)
{
#ifdef SPECTRAL_TERRAIN
    SpectralTerrainClipAndOverlay(input, s);
#endif
    if (DitheredAlpha > 0.5)
        clip(s.Alpha - SpectralDitherThreshold(input.position.xy));
    else if (s.Alpha < 0.1)
        discard;

    const float3 albedo = saturate(s.Albedo);
    const float roughness = saturate(s.Roughness);
    const float metallic = 1.0 - saturate(s.Metallic); // The G-buffer stores 1 - metallic
    const float ao = saturate(s.AO);

    uint4 output = 0;
    float2 encodedNormal = SpectralEncodeNormal(normalize(s.Normal)) * 16777215;
    output.x = (uint) encodedNormal.x | ((uint) (roughness * 255.0) << 24);
    output.y = (uint) encodedNormal.y | ((uint) (metallic * 255.0) << 24);
    output.z = (uint) (albedo.x * 255) | ((uint) (albedo.y * 255) << 8) | ((uint) (albedo.z * 255) << 16) | ((uint) (ao * 255.0) << 24);
    output.w = 1;
    return output;
}
#endif
)HLSL")
    + R"HLSL(
// ==== Library: helpers for writing shaders (Docs/Shaders.md, "Library") ====

#ifndef PI
#define PI 3.14159265359
#endif
#define TAU 6.28318530718

// ---- Math

float Remap(float value, float inMin, float inMax, float outMin, float outMax)
{
    return outMin + (value - inMin) * (outMax - outMin) / (inMax - inMin);
}
float2 Remap(float2 value, float2 inMin, float2 inMax, float2 outMin, float2 outMax)
{
    return outMin + (value - inMin) * (outMax - outMin) / (inMax - inMin);
}
float3 Remap(float3 value, float3 inMin, float3 inMax, float3 outMin, float3 outMax)
{
    return outMin + (value - inMin) * (outMax - outMin) / (inMax - inMin);
}

// Where value is between a (0) and b (1), not clamped
float InverseLerp(float a, float b, float value)
{
    return (value - a) / (b - a);
}
float3 InverseLerp(float3 a, float3 b, float3 value)
{
    return (value - a) / (b - a);
}

// smoothstep with a flat start and end (no visible kink where it meets 0 and 1)
float Smootherstep(float edge0, float edge1, float x)
{
    const float t = saturate((x - edge0) / (edge1 - edge0));
    return t * t * t * (t * (t * 6.0 - 15.0) + 10.0);
}

// Counter-clockwise by angle (radians)
float2 Rotate2D(float2 p, float angle)
{
    float s, c;
    sincos(angle, s, c);
    return float2(c * p.x - s * p.y, s * p.x + c * p.y);
}

// p rotated around axis (through the origin) by angle radians
float3 RotateAroundAxis(float3 p, float3 axis, float angle)
{
    axis = normalize(axis);
    float s, c;
    sincos(angle, s, c);
    return p * c + cross(axis, p) * s + axis * dot(axis, p) * (1.0 - c);
}

// ---- Random. HashNM: N random 0..1 values from M inputs, the same inputs always give the same values

float Hash11(float p)
{
    p = frac(p * 0.1031);
    p *= p + 33.33;
    p *= p + p;
    return frac(p);
}
float Hash12(float2 p)
{
    float3 p3 = frac(p.xyx * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return frac((p3.x + p3.y) * p3.z);
}
float Hash13(float3 p3)
{
    p3 = frac(p3 * 0.1031);
    p3 += dot(p3, p3.zyx + 31.32);
    return frac((p3.x + p3.y) * p3.z);
}
float2 Hash22(float2 p)
{
    float3 p3 = frac(p.xyx * float3(0.1031, 0.1030, 0.0973));
    p3 += dot(p3, p3.yzx + 33.33);
    return frac((p3.xx + p3.yz) * p3.zy);
}
float3 Hash33(float3 p3)
{
    p3 = frac(p3 * float3(0.1031, 0.1030, 0.0973));
    p3 += dot(p3, p3.yxz + 33.33);
    return frac((p3.xxy + p3.yxx) * p3.zyx);
}

// ---- Noise. All return about 0..1. Scale p for the feature size, add Time to animate

// Smooth random values between grid points (blobby)
float ValueNoise(float2 p)
{
    const float2 i = floor(p);
    const float2 f = frac(p);
    const float2 u = f * f * (3.0 - 2.0 * f);
    const float a = Hash12(i);
    const float b = Hash12(i + float2(1.0, 0.0));
    const float c = Hash12(i + float2(0.0, 1.0));
    const float d = Hash12(i + float2(1.0, 1.0));
    return lerp(lerp(a, b, u.x), lerp(c, d, u.x), u.y);
}
float ValueNoise(float3 p)
{
    const float3 i = floor(p);
    const float3 f = frac(p);
    const float3 u = f * f * (3.0 - 2.0 * f);
    float n[8];
    [unroll]
    for (int k = 0; k < 8; k++)
    {
        n[k] = Hash13(i + float3(k & 1, (k >> 1) & 1, (k >> 2) & 1));
    }
    return lerp(lerp(lerp(n[0], n[1], u.x), lerp(n[2], n[3], u.x), u.y),
                lerp(lerp(n[4], n[5], u.x), lerp(n[6], n[7], u.x), u.y), u.z);
}

// Perlin style gradient noise: smoother and less grid-like than ValueNoise
float GradientNoise(float2 p)
{
    const float2 i = floor(p);
    const float2 f = frac(p);
    const float2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    float n[4];
    [unroll]
    for (int k = 0; k < 4; k++)
    {
        const float2 o = float2(k & 1, k >> 1);
        n[k] = dot(normalize(Hash22(i + o) * 2.0 - 1.0 + 1e-6), f - o);
    }
    return lerp(lerp(n[0], n[1], u.x), lerp(n[2], n[3], u.x), u.y) * 0.7071 + 0.5;
}
float GradientNoise(float3 p)
{
    const float3 i = floor(p);
    const float3 f = frac(p);
    const float3 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    float n[8];
    [unroll]
    for (int k = 0; k < 8; k++)
    {
        const float3 o = float3(k & 1, (k >> 1) & 1, (k >> 2) & 1);
        n[k] = dot(normalize(Hash33(i + o) * 2.0 - 1.0 + 1e-6), f - o);
    }
    return lerp(lerp(lerp(n[0], n[1], u.x), lerp(n[2], n[3], u.x), u.y),
                lerp(lerp(n[4], n[5], u.x), lerp(n[6], n[7], u.x), u.y), u.z) * 0.577 + 0.5;
}

// Fractal (fBm) noise: octaves layers of GradientNoise, each with twice the detail and half the strength. Clouds, dirt
float FractalNoise(float2 p, int octaves)
{
    float sum = 0.0;
    float amplitude = 0.5;
    float total = 0.0;
    [loop]
    for (int i = 0; i < octaves; i++)
    {
        sum += GradientNoise(p) * amplitude;
        total += amplitude;
        p = p * 2.03 + 17.31;
        amplitude *= 0.5;
    }
    return sum / max(total, 1e-5);
}
float FractalNoise(float3 p, int octaves)
{
    float sum = 0.0;
    float amplitude = 0.5;
    float total = 0.0;
    [loop]
    for (int i = 0; i < octaves; i++)
    {
        sum += GradientNoise(p) * amplitude;
        total += amplitude;
        p = p * 2.03 + 17.31;
        amplitude *= 0.5;
    }
    return sum / max(total, 1e-5);
}

// Fractal noise of sharp ridges (1 on the ridge lines): mountains, veins, lightning, caustics
float RidgedNoise(float2 p, int octaves)
{
    float sum = 0.0;
    float amplitude = 0.5;
    float total = 0.0;
    [loop]
    for (int i = 0; i < octaves; i++)
    {
        const float ridge = 1.0 - abs(GradientNoise(p) * 2.0 - 1.0);
        sum += ridge * ridge * amplitude;
        total += amplitude;
        p = p * 2.03 + 17.31;
        amplitude *= 0.5;
    }
    return sum / max(total, 1e-5);
}
float RidgedNoise(float3 p, int octaves)
{
    float sum = 0.0;
    float amplitude = 0.5;
    float total = 0.0;
    [loop]
    for (int i = 0; i < octaves; i++)
    {
        const float ridge = 1.0 - abs(GradientNoise(p) * 2.0 - 1.0);
        sum += ridge * ridge * amplitude;
        total += amplitude;
        p = p * 2.03 + 17.31;
        amplitude *= 0.5;
    }
    return sum / max(total, 1e-5);
}

// Cellular (Voronoi / Worley) noise: the distance to the closest of one random point per cell. cell = a random 0..1
// value per cell (color cells with it), edge = F2 - F1, 0 on the borders between cells (cracks, tiles, scales)
float Voronoi(float2 p, out float cell, out float edge)
{
    const float2 i = floor(p);
    const float2 f = frac(p);
    float f1 = 8.0;
    float f2 = 8.0;
    float2 closest = i;
    [unroll]
    for (int y = -1; y <= 1; y++)
    {
        [unroll]
        for (int x = -1; x <= 1; x++)
        {
            const float2 o = float2(x, y);
            const float d = length(o + Hash22(i + o) - f);
            if (d < f1)
            {
                f2 = f1;
                f1 = d;
                closest = i + o;
            }
            else if (d < f2)
            {
                f2 = d;
            }
        }
    }
    cell = Hash12(closest + 71.7);
    edge = f2 - f1;
    return f1;
}
float Voronoi(float2 p)
{
    float cell, edge;
    return Voronoi(p, cell, edge);
}
float Voronoi(float3 p, out float cell, out float edge)
{
    const float3 i = floor(p);
    const float3 f = frac(p);
    float f1 = 8.0;
    float f2 = 8.0;
    float3 closest = i;
    [unroll]
    for (int z = -1; z <= 1; z++)
    {
        [unroll]
        for (int y = -1; y <= 1; y++)
        {
            [unroll]
            for (int x = -1; x <= 1; x++)
            {
                const float3 o = float3(x, y, z);
                const float d = length(o + Hash33(i + o) - f);
                if (d < f1)
                {
                    f2 = f1;
                    f1 = d;
                    closest = i + o;
                }
                else if (d < f2)
                {
                    f2 = d;
                }
            }
        }
    }
    cell = Hash13(closest + 71.7);
    edge = f2 - f1;
    return f1;
}
float Voronoi(float3 p)
{
    float cell, edge;
    return Voronoi(p, cell, edge);
}

// ---- Mesh bounds and object space. input.objectPos / objectNormal are the mesh's vertex data before the object's
// transform, so patterns made from them stick to the object when it moves, turns or scales. MeshBoundsMin/Max is the
// drawn mesh's box in that space (a model made of several meshes: each mesh's own box)

float3 MeshBoundsSize()
{
    return max(MeshBoundsMax - MeshBoundsMin, 1e-5);
}

float3 MeshBoundsCenter()
{
    return (MeshBoundsMin + MeshBoundsMax) * 0.5;
}

// Object space position to 0..1 inside the mesh's box: 0 = the min corner, 1 = the max corner on each axis
float3 BoundsUVW(float3 objectPos)
{
    return (objectPos - MeshBoundsMin) / MeshBoundsSize();
}
float3 BoundsUVW(PSInput input)
{
    return BoundsUVW(input.objectPos);
}

// 0 at the bottom of the mesh, 1 at its top: gradients, snow on top, dirt at the base, wind weight in VSMain
float BoundsHeight(PSInput input)
{
    return saturate(BoundsUVW(input).y);
}

// Box mapping: 0..1 UV across the side of the mesh's box the surface faces most (object space, follows the object).
// Stretched by the box's proportions, BoxProjectUV keeps texels square
float2 BoundsBoxUV(PSInput input)
{
    const float3 uvw = BoundsUVW(input);
    const float3 n = abs(input.objectNormal);
    if (n.y >= n.x && n.y >= n.z)
        return uvw.xz;
    if (n.x >= n.z)
        return uvw.zy;
    return uvw.xy;
}

// Signed distance from the mesh's box surface in object units, negative inside: edge glow, fade toward the bounds
float BoundsDistance(float3 objectPos)
{
    const float3 q = abs(objectPos - MeshBoundsCenter()) - MeshBoundsSize() * 0.5;
    return length(max(q, 0.0)) + min(max(q.x, max(q.y, q.z)), 0.0);
}

// Planar projection along the axis the normal points at most, scale = repeats per unit. Works in world space
// (input.worldPos, input.normal) or object space (input.objectPos, input.objectNormal)
float2 BoxProjectUV(float3 position, float3 normal, float scale)
{
    const float3 n = abs(normal);
    const float2 uv = n.y >= n.x && n.y >= n.z ? position.xz : (n.x >= n.z ? position.zy : position.xy);
    return uv * scale;
}

// A random 0..1 value per object (from its pivot's position): vary color, phase, wear between copies
float ObjectRandom(PSInput input)
{
    return Hash13(floor(input.objectOrigin * 64.0) + 0.5);
}

// In VSMain: the instance transform's pivot, scale and conversions
float3 ObjectOrigin(VSInput input)
{
    return input.transform[3].xyz;
}
float3 ObjectScale(VSInput input)
{
    return float3(length(input.transform[0].xyz), length(input.transform[1].xyz), length(input.transform[2].xyz));
}
float3 ObjectToWorldPosition(VSInput input, float3 objectPos)
{
    return mul(float4(objectPos, 1.0), input.transform).xyz;
}
float3 ObjectToWorldDirection(VSInput input, float3 direction)
{
    return normalize(mul(direction, (float3x3) input.transform));
}
)HLSL"
    + R"HLSL(
// ---- UV

float2 TilingOffset(float2 uv, float2 tiling, float2 offset)
{
    return uv * tiling + offset;
}

// Moves uv by speed units per second
float2 PannerUV(float2 uv, float2 speed)
{
    return uv + speed * Time;
}

float2 RotateUV(float2 uv, float angle, float2 center)
{
    return Rotate2D(uv - center, angle) + center;
}

// x = distance from center, y = angle around it (0..1): radial patterns, circular progress bars, portals
float2 PolarUV(float2 uv, float2 center)
{
    const float2 d = uv - center;
    return float2(length(d), atan2(d.y, d.x) / TAU + 0.5);
}

// Swirls uv around center, more the further away (strength radians per uv unit)
float2 TwirlUV(float2 uv, float2 center, float strength)
{
    const float2 d = uv - center;
    return Rotate2D(d, strength * length(d)) + center;
}

// One frame of a sprite sheet with columns x rows frames, read left to right, top to bottom. frame wraps, use
// Time * framesPerSecond to play it. uv = 0..1 across the frame
float2 FlipbookUV(float2 uv, float columns, float rows, float frame)
{
    const float count = max(columns * rows, 1.0);
    float f = fmod(floor(frame), count);
    if (f < 0.0)
        f += count;
    const float2 cell = float2(fmod(f, columns), floor(f / columns));
    return (uv + cell) / float2(columns, rows);
}

// Direction to equirectangular (latitude / longitude) UV: panoramas, sky domes, planets
float2 SphericalUV(float3 direction)
{
    direction = normalize(direction);
    return float2(atan2(direction.z, direction.x) / TAU + 0.5, acos(clamp(direction.y, -1.0, 1.0)) / PI);
}

// Wrapped around the y axis: x = angle (0..1), y = height. Pass input.objectPos - MeshBoundsCenter() for a mesh
float2 CylindricalUV(float3 position)
{
    return float2(atan2(position.z, position.x) / TAU + 0.5, position.y);
}

// Pixel shader only from here on in this section (screen derivatives)

// World space directions in which uv.x (gradU) and uv.y (gradV) grow, in uv per meter. From screen derivatives, so it
// works on any mesh, with any UV mapping and mirrored UVs (Mikkelsen's surface gradients)
void UVGradients(PSInput input, float2 uv, out float3 gradU, out float3 gradV)
{
    const float3 n = normalize(input.normal);
    const float3 dpdx = ddx(input.worldPos);
    const float3 dpdy = ddy(input.worldPos);
    const float3 r1 = cross(dpdy, n);
    const float3 r2 = cross(n, dpdx);
    const float det = dot(dpdx, r1);
    const float invDet = abs(det) > 1e-20 ? 1.0 / det : 0.0;
    const float2 duvdx = ddx(uv);
    const float2 duvdy = ddy(uv);
    gradU = (r1 * duvdx.x + r2 * duvdy.x) * invDet;
    gradV = (r1 * duvdx.y + r2 * duvdy.y) * invDet;
}

// Parallax mapping: uv shifted so the surface looks height deep where height is 0 (1 = the surface). depth in meters
float2 ParallaxUV(PSInput input, float2 uv, float height, float depth)
{
    float3 gradU, gradV;
    UVGradients(input, uv, gradU, gradV);
    const float3 v = ViewDirection(input);
    const float facing = max(dot(v, normalize(input.normal)), 0.15);
    return uv - float2(dot(v, gradU), dot(v, gradV)) / facing * (1.0 - saturate(height)) * depth;
}

// Parallax occlusion mapping: steps through heightMap's red channel (white = surface, black = depth meters deep) until the
// view ray hits it. Bricks and stones that hide each other. steps 8..32. Sample the other textures with the returned uv
float2 ParallaxOcclusionUV(PSInput input, Texture2D heightMap, float2 uv, float depth, int steps)
{
    float3 gradU, gradV;
    UVGradients(input, uv, gradU, gradV);
    const float3 v = ViewDirection(input);
    const float facing = max(dot(v, normalize(input.normal)), 0.15);
    steps = clamp(steps, 1, 64);
    const float layerStep = 1.0 / steps;
    const float2 shift = -float2(dot(v, gradU), dot(v, gradV)) / facing * depth * layerStep;
    const float2 dx = ddx(uv);
    const float2 dy = ddy(uv);
    float layer = 0.0;
    float2 current = uv;
    float below = 1.0 - heightMap.SampleGrad(DefaultSampler, current, dx, dy).r;
    [loop]
    for (int i = 0; i < steps && layer < below; i++)
    {
        current += shift;
        layer += layerStep;
        below = 1.0 - heightMap.SampleGrad(DefaultSampler, current, dx, dy).r;
    }
    // Between the last two steps, where the ray crossed the height field
    const float2 previous = current - shift;
    const float after = below - layer;
    const float before = (1.0 - heightMap.SampleGrad(DefaultSampler, previous, dx, dy).r) - layer + layerStep;
    const float denominator = after - before;
    const float weight = abs(denominator) > 1e-6 ? saturate(after / denominator) : 0.0;
    return lerp(current, previous, weight);
}

// ---- Triplanar mapping: a texture projected along the three axes and blended by the normal. No UVs needed and no
// stretching on steep faces (terrain, rocks, brushes). scale = repeats per unit, sharpness 1..8 = how hard the blend is.
// World space: input.worldPos / input.normal. Object space (sticks to a moving object): input.objectPos / input.objectNormal

float3 TriplanarWeights(float3 normal, float sharpness)
{
    const float3 w = pow(abs(normalize(normal)), sharpness);
    return w / max(w.x + w.y + w.z, 1e-5);
}

float4 SampleTriplanar(Texture2D tex, float3 position, float3 normal, float scale, float sharpness)
{
    const float3 w = TriplanarWeights(normal, sharpness);
    const float3 p = position * scale;
    return tex.Sample(DefaultSampler, p.zy) * w.x + tex.Sample(DefaultSampler, p.xz) * w.y + tex.Sample(DefaultSampler, p.xy) * w.z;
}

// Triplanar normal map, returns a world space normal (whiteout blend). World space position and normal only
float3 SampleTriplanarNormal(Texture2D normalMap, float3 position, float3 normal, float scale, float sharpness, float strength)
{
    normal = normalize(normal);
    const float3 w = TriplanarWeights(normal, sharpness);
    const float3 p = position * scale;
    float3 nx = UnpackNormal(normalMap.Sample(DefaultSampler, p.zy));
    float3 ny = UnpackNormal(normalMap.Sample(DefaultSampler, p.xz));
    float3 nz = UnpackNormal(normalMap.Sample(DefaultSampler, p.xy));
    nx = float3(nx.xy * strength + normal.zy, abs(nx.z) * normal.x);
    ny = float3(ny.xy * strength + normal.xz, abs(ny.z) * normal.y);
    nz = float3(nz.xy * strength + normal.xy, abs(nz.z) * normal.z);
    return normalize(nx.zyx * w.x + ny.xzy * w.y + nz.xyz * w.z);
}

// ---- Normals

// Scales a tangent space normal's bumps: 0 = flat, 1 = unchanged, 2 = twice as deep
float3 NormalStrength(float3 tangentNormal, float strength)
{
    return normalize(float3(tangentNormal.xy * strength, tangentNormal.z));
}

// Detail normal on top of a base normal (both tangent space, from UnpackNormal): reoriented normal mapping
float3 BlendNormals(float3 base, float3 detail)
{
    const float3 t = base + float3(0.0, 0.0, 1.0);
    const float3 u = detail * float3(-1.0, -1.0, 1.0);
    return normalize(t * dot(t, u) / t.z - u);
}

// World space normal bumped by any height value computed in the shader (noise, a pattern). strength = meters of
// height per unit. Pixel shader only, uses screen derivatives (slightly blocky up close; HeightMapNormal is smoother)
float3 HeightToNormal(PSInput input, float height, float strength)
{
    const float3 n = normalize(input.normal);
    const float3 dpdx = ddx(input.worldPos);
    const float3 dpdy = ddy(input.worldPos);
    const float3 r1 = cross(dpdy, n);
    const float3 r2 = cross(n, dpdx);
    const float det = dot(dpdx, r1);
    const float3 gradient = sign(det) * (ddx(height) * r1 + ddy(height) * r2) * strength;
    return normalize(abs(det) * n - gradient);
}

// World space normal from a height map's red channel (white = high), bump mapping without a normal map. strength =
// meters of height from black to white. Pixel shader only
float3 HeightMapNormal(PSInput input, Texture2D heightMap, float2 uv, float strength)
{
    float width, height;
    heightMap.GetDimensions(width, height);
    const float2 texel = 1.0 / float2(width, height);
    const float dhdu = (heightMap.Sample(DefaultSampler, uv + float2(texel.x, 0.0)).r - heightMap.Sample(DefaultSampler, uv - float2(texel.x, 0.0)).r) / (2.0 * texel.x);
    const float dhdv = (heightMap.Sample(DefaultSampler, uv + float2(0.0, texel.y)).r - heightMap.Sample(DefaultSampler, uv - float2(0.0, texel.y)).r) / (2.0 * texel.y);
    float3 gradU, gradV;
    UVGradients(input, uv, gradU, gradV);
    return normalize(normalize(input.normal) - strength * (dhdu * gradU + dhdv * gradV));
}

)HLSL"
    + R"HLSL(// ---- Color. Surface.Albedo and material colors are sRGB (as picked in the editor)

float Luminance(float3 color)
{
    return dot(color, float3(0.2126, 0.7152, 0.0722));
}

// The engine's gamma 2.2 conversions
float3 SRGBToLinear(float3 color)
{
    return pow(saturate(color), 2.2);
}
float3 LinearToSRGB(float3 color)
{
    return pow(saturate(color), 1.0 / 2.2);
}

// Hue, saturation and value all 0..1
float3 RGBToHSV(float3 c)
{
    const float4 k = float4(0.0, -1.0 / 3.0, 2.0 / 3.0, -1.0);
    const float4 p = c.g < c.b ? float4(c.bg, k.wz) : float4(c.gb, k.xy);
    const float4 q = c.r < p.x ? float4(p.xyw, c.r) : float4(c.r, p.yzx);
    const float d = q.x - min(q.w, q.y);
    return float3(abs(q.z + (q.w - q.y) / (6.0 * d + 1e-10)), d / (q.x + 1e-10), q.x);
}
float3 HSVToRGB(float3 hsv)
{
    const float3 rgb = saturate(abs(fmod(frac(hsv.x) * 6.0 + float3(0.0, 4.0, 2.0), 6.0) - 3.0) - 1.0);
    return hsv.z * lerp(1.0, rgb, hsv.y);
}

// Turns the hue by amount (1 = all the way around)
float3 HueShift(float3 color, float amount)
{
    float3 hsv = RGBToHSV(color);
    hsv.x = frac(hsv.x + amount);
    return HSVToRGB(hsv);
}

// 0 = gray, 1 = unchanged, above 1 = more colorful
float3 AdjustSaturation(float3 color, float saturation)
{
    return lerp(Luminance(color), color, saturation);
}

// Around mid gray: 1 = unchanged
float3 AdjustContrast(float3 color, float contrast)
{
    return (color - 0.5) * contrast + 0.5;
}

// Photoshop style blend modes, all 0..1
float3 BlendOverlay(float3 base, float3 blend)
{
    return base < 0.5 ? 2.0 * base * blend : 1.0 - 2.0 * (1.0 - base) * (1.0 - blend);
}
float3 BlendScreen(float3 base, float3 blend)
{
    return 1.0 - (1.0 - base) * (1.0 - blend);
}
float3 BlendSoftLight(float3 base, float3 blend)
{
    return (1.0 - 2.0 * blend) * base * base + 2.0 * blend * base;
}

// Three color gradient: a at t = 0, b at 0.5, c at 1
float3 ColorRamp(float t, float3 a, float3 b, float3 c)
{
    t = saturate(t);
    return t < 0.5 ? lerp(a, b, t * 2.0) : lerp(b, c, t * 2.0 - 1.0);
}

// Cosine palette (Inigo Quilez): a + b * cos(TAU * (c * t + d)). a = 0.5, b = 0.5, c = 1, d = (0, 0.33, 0.67) is a rainbow
float3 CosinePalette(float t, float3 a, float3 b, float3 c, float3 d)
{
    return a + b * cos(TAU * (c * t + d));
}

// ---- Effects

// 0 facing the camera, 1 at grazing angles: rim light, force fields, holograms, ghosts
float FresnelEffect(PSInput input, float3 normal, float power)
{
    return pow(1.0 - saturate(dot(normalize(normal), ViewDirection(input))), power);
}

float CameraDistance(PSInput input)
{
    return distance(CameraPosition.xyz, input.worldPos);
}

// 0 nearer than start meters, 1 beyond end
float DistanceFade(PSInput input, float start, float end)
{
    return saturate((CameraDistance(input) - start) / max(end - start, 1e-5));
}

// 0..1 position on screen, (0, 0) top left
float2 ScreenUV(PSInput input)
{
    return input.position.xy / ScreenSize();
}

// 0..1 ordered dither threshold per pixel: if (alpha < ScreenDither(input)) discard; fades opaque materials
float ScreenDither(PSInput input)
{
    return SpectralDitherThreshold(input.position.xy);
}

// ---- Patterns. The anti-aliased ones (fwidth) are pixel shader only

// 0 / 1 squares of one unit
float Checker(float2 p)
{
    const float2 c = floor(p);
    return frac((c.x + c.y) * 0.5) * 2.0;
}
float Checker(float3 p)
{
    const float3 c = floor(p);
    return frac((c.x + c.y + c.z) * 0.5) * 2.0;
}

// 1 on lines at every whole unit of p, width in pixels, anti-aliased at any distance
float GridLines(float2 p, float width)
{
    const float2 g = abs(frac(p - 0.5) - 0.5) / max(fwidth(p) * width, 1e-5);
    return 1.0 - saturate(min(g.x, g.y));
}

// 2D signed distances (negative inside) for shapes drawn in UV space; turn them into coverage with SdFill / SdOutline
float SdCircle(float2 p, float radius)
{
    return length(p) - radius;
}
float SdBox(float2 p, float2 halfSize)
{
    const float2 d = abs(p) - halfSize;
    return length(max(d, 0.0)) + min(max(d.x, d.y), 0.0);
}
float SdRoundedBox(float2 p, float2 halfSize, float radius)
{
    return SdBox(p, halfSize - radius) - radius;
}
float SdLine(float2 p, float2 a, float2 b)
{
    const float2 pa = p - a;
    const float2 ba = b - a;
    return length(pa - ba * saturate(dot(pa, ba) / max(dot(ba, ba), 1e-10)));
}

// 1 inside the shape, 0 outside, with a one pixel soft edge
float SdFill(float d)
{
    return saturate(0.5 - d / max(fwidth(d), 1e-6));
}
// The shape's outline, thickness in the distance's units
float SdOutline(float d, float thickness)
{
    return SdFill(abs(d) - thickness * 0.5);
}

// ---- Vertex stage helpers (VSMain)

// Wind sway for foliage, flags, hanging things: output.worldPos += WindOffset(...), then call WorldToClip again.
// weight = how much this vertex moves (BoundsUVW(input.position).y: still at the roots, the top sways),
// direction = the wind in xz, strength = meters at weight 1, speed = sway speed
float3 WindOffset(float3 worldPos, float weight, float2 direction, float strength, float speed)
{
    const float len = length(direction);
    const float2 d = len > 1e-5 ? direction / len : float2(1.0, 0.0);
    const float phase = Time * speed + dot(worldPos.xz, float2(0.37, 0.21));
    const float sway = sin(phase) * 0.6 + sin(phase * 2.3 + 1.7) * 0.3 + sin(phase * 5.1 + worldPos.y) * 0.1;
    return float3(d.x, 0.0, d.y) * strength * weight * (0.4 + 0.6 * sway);
}

// A quad that always faces the camera (particles, impostors, glow sprites). corner = the vertex's offset from the
// pivot in the quad's plane (input.position.xy, or .xz for the Default Plane), scaled by the object's scale.
// upright = turn around the y axis only (trees, characters). Turn off Backface Culling on the material
PSInput BillboardVertex(VSInput input, float2 corner, bool upright)
{
    PSInput output = DefaultVertex(input);
    const float3 origin = input.transform[3].xyz;
    // The view's right and up axes are ViewProjection's first two columns
    float3 right = normalize(float3(ViewProjection._11, ViewProjection._21, ViewProjection._31));
    float3 up = normalize(float3(ViewProjection._12, ViewProjection._22, ViewProjection._32));
    if (upright)
    {
        right = normalize(float3(right.x, 0.0, right.z) + float3(1e-6, 0.0, 0.0));
        up = float3(0.0, 1.0, 0.0);
    }
    output.worldPos = origin + right * corner.x * output.objectScale.x + up * corner.y * output.objectScale.y;
    output.position = WorldToClip(output.worldPos);
    output.normal = normalize(CameraPosition.xyz - output.worldPos);
    output.tangent = right;
    output.binormal = up;
    return output;
}
)HLSL"
    + R"HLSL(
// ---- Vegetation: the scene's wind and weather (Scene Settings > Wind and Weather), used by the tree generator's
// shaders (Vegetation/Shaders in the project). WindParams and WeatherParams are in SpectralMaterial (b1)

// The direction the wind blows to, world space, y = 0
float3 SceneWindDirection()
{
    return float3(WindParams.x, 0.0, WindParams.y);
}

// Gusts rolling over the landscape with the wind: about 1 on average, 0.35..1.65 with full Gustiness
float WindGust(float3 worldPos)
{
    const float2 p = worldPos.xz * 0.02 - WindParams.xy * WeatherParams.z * 0.3;
    float g = ValueNoise(p) * 0.65 + ValueNoise(p * 2.7 + 13.1) * 0.35;
    g = smoothstep(0.15, 0.85, g);
    return lerp(1.0, 0.35 + g * 1.3, WindParams.w);
}

// World space offset for a vertex of a tree, bush or plant (VSMain: output.worldPos += VegetationWind(...), then
// output.position = WorldToClip(output.worldPos)). weights are the tree generator's vertex colors: r = trunk bend
// (0 at the root, 1 at the top), g = branch sway, b = leaf flutter, a = a random phase per branch. origin = the plant's
// pivot (input.transform[3].xyz), height = its height in meters (bends keep the trunk's length). The three amounts are
// meters at wind strength 1: how far the top leans, how far branch tips swing, how far leaves flutter
float3 VegetationWind(float3 worldPos, float3 normal, float3 origin, float4 weights, float height, float trunkBend, float branchSway, float leafFlutter)
{
    const float strength = WindParams.z;
    if (strength <= 0.0)
        return 0.0;
    const float t = WeatherParams.z;
    const float3 dir = SceneWindDirection();
    const float3 side = float3(-dir.z, 0.0, dir.x);
    const float gust = WindGust(origin);
    const float plantPhase = Hash12(origin.xz) * TAU;

    // The trunk leans with the wind and sways around that, a little across it too. Stronger wind sways less evenly
    const float sway = sin(t * 0.9 + plantPhase) * 0.55 + sin(t * 2.1 + plantPhase * 1.7) * 0.25;
    const float lean = weights.r * trunkBend * strength * (gust * 0.75 + sway * 0.5);
    float3 offset = dir * lean + side * (weights.r * trunkBend * strength * sin(t * 0.7 + plantPhase * 2.3) * 0.18);
    // A bent trunk doesn't get longer: the top comes down a little
    offset.y -= lean * lean / max(height, 0.5) * 0.5;

    // Branches swing and bob, each on its own phase, more in gusts
    const float phase = weights.a * TAU + plantPhase;
    const float wave = sin(t * 2.3 + phase) * 0.6 + sin(t * 3.7 + phase * 1.3) * 0.4;
    offset += (float3(0.0, 0.7, 0.0) + dir * 0.5 + side * 0.35) * (weights.g * branchSway * strength * wave * (0.4 + gust * 0.6));

    // Leaves flutter quickly along their normal
    const float flutter = sin(t * 9.0 + phase * 3.0 + dot(worldPos, 1.7)) * 0.6 + sin(t * 15.0 + phase * 5.0) * 0.4;
    offset += normal * (weights.b * leafFlutter * min(strength, 2.0) * flutter * (0.3 + gust * 0.7));
    return offset;
}

// How much snow lies on a surface facing normal (world space): flat tops first, more of it as Snow goes up, broken up
// by noise so the edge isn't a clean line. exposure = 0 where nothing falls (under a roof), 1 outside
float SnowCover(float3 normal, float3 worldPos, float exposure)
{
    const float snow = WeatherParams.y * exposure;
    if (snow <= 0.0)
        return 0.0;
    const float breakup = (ValueNoise(worldPos.xz * 3.0) - 0.5) * 0.35 + (ValueNoise(worldPos * 11.0) - 0.5) * 0.15;
    return saturate((normal.y + breakup - (1.0 - snow * 1.05)) * 4.0) * saturate(snow * 3.0);
}

// Rain and snow on a surface, call it before WriteSurface. Wet surfaces turn darker and glossier, snow covers the
// upward facing parts (s.Normal, world space). exposure as in SnowCover
void ApplyWeather(inout Surface s, float3 worldPos, float exposure)
{
    const float wet = WeatherParams.x * exposure;
    s.Albedo *= lerp(1.0, 0.62, wet);
    s.Roughness = lerp(s.Roughness, s.Roughness * 0.35 + 0.08, wet);
    const float cover = SnowCover(s.Normal, worldPos, exposure);
    s.Albedo = lerp(s.Albedo, float3(0.9, 0.92, 0.95), cover);
    s.Roughness = lerp(s.Roughness, 0.55, cover);
    s.AO = lerp(s.AO, 1.0, cover * 0.5);
    s.Metallic = lerp(s.Metallic, 0.0, cover);
}

// Like WriteSurface, with the foliage lighting of the terrain's grass: soft wrapped sunlight and light shining through
// the leaf from behind (translucency 0..1). Leaves and needles. On transparent materials it is the normal lighting
SurfaceOutput WriteFoliageSurface(PSInput input, Surface s, float translucency)
{
#ifdef SPECTRAL_TRANSPARENT
    s.Metallic = 0.0;
    return WriteSurface(input, s);
#else
    // Foliage pixels are never metallic, the channel holds how much light passes through (ShadeSurface)
    s.Metallic = saturate(translucency);
    SurfaceOutput output = WriteSurface(input, s);
    output.w |= 2u;
    return output;
#endif
}

#endif
)HLSL";
    return header.c_str();
}

const char* Shader::TemplateSource()
{
    return R"HLSL(#include "Spectral.hlsli"

Texture2D BaseColor : register(t0);

cbuffer Material : register(b2)
{
    float4 TintColor = float4(1, 1, 1, 1);
};

SurfaceOutput PSMain(PSInput input) : SV_Target
{
    float4 color = BaseColor.Sample(DefaultSampler, MaterialUV(input)) * TintColor;

    Surface s = DefaultSurface(input);
    s.Albedo = color.rgb;
    s.Alpha = color.a;
    return WriteSurface(input, s);
}
)HLSL";
}
