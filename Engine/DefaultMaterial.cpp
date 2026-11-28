#include "DefaultMaterial.h"
#include "Texture.h"
#include "ResourceManager.h"
#include "Json.h"
#include "Mesh.h"
#include "iRender.h"
#include <d3d11.h>
#include "InstanceManager.h"
#include "DeviceResources.h"
#include "TimeManager.h"
#include "Logger.h"
#include "GpuProfiler.h"
#include "SceneManager.h"
#include "Scene.h"
#include "Model.h"
#include <set>
#include <algorithm>

#include <rapidjson/prettywriter.h>
DefaultMaterial::MaterialGlobals DefaultMaterial::m_materialGlobals;

DefaultMaterial::DefaultMaterial() : m_textures{}
{
    m_settings.CombinedMaterialTexture = false;
    m_settings.BackfaceCulling = true;
    m_settings.LinearFiltering = true;
    m_settings.Roughness = 0.8f;
    m_settings.Metallic = 0.0f;
    m_settings.Color = Math::Vector4(1.0f, 1.0f, 1.0f, 1.0f);
    m_settings.TexelDensity = 1.0f;
    m_settings.WorldSpaceUV = false;
    m_settings.UVOffset = Math::Vector2(0.0f, 0.0f);
    m_settings.DitheredAlpha = false;
    m_settings.BlendMode = Opaque;
}


const char* DefaultMaterial::GetBlendModeName(int mode)
{
    switch (mode)
    {
    case Transparent: return "Transparent";
    case Additive: return "Additive";
    default: return "Opaque";
    }
}

void DefaultMaterial::Render(ID3D11DeviceContext* context, const DeviceResources& deviceResources, std::shared_ptr<Mesh> mesh, InstanceManager::InstanceData instanceData)
{
    Draw(context, deviceResources, mesh, instanceData, false, instanceData.FirstInstance, instanceData.CurrentInstanceCount);
}

void DefaultMaterial::RenderTransparent(ID3D11DeviceContext* context, const DeviceResources& deviceResources, std::shared_ptr<Mesh> mesh, const InstanceManager::InstanceData& instanceData, UINT first, UINT count)
{
    Draw(context, deviceResources, mesh, instanceData, true, first, count);
}

void DefaultMaterial::Draw(ID3D11DeviceContext* context, const DeviceResources& deviceResources, const std::shared_ptr<Mesh>& mesh, const InstanceManager::InstanceData& instanceData, bool forward, UINT first, UINT count)
{
    Batch batch;
    BeginBatch(context, deviceResources, batch, forward, mesh.get());
    DrawInBatch(context, batch, *mesh, instanceData, first, count);
    EndBatch(context, deviceResources, batch);
}

void DefaultMaterial::BeginBatch(ID3D11DeviceContext* context, const DeviceResources& deviceResources, Batch& batch, bool forward, const Mesh* firstMesh)
{
    // A project shader that never compiled has no pixel shader, the material draws with the standard one meanwhile.
    // The transparent variant is compiled the first time it is asked for
    batch.Forward = forward;
    batch.Shadow = false;
    batch.Custom = m_shader && (forward ? m_shader->GetTransparentPixelShader() : m_shader->GetPixelShader());
    if (batch.Custom)
    {
        BindCustomShader(context, batch.Binding, forward, firstMesh);
    }
    else
    {
        Render::SetShaders(forward ? m_materialGlobals.m_pTransparentPixelShader : m_materialGlobals.m_pPixelShader, m_materialGlobals.m_pVertexShader, m_materialGlobals.m_pInputLayout, context);

        auto SetShaderResource = [&](DefaultMaterial::TextureType textureType, float& data, float fallbackValue = 1.0f)
        {
            if (GetTexture(textureType).get() && GetTexture(textureType)->GetResourceView().Get())
            {
                context->PSSetShaderResources(textureType, 1, GetTexture(textureType)->GetResourceView().GetAddressOf());
                data = -1.0f;
            }
            else
            {
                data = fallbackValue;
            }
        };

        SetShaderResource(DefaultMaterial::BaseColor, m_materialGlobals.m_pixelConstantBuffer.data2.x);
        SetShaderResource(DefaultMaterial::Normal, m_materialGlobals.m_pixelConstantBuffer.data2.y);
        SetShaderResource(DefaultMaterial::Roughness, m_materialGlobals.m_pixelConstantBuffer.data.y, m_settings.Roughness);
        SetShaderResource(DefaultMaterial::Metallic, m_materialGlobals.m_pixelConstantBuffer.data.z, m_settings.Metallic);
        SetShaderResource(DefaultMaterial::AmbientOcclusion, m_materialGlobals.m_pixelConstantBuffer.data.x);

        m_materialGlobals.m_pixelConstantBuffer.materialColor = m_settings.Color;
        m_materialGlobals.m_pixelConstantBuffer.data2.w = m_settings.CombinedMaterialTexture ? 1.0f : 0.0f;
        m_materialGlobals.m_pixelConstantBuffer.texelDensity = m_settings.TexelDensity;
        m_materialGlobals.m_pixelConstantBuffer.worldSpaceUV = m_settings.WorldSpaceUV ? 1.0f : 0.0f;
        m_materialGlobals.m_pixelConstantBuffer.uvOffset = m_settings.UVOffset;
        m_materialGlobals.m_pixelConstantBuffer.data3.x = m_settings.DitheredAlpha ? 1.0f : 0.0f;
        Render::UpdateConstantBuffer(Render::SHADER_TYPE_PIXEL, 1, m_materialGlobals.m_pPixelConstantBufferData, &m_materialGlobals.m_pixelConstantBuffer, context);
    }

    context->RSSetState(m_settings.BackfaceCulling ? deviceResources.GetBackfaceCullingRasterizer() : deviceResources.GetNoCullingRasterizer());
    if (!m_settings.LinearFiltering)
    {
        ID3D11SamplerState* samplers[1] = { deviceResources.GetPointSamplerState() };
        context->PSSetSamplers(0, 1, samplers);
    }
}

