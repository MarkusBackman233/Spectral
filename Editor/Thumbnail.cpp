#include "Thumbnail.h"
#include <iRender.h>
#include <RenderManager.h>
#include <DefaultMaterial.h>
#include <Texture.h>
#include <Mesh.h>
#include <ResourceManager.h>
#include <Model.h>
#include <Prefab.h>
#include <GameObject.h>
#include <MeshComponent.h>

Thumbnail::GlobalThumbnailResources Thumbnail::m_resources;

void Thumbnail::CreateResources(ID3D11Device* device)
{
    D3D11_INPUT_ELEMENT_DESC vertexLayout[] = {
        { "POSITION",  0, DXGI_FORMAT_R32G32B32_FLOAT,     0,  0,  D3D11_INPUT_PER_VERTEX_DATA,   0 },
        { "COLOR",     0, DXGI_FORMAT_R8G8B8A8_UNORM,      0, 12,  D3D11_INPUT_PER_VERTEX_DATA,   0 },
        { "TEXCOORD",  0, DXGI_FORMAT_R32G32_FLOAT,        0, 16,  D3D11_INPUT_PER_VERTEX_DATA,   0 },
        { "NORMAL",    0, DXGI_FORMAT_R32G32B32_FLOAT,     0, 24,  D3D11_INPUT_PER_VERTEX_DATA,   0 },
        { "TANGENT",   0, DXGI_FORMAT_R32G32B32_FLOAT,     0, 36,  D3D11_INPUT_PER_VERTEX_DATA,   0 },
    };

    Render::CreateVertexShader(device, "Forward_VS.cso", &m_resources.m_pVertexShader, vertexLayout, ARRAYSIZE(vertexLayout), &m_resources.m_pInputLayout);
    Render::CreatePixelShader(device, "PbrThumbnail_PS.cso", &m_resources.m_pPixelShader);

    Render::CreateConstantBuffer(device, sizeof(GlobalThumbnailResources::VertexConstantBuffer), m_resources.m_pVertexConstantBufferData);
    Render::CreateConstantBuffer(device, sizeof(GlobalThumbnailResources::PixelConstantBuffer), m_resources.m_pPixelConstantBufferData);

}

void Thumbnail::DestroyResources()
{

    m_resources.m_pInputLayout.Reset();
    m_resources.m_pVertexShader.Reset();
    m_resources.m_pPixelShader.Reset();
    m_resources.m_pVertexConstantBufferData.Reset();
    m_resources.m_pPixelConstantBufferData.Reset();
}

void Thumbnail::RenderSubMesh(Model* model, const SubMesh& subMesh, DefaultMaterial* material, const Math::Matrix& world, ID3D11DeviceContext* context)
{
    if (subMesh.m_mesh)
    {
        UINT stride = sizeof(Mesh::Vertex);
        UINT offset = 0;

        DefaultMaterial* materialToUse = material ? material : model->GetMaterials()[subMesh.m_materialIndex].get();

        if (!materialToUse)
        {
            materialToUse = ResourceManager::GetInstance()->GetResource<DefaultMaterial>("Default.material").get();
        }

        if (!materialToUse)
        {
            return;
        }
        auto SetShaderResource = [&](DefaultMaterial::TextureType textureType, float& data, float fallbackValue = 1.0f)
        {
            if (materialToUse->GetTexture(textureType).get() && materialToUse->GetTexture(textureType)->GetResourceView().Get())
            {
                context->PSSetShaderResources(textureType, 1, materialToUse->GetTexture(textureType)->GetResourceView().GetAddressOf());
                data = -1.0f;
            }
            else
            {
                data = fallbackValue;
            }
        };

        SetShaderResource(DefaultMaterial::BaseColor, m_resources.m_pixelConstantBuffer.data2.x);
        SetShaderResource(DefaultMaterial::Normal, m_resources.m_pixelConstantBuffer.data2.y);
        SetShaderResource(DefaultMaterial::Roughness, m_resources.m_pixelConstantBuffer.data.y, materialToUse->GetMaterialSettings().Roughness);
        SetShaderResource(DefaultMaterial::Metallic, m_resources.m_pixelConstantBuffer.data.z, materialToUse->GetMaterialSettings().Metallic);
        SetShaderResource(DefaultMaterial::AmbientOcclusion, m_resources.m_pixelConstantBuffer.data.x);
        m_resources.m_pixelConstantBuffer.materialColor = materialToUse->GetMaterialSettings().Color;

        Render::UpdateConstantBuffer(Render::SHADER_TYPE_PIXEL, 1, m_resources.m_pPixelConstantBufferData, &m_resources.m_pixelConstantBuffer, context);


        m_resources.m_vertexConstantBuffer.modelPose = subMesh.m_localMatrix * world;
        Render::UpdateConstantBuffer(Render::SHADER_TYPE_VERTEX, 0, m_resources.m_pVertexConstantBufferData, &m_resources.m_vertexConstantBuffer, context);


        context->IASetVertexBuffers(0, 1, subMesh.m_mesh->m_pVertexBuffer.GetAddressOf(), &stride, &offset);
        context->IASetIndexBuffer(subMesh.m_mesh->m_pIndexBuffer.Get(), DXGI_FORMAT_R32_UINT, 0);
        context->DrawIndexed(static_cast<UINT>(subMesh.m_mesh->indices32.size()), 0, 0);
    }

    for (auto& subMesh : subMesh.m_submeshes)
    {
        RenderSubMesh(model, subMesh, material, world, context);
    }
}