void DefaultMaterial::DrawInBatch(ID3D11DeviceContext* context, Batch& batch, const Mesh& mesh, const InstanceManager::InstanceData& instanceData, UINT first, UINT count)
{
    if (count == 0 || !mesh.m_pVertexBuffer || !mesh.m_pIndexBuffer)
    {
        return;
    }
    if (batch.Custom)
    {
        SetCustomMeshBounds(context, batch.Binding, &mesh);
    }
    const UINT stride = sizeof(Mesh::Vertex);
    const UINT offset = 0;
    const UINT strideInstance = sizeof(Math::Matrix);
    context->IASetVertexBuffers(0, 1, mesh.m_pVertexBuffer.GetAddressOf(), &stride, &offset);
    context->IASetVertexBuffers(1, 1, instanceData.Buffer.GetAddressOf(), &strideInstance, &offset);
    context->IASetIndexBuffer(mesh.m_pIndexBuffer.Get(), DXGI_FORMAT_R32_UINT, 0);
    context->DrawIndexedInstanced(static_cast<UINT>(mesh.indices32.size()), count, 0, 0, first);
    GpuProfiler::CountDraw(count, mesh.indices32.size() / 3);
}

void DefaultMaterial::EndBatch(ID3D11DeviceContext* context, const DeviceResources& deviceResources, Batch& batch)
{
    if (!batch.Shadow && !m_settings.LinearFiltering)
    {
        ID3D11SamplerState* samplers[1] = { deviceResources.GetDefaultSamplerState() };
        context->PSSetSamplers(0, 1, samplers);
    }
    if (batch.Custom)
    {
        UnbindCustomShader(context, batch.Binding);
        batch.Custom = false;
    }
}

bool DefaultMaterial::UsesShaderInShadows() const
{
    return m_shader && m_shader->GetVertexShader() && m_shader->GetInputLayout() && m_shader->GetPixelShader() && GetBlendMode() == Opaque;
}

bool DefaultMaterial::BeginShadowBatch(ID3D11DeviceContext* context, Batch& batch, const Mesh* firstMesh)
{
    if (!UsesShaderInShadows())
    {
        return false;
    }
    batch.Shadow = true;
    batch.Forward = false;
    batch.Custom = true;
    BindCustomShader(context, batch.Binding, false, firstMesh);
    // Only what decides the shadow's shape (alpha cut, the LOD fade) when the shader has a shadow variant
    context->PSSetShader(m_shader->GetShadowPixelShader(), nullptr, 0);
    return true;
}

void DefaultMaterial::EndShadowBatch(ID3D11DeviceContext* context, Batch& batch)
{
    if (batch.Custom)
    {
        UnbindCustomShader(context, batch.Binding);
        batch.Custom = false;
    }
}

void DefaultMaterial::SetCustomMeshBounds(ID3D11DeviceContext* context, CustomBinding& binding, const Mesh* mesh)
{
    Math::Vector4 low(-0.5f, -0.5f, -0.5f, 0.0f), high(0.5f, 0.5f, 0.5f, 0.0f);
    if (mesh)
    {
        const Math::Vector3 a = mesh->GetBoundingBoxMin();
        const Math::Vector3 b = mesh->GetBoundingBoxMax();
        if (a.x <= b.x && a.y <= b.y && a.z <= b.z)
        {
            low = Math::Vector4(a.x, a.y, a.z, 0.0f);
            high = Math::Vector4(b.x, b.y, b.z, 0.0f);
        }
    }
    if (memcmp(&low, &binding.Constants.boundsMin, sizeof(low)) == 0 && memcmp(&high, &binding.Constants.boundsMax, sizeof(high)) == 0)
    {
        return;
    }
    binding.Constants.boundsMin = low;
    binding.Constants.boundsMax = high;
    Render::UpdateConstantBuffer(Render::SHADER_TYPE_PIXEL, 1, m_materialGlobals.m_pCustomConstantBufferData, &binding.Constants, context);
}

Math::Vector4 DefaultMaterial::GetShaderParameter(const Shader::Parameter& parameter) const
{
    Math::Vector4 value;
    if (FindShaderParameter(parameter.Name, value))
    {
        return value;
    }
    return Math::Vector4(parameter.Default[0], parameter.Default[1], parameter.Default[2], parameter.Default[3]);
}

bool DefaultMaterial::FindShaderParameter(const std::string& name, Math::Vector4& value) const
{
    auto it = m_shaderParameters.find(name);
    if (it != m_shaderParameters.end())
    {
        value = it->second;
        return true;
    }
    return m_instanceSource && m_instanceSource->FindShaderParameter(name, value);
}

std::shared_ptr<Texture> DefaultMaterial::FindShaderTexture(const std::string& name) const
{
    auto it = m_shaderTextures.find(name);
    if (it != m_shaderTextures.end())
    {
        return it->second;
    }
    return m_instanceSource ? m_instanceSource->FindShaderTexture(name) : nullptr;
}

void DefaultMaterial::BindCustomShader(ID3D11DeviceContext* context, CustomBinding& binding, bool forward, const Mesh* mesh)
{
    auto& globals = m_materialGlobals;
    // Put back afterwards for whatever draws next
    context->PSGetConstantBuffers(0, 3, binding.PreviousPixelConstants);

    // VSMain is optional, the engine's vertex shader runs without it
    binding.VertexStage = m_shader->GetVertexShader() && m_shader->GetInputLayout();
    Microsoft::WRL::ComPtr<ID3D11PixelShader> pixelShader = forward ? m_shader->GetTransparentPixelShader() : m_shader->GetPixelShader();
    Microsoft::WRL::ComPtr<ID3D11VertexShader> vertexShader = binding.VertexStage ? m_shader->GetVertexShader() : globals.m_pVertexShader.Get();
    Microsoft::WRL::ComPtr<ID3D11InputLayout> inputLayout = binding.VertexStage ? m_shader->GetInputLayout() : globals.m_pInputLayout.Get();
    Render::SetShaders(pixelShader, vertexShader, inputLayout, context);
    if (binding.VertexStage)
    {
        context->VSGetConstantBuffers(0, 3, binding.PreviousVertexConstants);
        // The pass's samplers (set for the pixel stage) so VSMain can SampleLevel textures too
        context->VSGetSamplers(0, 5, binding.PreviousVertexSamplers);
        ID3D11SamplerState* samplers[5]{};
        context->PSGetSamplers(0, 5, samplers);
        context->VSSetSamplers(0, 5, samplers);
        for (ID3D11SamplerState* sampler : samplers)
        {
            if (sampler)
            {
                sampler->Release();
            }
        }
    }

    // The camera constants the vertex shader got, whichever pass is drawing (scene, prefab view, probe capture)
    ID3D11Buffer* camera = nullptr;
    context->VSGetConstantBuffers(0, 1, &camera);
    context->PSSetConstantBuffers(0, 1, &camera);
    if (camera)
    {
        camera->Release();
    }

    CustomConstantBuffer constants{};
    constants.color = m_settings.Color;
    constants.roughness = m_settings.Roughness;
    constants.metallic = m_settings.Metallic;
    constants.texelDensity = m_settings.TexelDensity;
    constants.time = TimeManager::GetLifeTime();
    constants.uvOffset = m_settings.UVOffset;
    constants.worldSpaceUV = m_settings.WorldSpaceUV ? 1.0f : 0.0f;
    constants.ditheredAlpha = m_settings.DitheredAlpha ? 1.0f : 0.0f;
    // A mesh without computed bounds (min above max) gets a unit box, so BoundsUVW never divides by zero
    constants.boundsMin = Math::Vector4(-0.5f, -0.5f, -0.5f, 0.0f);
    constants.boundsMax = Math::Vector4(0.5f, 0.5f, 0.5f, 0.0f);
    if (mesh)
    {
        const Math::Vector3 low = mesh->GetBoundingBoxMin();
        const Math::Vector3 high = mesh->GetBoundingBoxMax();
        if (low.x <= high.x && low.y <= high.y && low.z <= high.z)
        {
            constants.boundsMin = Math::Vector4(low.x, low.y, low.z, 0.0f);
            constants.boundsMax = Math::Vector4(high.x, high.y, high.z, 0.0f);
        }
    }
    // Whatever target the pass draws to (scene view, prefab view, probe capture)
    D3D11_VIEWPORT viewport{};
    UINT viewportCount = 1;
    context->RSGetViewports(&viewportCount, &viewport);
    constants.viewSize = viewportCount > 0 && viewport.Width > 0.0f ? Math::Vector4(viewport.Width, viewport.Height, 0.0f, 0.0f) : Math::Vector4(1920.0f, 1080.0f, 0.0f, 0.0f);
    FillWeather(constants);
    binding.Constants = constants;
    Render::UpdateConstantBuffer(Render::SHADER_TYPE_PIXEL, 1, globals.m_pCustomConstantBufferData, &constants, context);
    if (binding.VertexStage)
    {
        context->VSSetConstantBuffers(1, 1, globals.m_pCustomConstantBufferData.GetAddressOf());
    }

    // The parameter layout comes from the shader's reflection and can change with every reload
    const unsigned int size = m_shader->GetParameterBufferSize();
    if (size > 0)
    {
        if (!m_shaderParameterBuffer || m_shaderParameterBufferSize != size)
        {
            m_shaderParameterBuffer.Reset();
            Render::CreateConstantBuffer(Render::GetDevice(), size, m_shaderParameterBuffer);
            m_shaderParameterBufferSize = size;
        }
        std::vector<uint8_t> data(size, 0);
        for (const Shader::Parameter& parameter : m_shader->GetParameters())
        {
            if (parameter.Offset + sizeof(float) * parameter.Components <= size)
            {
                const Math::Vector4 value = GetShaderParameter(parameter);
                memcpy(data.data() + parameter.Offset, &value.x, sizeof(float) * parameter.Components);
            }
        }
        Render::UpdateConstantBuffer(Render::SHADER_TYPE_PIXEL, 2, m_shaderParameterBuffer, data.data(), context);
        if (binding.VertexStage)
        {
            context->VSSetConstantBuffers(2, 1, m_shaderParameterBuffer.GetAddressOf());
        }
    }

    for (const Shader::TextureSlot& slot : m_shader->GetTextures())
    {
        ID3D11ShaderResourceView* view = nullptr;
        const std::shared_ptr<Texture> texture = FindShaderTexture(slot.Name);
        if (texture && texture->GetResourceView())
        {
            view = texture->GetResourceView().Get();
        }
        else
        {
            std::string lower = slot.Name;
            for (char& c : lower) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
            view = lower.find("normal") != std::string::npos ? globals.m_flatNormalTexture.Get() : globals.m_whiteTexture.Get();
        }
        if (slot.PixelSlot >= 0)
        {
            context->PSSetShaderResources(slot.PixelSlot, 1, &view);
            binding.PixelSlots.push_back(slot.PixelSlot);
        }
        if (slot.VertexSlot >= 0 && binding.VertexStage)
        {
            context->VSSetShaderResources(slot.VertexSlot, 1, &view);
            binding.VertexSlots.push_back(slot.VertexSlot);
        }
    }
}