void Thumbnail::RenderScene(const Math::Vector3& center, float radius, const Math::Vector3& cameraPosition, const std::function<void(ID3D11DeviceContext*)>& draw)
{
    auto device = Render::GetDevice();


    Microsoft::WRL::ComPtr<ID3D11Texture2D>        depthTexture;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> DSV;


    D3D11_TEXTURE2D_DESC depthDesc = {};
    depthDesc.Width = 512;
    depthDesc.Height = 512;
    depthDesc.MipLevels = 1;
    depthDesc.ArraySize = 1;
    depthDesc.Format = DXGI_FORMAT_R32_TYPELESS;
    depthDesc.SampleDesc.Count = 1;
    depthDesc.Usage = D3D11_USAGE_DEFAULT;
    depthDesc.BindFlags = D3D11_BIND_DEPTH_STENCIL;

    device->CreateTexture2D(&depthDesc, nullptr, depthTexture.GetAddressOf());

    D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc = {};
    dsvDesc.Format = DXGI_FORMAT_D32_FLOAT;
    dsvDesc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;

    device->CreateDepthStencilView(depthTexture.Get(), &dsvDesc, DSV.GetAddressOf());


    auto lockedContext = Render::GetContext();
    auto context = lockedContext.GetContext();

    D3D11_VIEWPORT viewport{};
    viewport.Width = static_cast<float>(512);
    viewport.Height = static_cast<float>(512);
    viewport.MinDepth = 0.0f;
    viewport.MaxDepth = 1.0f;
    viewport.TopLeftX = 0.0f;
    viewport.TopLeftY = 0.0f;
    context->RSSetViewports(1, &viewport);

    auto deviceResources = RenderManager::GetInstance()->GetDeviceResources();

    const float blendFactor[4] = { 0.f, 0.f, 0.f, 0.f };
    context->OMSetBlendState(deviceResources->GetDefaultBlendState(), blendFactor, 0xffffffff);

    ID3D11RenderTargetView* renderTargets[1]{ m_RTV.Get() };
    // Transparent so previews sit directly on the asset browser background
    const float clearColor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    context->ClearRenderTargetView(m_RTV.Get(), clearColor);
    context->ClearDepthStencilView(DSV.Get(), D3D11_CLEAR_DEPTH, 0.0f, 0);
    context->OMSetDepthStencilState(deviceResources->GetDepthState(), 0);

    context->OMSetRenderTargets(1, renderTargets, DSV.Get());

    Render::SetShaders(m_resources.m_pPixelShader, m_resources.m_pVertexShader, m_resources.m_pInputLayout, context);

    const float cameraDistance = (cameraPosition - center).Length();
    OrthographicCamera camera(
        Math::Vector2(radius * 2, radius * 2),
        0.1f,
        std::max(radius * 10.0f, cameraDistance + radius * 2.0f));

    camera.GetWorldMatrix().LookAt(cameraPosition, center);
    camera.CreateViewAndPerspective();
    m_resources.m_vertexConstantBuffer.viewProjection = camera.GetViewProjectionMatrix();
    m_resources.m_vertexConstantBuffer.cameraPos = Math::Vector4(camera.GetWorldMatrix().GetPosition(), 1.0f);
    Render::UpdateConstantBuffer(Render::SHADER_TYPE_VERTEX, 0, m_resources.m_pVertexConstantBufferData, &m_resources.m_vertexConstantBuffer, context);
    draw(context);
    ID3D11RenderTargetView* nulltarget[1]{ RenderManager::GetInstance()->GetDeviceResources()->GetBackBufferTarget() };
    context->OMSetRenderTargets(1, nulltarget, nullptr);
}

void Thumbnail::Render(Model* mesh, DefaultMaterial* material)
{
    Math::Vector3 bbMin = mesh->GetBoundingBoxMin();
    Math::Vector3 bbMax = mesh->GetBoundingBoxMax();
    Math::Vector3 center = (bbMin + bbMax) * 0.5f;
    float radius = (bbMax - center).Length();

    RenderScene(Math::Vector3(0.0f, 0.0f, 0.0f), radius, Math::Vector3(5.0f, 5.0f, 5.0f), [&](ID3D11DeviceContext* context)
    {
        RenderSubMesh(mesh, mesh->m_root, material, Math::Matrix(), context);
    });
}

bool Thumbnail::Render(Prefab* prefab)
{
    struct MeshDraw
    {
        Model* Mesh;
        DefaultMaterial* Material;
        Math::Matrix World;
    };
    std::vector<MeshDraw> draws;
    Math::Vector3 boundsMin(FLT_MAX, FLT_MAX, FLT_MAX);
    Math::Vector3 boundsMax(-FLT_MAX, -FLT_MAX, -FLT_MAX);

    std::function<void(GameObject*)> collect = [&](GameObject* gameObject)
    {
        auto meshComponent = gameObject->GetComponentOfType<MeshComponent>();
        if (meshComponent && meshComponent->IsVisible() && meshComponent->GetMesh())
        {
            Model* model = meshComponent->GetMesh().get();
            const Math::Matrix& world = gameObject->GetWorldMatrix();
            draws.push_back({ model, meshComponent->GetMaterialOverride().get(), world });

            const Math::Vector3 min = model->GetBoundingBoxMin();
            const Math::Vector3 max = model->GetBoundingBoxMax();
            for (int i = 0; i < 8; i++)
            {
                const Math::Vector3 corner((i & 1) ? max.x : min.x, (i & 2) ? max.y : min.y, (i & 4) ? max.z : min.z);
                const Math::Vector3 point = corner.Transform(world);
                boundsMin = Math::Vector3(std::min(boundsMin.x, point.x), std::min(boundsMin.y, point.y), std::min(boundsMin.z, point.z));
                boundsMax = Math::Vector3(std::max(boundsMax.x, point.x), std::max(boundsMax.y, point.y), std::max(boundsMax.z, point.z));
            }
        }
        for (GameObject* child : gameObject->GetChildren())
        {
            collect(child);
        }
    };
    if (prefab && prefab->GetPrefabRoot())
    {
        collect(prefab->GetPrefabRoot());
    }

    m_hasContent = !draws.empty();
    if (!m_hasContent)
    {
        return false;
    }

    const Math::Vector3 center = (boundsMin + boundsMax) * 0.5f;
    const float radius = std::max((boundsMax - center).Length(), 0.05f);
    // Same viewing angle as model thumbnails
    const Math::Vector3 cameraPosition = center + Math::Vector3(1.0f, 1.0f, 1.0f).GetNormal() * (radius * 3.0f + 1.0f);
    RenderScene(center, radius, cameraPosition, [&](ID3D11DeviceContext* context)
    {
        for (const MeshDraw& draw : draws)
        {
            RenderSubMesh(draw.Mesh, draw.Mesh->m_root, draw.Material, draw.World, context);
        }
    });
    return true;
}

void Thumbnail::CreateRenderTarget()
{
    D3D11_TEXTURE2D_DESC textureDesc = {};
    textureDesc.Width = 512;
    textureDesc.Height = 512;
    textureDesc.MipLevels = 1;
    textureDesc.ArraySize = 1;
    textureDesc.SampleDesc.Count = 1;
    textureDesc.Usage = D3D11_USAGE_DEFAULT;
    textureDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    textureDesc.CPUAccessFlags = 0;
    textureDesc.MiscFlags = 0;
    textureDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;

    auto device = Render::GetDevice();
    device->CreateTexture2D(&textureDesc, nullptr, m_texture.GetAddressOf());
    device->CreateRenderTargetView(m_texture.Get(), nullptr, m_RTV.GetAddressOf());
    device->CreateShaderResourceView(m_texture.Get(), nullptr, m_SRV.GetAddressOf());
}

Thumbnail::Thumbnail(Prefab* prefab)
{
    CreateRenderTarget();
    Thumbnail::Render(prefab);
}