bool DefaultMaterial::DrawShadowWithShader(ID3D11DeviceContext* context, const std::shared_ptr<Mesh>& mesh, const InstanceManager::InstanceData& instanceData)
{
    Batch batch;
    if (!mesh || !BeginShadowBatch(context, batch, mesh.get()))
    {
        return false;
    }
    DrawInBatch(context, batch, *mesh, instanceData, instanceData.FirstInstance, instanceData.CurrentInstanceCount);
    UnbindCustomShader(context, batch.Binding);
    return true;
}

void DefaultMaterial::FillWeather(CustomConstantBuffer& constants)
{
    const auto& settings = SceneManager::GetInstance()->GetCurrentScene().GetLightingSettings();
    const float angle = settings.WindDirection * 0.0174533f;
    const float strength = std::max(settings.WindStrength, 0.0f);
    constants.wind = Math::Vector4(std::cos(angle), std::sin(angle), strength, std::clamp(settings.WindGustiness, 0.0f, 1.0f));

    // Wind time runs faster in strong wind. Accumulated, so changing the strength never makes the sway jump
    static float windTime = 0.0f;
    static float lastLifeTime = -1.0f;
    const float now = TimeManager::GetLifeTime();
    if (now != lastLifeTime)
    {
        const float elapsed = lastLifeTime < 0.0f ? 0.0f : std::clamp(now - lastLifeTime, 0.0f, 0.25f);
        windTime += elapsed * (0.6f + 0.4f * std::min(strength, 3.0f));
        lastLifeTime = now;
    }
    constants.weather = Math::Vector4(std::clamp(settings.Wetness, 0.0f, 1.0f), std::clamp(settings.Snow, 0.0f, 1.0f), windTime, Model::LodBias);
    const Math::Vector3 viewer = Render::GetCameraPosition();
    constants.viewer = Math::Vector4(viewer.x, viewer.y, viewer.z, 1.0f);
}