Thumbnail::Thumbnail(Model* mesh)
{
    D3D11_TEXTURE2D_DESC textureDesc = {};
    textureDesc.Width = 512;
    textureDesc.Height = 512;
    textureDesc.MipLevels = 1;
    textureDesc.ArraySize = 1;
    textureDesc.SampleDesc.Count = 1;
    textureDesc.Usage = D3D11_USAGE_DEFAULT;
    textureDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    textureDesc.CPUAccessFlags = 0;
    textureDesc.MiscFlags = 0;
    textureDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;

    auto device = Render::GetDevice();
    device->CreateTexture2D(&textureDesc, nullptr, m_texture.GetAddressOf());
    device->CreateRenderTargetView(m_texture.Get(), nullptr, m_RTV.GetAddressOf());
    device->CreateShaderResourceView(m_texture.Get(), nullptr, m_SRV.GetAddressOf());
    Thumbnail::Render(mesh, nullptr);
}

Thumbnail::Thumbnail(DefaultMaterial* material)
{
    static auto sphereMesh = ResourceManager::GetInstance()->GetResource<Model>("Default Sphere").get();
    D3D11_TEXTURE2D_DESC textureDesc = {};
    textureDesc.Width = 512;
    textureDesc.Height = 512;
    textureDesc.MipLevels = 1;
    textureDesc.ArraySize = 1;
    textureDesc.SampleDesc.Count = 1;
    textureDesc.Usage = D3D11_USAGE_DEFAULT;
    textureDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    textureDesc.CPUAccessFlags = 0;
    textureDesc.MiscFlags = 0;
    textureDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;

    auto device = Render::GetDevice();
    device->CreateTexture2D(&textureDesc, nullptr, m_texture.GetAddressOf());
    device->CreateRenderTargetView(m_texture.Get(), nullptr, m_RTV.GetAddressOf());
    device->CreateShaderResourceView(m_texture.Get(), nullptr, m_SRV.GetAddressOf());
    Thumbnail::Render(sphereMesh, material);


    

}

Thumbnail::~Thumbnail()
{
    m_texture.Reset();
    m_RTV.Reset();
    m_SRV.Reset();
}

std::unordered_map<std::string, std::shared_ptr<Thumbnail>> ThumbnailManager::m_thumbnails;

std::shared_ptr<Thumbnail> ThumbnailManager::GetThumbnail(Model* mesh)
{
    auto it = m_thumbnails.find(mesh->m_filename);
    
    if (it != m_thumbnails.end())
    {
        return it->second;
    }
    auto thumbnail = std::make_shared<Thumbnail>(mesh);
    m_thumbnails.emplace(mesh->m_filename, thumbnail);
    return thumbnail;
}

void ThumbnailManager::RegenerateThumbnail(Model* mesh)
{
    auto it = m_thumbnails.find(mesh->m_filename);
    if (it != m_thumbnails.end())
    {
        it->second->Render(mesh, nullptr);
    }
}

std::shared_ptr<Thumbnail> ThumbnailManager::GetThumbnail(DefaultMaterial* material)
{
    auto it = m_thumbnails.find(material->m_filename);
    
    if (it != m_thumbnails.end())
    {
        return it->second;
    }
    auto thumbnail = std::make_shared<Thumbnail>(material);
    m_thumbnails.emplace(material->m_filename, thumbnail);
    return thumbnail;
}

void ThumbnailManager::RegenerateThumbnail(DefaultMaterial* material)
{
    auto it = m_thumbnails.find(material->m_filename);

    if (it != m_thumbnails.end())
    {
        static auto sphereMesh = ResourceManager::GetInstance()->GetResource<Model>("Default Sphere").get();
        it->second->Render(sphereMesh, material);
    }
}

std::shared_ptr<Thumbnail> ThumbnailManager::GetThumbnail(Prefab* prefab)
{
    auto it = m_thumbnails.find(prefab->m_filename);
    if (it != m_thumbnails.end())
    {
        return it->second;
    }
    auto thumbnail = std::make_shared<Thumbnail>(prefab);
    m_thumbnails.emplace(prefab->m_filename, thumbnail);
    return thumbnail;
}

void ThumbnailManager::RegenerateThumbnail(Prefab* prefab)
{
    auto it = m_thumbnails.find(prefab->m_filename);
    if (it != m_thumbnails.end())
    {
        it->second->Render(prefab);
    }
}

void ThumbnailManager::Rename(const std::string& oldFilename, const std::string& newFilename)
{
    auto it = m_thumbnails.find(oldFilename);
    if (it == m_thumbnails.end())
    {
        return;
    }
    auto thumbnail = it->second;
    m_thumbnails.erase(it);
    m_thumbnails[newFilename] = thumbnail;
}