void DefaultMaterial::UnbindCustomShader(ID3D11DeviceContext* context, CustomBinding& binding)
{
    // Project shaders may use any texture register, cleared so no later pass reads them by accident
    ID3D11ShaderResourceView* nullView = nullptr;
    for (unsigned int slot : binding.PixelSlots)
    {
        context->PSSetShaderResources(slot, 1, &nullView);
    }
    for (unsigned int slot : binding.VertexSlots)
    {
        context->VSSetShaderResources(slot, 1, &nullView);
    }

    auto release = [](auto& objects)
    {
        for (auto*& object : objects)
        {
            if (object)
            {
                object->Release();
                object = nullptr;
            }
        }
    };
    context->PSSetConstantBuffers(0, 1, &binding.PreviousPixelConstants[0]);
    context->PSSetConstantBuffers(2, 1, &binding.PreviousPixelConstants[2]);
    release(binding.PreviousPixelConstants);
    if (binding.VertexStage)
    {
        context->VSSetConstantBuffers(1, 2, &binding.PreviousVertexConstants[1]);
        context->VSSetSamplers(0, 5, binding.PreviousVertexSamplers);
        release(binding.PreviousVertexConstants);
        release(binding.PreviousVertexSamplers);
    }
}

const D3D11_INPUT_ELEMENT_DESC* DefaultMaterial::GetVertexLayout(UINT& count)
{
    static const D3D11_INPUT_ELEMENT_DESC vertexLayout[] = {
        { "POSITION",  0, DXGI_FORMAT_R32G32B32_FLOAT,     0,  0,  D3D11_INPUT_PER_VERTEX_DATA,   0 },
        { "COLOR",     0, DXGI_FORMAT_R8G8B8A8_UNORM,      0, 12,  D3D11_INPUT_PER_VERTEX_DATA,   0 },
        { "TEXCOORD",  0, DXGI_FORMAT_R32G32_FLOAT,        0, 16,  D3D11_INPUT_PER_VERTEX_DATA,   0 },
        { "NORMAL",    0, DXGI_FORMAT_R32G32B32_FLOAT,     0, 24,  D3D11_INPUT_PER_VERTEX_DATA,   0 },
        { "TANGENT",   0, DXGI_FORMAT_R32G32B32_FLOAT,     0, 36,  D3D11_INPUT_PER_VERTEX_DATA,   0 },
        { "Transform", 0, DXGI_FORMAT_R32G32B32A32_FLOAT,  1,  0,  D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        { "Transform", 1, DXGI_FORMAT_R32G32B32A32_FLOAT,  1, 16,  D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        { "Transform", 2, DXGI_FORMAT_R32G32B32A32_FLOAT,  1, 32,  D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        { "Transform", 3, DXGI_FORMAT_R32G32B32A32_FLOAT,  1, 48,  D3D11_INPUT_PER_INSTANCE_DATA, 1 }
    };
    count = ARRAYSIZE(vertexLayout);
    return vertexLayout;
}

void DefaultMaterial::CreateResources(ID3D11Device* device)
{
    UINT layoutCount = 0;
    const D3D11_INPUT_ELEMENT_DESC* vertexLayout = GetVertexLayout(layoutCount);
    Render::CreateVertexShader(device, "GBuffer_VS.cso", &m_materialGlobals.m_pVertexShader, const_cast<D3D11_INPUT_ELEMENT_DESC*>(vertexLayout), layoutCount, &m_materialGlobals.m_pInputLayout);
    Render::CreatePixelShader(device, "GBuffer_PS.cso", &m_materialGlobals.m_pPixelShader);
    Render::CreatePixelShader(device, "Transparent_PS.cso", &m_materialGlobals.m_pTransparentPixelShader);

    Render::CreateConstantBuffer(device, sizeof(PixelConstantBuffer), m_materialGlobals.m_pPixelConstantBufferData);
    Render::CreateConstantBuffer(device, sizeof(CustomConstantBuffer), m_materialGlobals.m_pCustomConstantBufferData);

    auto createPixel = [device](uint32_t rgba, Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& view)
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = desc.Height = 1;
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA data{ &rgba, 4, 4 };
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        if (SUCCEEDED(device->CreateTexture2D(&desc, &data, &texture)))
        {
            device->CreateShaderResourceView(texture.Get(), nullptr, &view);
        }
    };
    createPixel(0xFFFFFFFF, m_materialGlobals.m_whiteTexture);
    createPixel(0xFFFF8080, m_materialGlobals.m_flatNormalTexture); // r = g = 0.5, b = 1
}


bool DefaultMaterial::Load(const std::filesystem::path& file)
{
    m_path = file;
    auto json = Json::ParseFile(file);
    if (json.HasError())
    {
        SetTexture(0, ResourceManager::GetInstance()->GetResource<Texture>("TemplateGrid_albedo.bmp"));
        SetTexture(1, ResourceManager::GetInstance()->GetResource<Texture>("TemplateGrid_normal.bmp"));
        return true;
    }

    auto LoadTexture = [&](const char* textureName, DefaultMaterial::TextureType textureType)
    {
        if (json.Has(textureName))
        {
            std::string name = json[textureName].AsString();
            if (name == std::string("none") || name == std::string("None"))
            {
                return;
            }
            SetTexture(textureType, ResourceManager::GetInstance()->GetResource<Texture>(name));
        }
    };

    LoadTexture("Albedo", DefaultMaterial::BaseColor);
    LoadTexture("Normal", DefaultMaterial::Normal);
    LoadTexture("Roughness", DefaultMaterial::Roughness);
    LoadTexture("Metallic", DefaultMaterial::Metallic);
    LoadTexture("AmbientOcclusion", DefaultMaterial::AmbientOcclusion);

    if (json.Has("RougnessFloat"))
    {
        m_settings.Roughness = json["RougnessFloat"].AsFloat();
    }
    if (json.Has("MetallicFloat"))
    {
        m_settings.Metallic = json["MetallicFloat"].AsFloat();
    }
    if (json.Has("BackfaceCulling"))
    {
        m_settings.BackfaceCulling = json["BackfaceCulling"].AsBool();
    }
    if (json.Has("LinearFiltering"))
    {
        m_settings.LinearFiltering = json["LinearFiltering"].AsBool();
    }
    if (json.Has("TexelDensity"))
    {
        m_settings.TexelDensity = json["TexelDensity"].AsFloat();
    }
    if (json.Has("WorldSpaceUV"))
    {
        m_settings.WorldSpaceUV = json["WorldSpaceUV"].AsBool();
    }
    if (json.Has("UVOffset"))
    {
        auto offset = json["UVOffset"].AsArray();
        if (offset.size() >= 2)
        {
            m_settings.UVOffset = Math::Vector2(offset[0].AsFloat(), offset[1].AsFloat());
        }
    }
    if (json.Has("DitheredAlpha"))
    {
        m_settings.DitheredAlpha = json["DitheredAlpha"].AsBool();
    }
    if (json.Has("BlendMode") && json["BlendMode"].IsString())
    {
        for (int mode = 0; mode < NumBlendModes; mode++)
        {
            if (json["BlendMode"].AsString() == GetBlendModeName(mode))
            {
                m_settings.BlendMode = mode;
            }
        }
    }
    if (json.Has("CombinedMaterialTexture"))
    {
        m_settings.CombinedMaterialTexture = json["CombinedMaterialTexture"].AsBool();
    }
    if (json.Has("Shader"))
    {
        const std::string shaderName = json["Shader"].IsString() ? json["Shader"].AsString() : std::string();
        if (!shaderName.empty() && shaderName != "None")
        {
            m_shader = ResourceManager::GetInstance()->GetResource<Shader>(shaderName);
        }
    }
    if (json.Has("ShaderTextures") && json["ShaderTextures"].IsObject())
    {
        for (const auto& [slotName, value] : json["ShaderTextures"].AsObject())
        {
            const std::string textureName = value.IsString() ? value.AsString() : std::string();
            if (!textureName.empty() && textureName != "None")
            {
                m_shaderTextures[slotName] = ResourceManager::GetInstance()->GetResource<Texture>(textureName);
            }
        }
    }
    if (json.Has("ShaderParameters") && json["ShaderParameters"].IsObject())
    {
        for (const auto& [parameterName, value] : json["ShaderParameters"].AsObject())
        {
            Math::Vector4 parameter(0.0f, 0.0f, 0.0f, 0.0f);
            const auto& components = value.AsArray();
            for (size_t i = 0; i < components.size() && i < 4; i++)
            {
                // Hand written files may have whole numbers (1 instead of 1.0)
                if (components[i].IsFloat())
                {
                    (&parameter.x)[i] = components[i].AsFloat();
                }
                else if (components[i].IsInt())
                {
                    (&parameter.x)[i] = static_cast<float>(components[i].AsInt());
                }
            }
            m_shaderParameters[parameterName] = parameter;
        }
    }
    if (json.Has("GroundDetails") && json["GroundDetails"].IsArray())
    {
        // Hand written files may have whole numbers (1 instead of 1.0)
        const auto number = [](Json& object, const char* name, float fallback)
        {
            if (!object.Has(name))
            {
                return fallback;
            }
            if (object[name].IsFloat())
            {
                return object[name].AsFloat();
            }
            return object[name].IsInt() ? static_cast<float>(object[name].AsInt()) : fallback;
        };
        m_groundDetails.clear();
        for (Json entry : json["GroundDetails"].AsArray())
        {
            if (!entry.IsObject())
            {
                continue;
            }
            GroundDetail detail;
            detail.Model = entry.Has("Model") && entry["Model"].IsString() ? entry["Model"].AsString() : std::string();
            detail.Density = number(entry, "Density", detail.Density);
            detail.ScaleMin = number(entry, "ScaleMin", detail.ScaleMin);
            detail.ScaleMax = number(entry, "ScaleMax", detail.ScaleMax);
            detail.AlignToGround = number(entry, "AlignToGround", detail.AlignToGround);
            detail.Sink = number(entry, "Sink", detail.Sink);
            detail.CastShadows = entry.Has("CastShadows") && entry["CastShadows"].IsBool() ? entry["CastShadows"].AsBool() : detail.CastShadows;
            m_groundDetails.push_back(detail);
        }
    }
    if (json.Has("Color"))
 
    {
        auto colorObject = json["Color"].AsArray();
        auto& color = m_settings.Color;
        color.x = colorObject[0].AsFloat();
        color.y = colorObject[1].AsFloat();
        color.z = colorObject[2].AsFloat();
        color.w = colorObject[3].AsFloat();
    }
    return true;
}

std::shared_ptr<DefaultMaterial> DefaultMaterial::CreateInstance(const std::shared_ptr<DefaultMaterial>& source)
{
    auto copy = std::make_shared<DefaultMaterial>(*source);
    copy->m_isInstance = true;
    copy->m_unsaved = false;
    copy->m_instanceSource = source;
    copy->m_shaderTextures.clear();
    copy->m_shaderParameters.clear();
    // Its own constants, the parameter values differ from the original's
    copy->m_shaderParameterBuffer.Reset();
    copy->m_shaderParameterBufferSize = 0;
    return copy;
}

namespace
{
    struct RuntimeBackup
    {
        std::shared_ptr<DefaultMaterial> Material;
        std::map<std::string, std::shared_ptr<Texture>> Textures;
        std::map<std::string, Math::Vector4> Parameters;
    };
    std::vector<RuntimeBackup> s_runtimeBackups;
}

void DefaultMaterial::RememberBeforeRuntimeChange(const std::shared_ptr<DefaultMaterial>& material)
{
    if (material->m_isInstance)
    {
        return;
    }
    for (const RuntimeBackup& backup : s_runtimeBackups)
    {
        if (backup.Material == material)
        {
            return;
        }
    }
    s_runtimeBackups.push_back({ material, material->m_shaderTextures, material->m_shaderParameters });
}

void DefaultMaterial::WarnUndeclared(const DefaultMaterial& material, const std::string& name, bool texture)
{
    // Once per material and name, scripts set values every frame
    static std::set<std::string> warned;
    const std::string key = material.GetFilename() + "/" + name;
    if (warned.count(key))
    {
        return;
    }
    if (!material.m_shader)
    {
        warned.insert(key);
        Logger::Warning("{} has no shader, the shader {} {} does nothing", material.GetFilename(), texture ? "texture" : "value", name);
        return;
    }
    if (!material.m_shader->GetPixelShader())
    {
        return; // Not compiled yet, its declarations aren't known
    }
    const bool declared = texture
        ? std::any_of(material.m_shader->GetTextures().begin(), material.m_shader->GetTextures().end(), [&](const Shader::TextureSlot& slot) { return slot.Name == name; })
        : material.m_shader->FindParameter(name) != nullptr;
    if (!declared)
    {
        warned.insert(key);
        Logger::Warning("{}: shader {} doesn't use a {} named {}", material.GetFilename(), material.m_shader->GetFilename(), texture ? "texture" : "Material parameter", name);
    }
}

void DefaultMaterial::SetRuntimeShaderParameter(const std::shared_ptr<DefaultMaterial>& material, const std::string& name, const Math::Vector4& value)
{
    if (!material)
    {
        return;
    }
    RememberBeforeRuntimeChange(material);
    material->m_shaderParameters[name] = value;
    WarnUndeclared(*material, name, false);
}

void DefaultMaterial::SetRuntimeShaderTexture(const std::shared_ptr<DefaultMaterial>& material, const std::string& name, std::shared_ptr<Texture> texture)
{
    if (!material)
    {
        return;
    }
    RememberBeforeRuntimeChange(material);
    if (texture || material->m_isInstance)
    {
        // A copy keeps a null entry, so the slot is empty instead of falling back to the source's texture
        material->m_shaderTextures[name] = texture;
    }
    else
    {
        material->m_shaderTextures.erase(name);
    }
    WarnUndeclared(*material, name, true);
}

void DefaultMaterial::RestoreRuntimeChanges()
{
    for (RuntimeBackup& backup : s_runtimeBackups)
    {
        backup.Material->m_shaderTextures = std::move(backup.Textures);
        backup.Material->m_shaderParameters = std::move(backup.Parameters);
    }
    s_runtimeBackups.clear();
}

void DefaultMaterial::Save()
{
    // A copy made for one object while playing, the asset is the original
    if (m_isInstance)
    {
        return;
    }
    rapidjson::Document document;
    document.SetObject();

    rapidjson::Document::AllocatorType& allocator = document.GetAllocator();

    auto SaveTextureFilename = [&](const std::shared_ptr<Texture>& texture) -> std::string
    {
        if (texture.get())
        {
            return texture->GetFilename().c_str();
        }
        return "None";
    };


    document.AddMember("Name", rapidjson::Value(GetFilename().c_str(), allocator), allocator);
    document.AddMember("Albedo", rapidjson::Value(SaveTextureFilename(GetTexture(DefaultMaterial::BaseColor)).c_str(), allocator), allocator);
    document.AddMember("Normal", rapidjson::Value(SaveTextureFilename(GetTexture(DefaultMaterial::Normal)).c_str(), allocator), allocator);
    document.AddMember("Roughness", rapidjson::Value(SaveTextureFilename(GetTexture(DefaultMaterial::Roughness)).c_str(), allocator), allocator);
    document.AddMember("Metallic", rapidjson::Value(SaveTextureFilename(GetTexture(DefaultMaterial::Metallic)).c_str(), allocator), allocator);
    document.AddMember("AmbientOcclusion", rapidjson::Value(SaveTextureFilename(GetTexture(DefaultMaterial::AmbientOcclusion)).c_str(), allocator), allocator);
    document.AddMember("RougnessFloat", GetMaterialSettings().Roughness, allocator);
    document.AddMember("MetallicFloat", GetMaterialSettings().Metallic, allocator);
    document.AddMember("TexelDensity", GetMaterialSettings().TexelDensity, allocator);
    document.AddMember("BackfaceCulling", GetMaterialSettings().BackfaceCulling, allocator);
    document.AddMember("LinearFiltering", GetMaterialSettings().LinearFiltering, allocator);
    document.AddMember("CombinedMaterialTexture", GetMaterialSettings().CombinedMaterialTexture, allocator);
    document.AddMember("WorldSpaceUV", GetMaterialSettings().WorldSpaceUV, allocator);
    document.AddMember("DitheredAlpha", GetMaterialSettings().DitheredAlpha, allocator);
    document.AddMember("BlendMode", rapidjson::Value(GetBlendModeName(GetMaterialSettings().BlendMode), allocator), allocator);
    {
        rapidjson::Value offsetArray(rapidjson::kArrayType);
        offsetArray.PushBack(GetMaterialSettings().UVOffset.x, allocator);
        offsetArray.PushBack(GetMaterialSettings().UVOffset.y, allocator);
        document.AddMember("UVOffset", offsetArray, allocator);
    }
    if (m_shader)
    {
        document.AddMember("Shader", rapidjson::Value(m_shader->GetFilename().c_str(), allocator), allocator);
        rapidjson::Value textures(rapidjson::kObjectType);
        for (const auto& [slotName, texture] : m_shaderTextures)
        {
            if (texture)
            {
                textures.AddMember(rapidjson::Value(slotName.c_str(), allocator), rapidjson::Value(texture->GetFilename().c_str(), allocator), allocator);
            }
        }
        document.AddMember("ShaderTextures", textures, allocator);
        rapidjson::Value parameters(rapidjson::kObjectType);
        for (const auto& [parameterName, value] : m_shaderParameters)
        {
            rapidjson::Value components(rapidjson::kArrayType);
            components.PushBack(value.x, allocator).PushBack(value.y, allocator).PushBack(value.z, allocator).PushBack(value.w, allocator);
            parameters.AddMember(rapidjson::Value(parameterName.c_str(), allocator), components, allocator);
        }
        document.AddMember("ShaderParameters", parameters, allocator);
    }
    if (!m_groundDetails.empty())
    {
        rapidjson::Value details(rapidjson::kArrayType);
        for (const GroundDetail& detail : m_groundDetails)
        {
            rapidjson::Value entry(rapidjson::kObjectType);
            entry.AddMember("Model", rapidjson::Value(detail.Model.c_str(), allocator), allocator);
            entry.AddMember("Density", detail.Density, allocator);
            entry.AddMember("ScaleMin", detail.ScaleMin, allocator);
            entry.AddMember("ScaleMax", detail.ScaleMax, allocator);
            entry.AddMember("AlignToGround", detail.AlignToGround, allocator);
            entry.AddMember("Sink", detail.Sink, allocator);
            entry.AddMember("CastShadows", detail.CastShadows, allocator);
            details.PushBack(entry, allocator);
        }
        document.AddMember("GroundDetails", details, allocator);
    }
    {
        auto color = GetMaterialSettings().Color;
        rapidjson::Value colorArray(rapidjson::kArrayType);
        colorArray.PushBack(color.x, allocator);
        colorArray.PushBack(color.y, allocator);
        colorArray.PushBack(color.z, allocator);
        colorArray.PushBack(color.w, allocator);
        document.AddMember("Color", colorArray, allocator);
    }

    rapidjson::StringBuffer buffer;
    rapidjson::PrettyWriter<rapidjson::StringBuffer> writer(buffer);
    document.Accept(writer);

    std::ofstream ofs(m_path);
    if (ofs.is_open()) {
        ofs << buffer.GetString();
        ofs.close();
    }
    else {
        Logger::Error("Could not open file for writing.");
    }
}



void DefaultMaterial::SetTexture(int index, std::shared_ptr<Texture> texture)
{
    m_textures[index] = texture;
}
