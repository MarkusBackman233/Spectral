#include "LineRenderer.h"
#include "iRender.h"
#include "DeviceResources.h"
#include "ProfilerManager.h"
#ifdef EDITOR
#include "Editor.h"
#endif

void LineRenderer::CreateResources(ID3D11Device* device)
{
    D3D11_INPUT_ELEMENT_DESC vertexLayout[] = {
        { "POSITION",   0, DXGI_FORMAT_R32G32B32_FLOAT   , 0, 0 , D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR" ,     0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12,  D3D11_INPUT_PER_VERTEX_DATA, 0 }
    };

    Render::CreateVertexShader(device, "Line_VS.cso", &m_pVertexShader, vertexLayout, ARRAYSIZE(vertexLayout), &m_pInputLayout);
    Render::CreatePixelShader(device, "Line_PS.cso", &m_pPixelShader);
    Render::CreateConstantBuffer(device, sizeof(Math::Matrix), m_pVertexConstantBufferData);

    D3D11_DEPTH_STENCIL_DESC depthDesc = {};
    depthDesc.DepthEnable = TRUE;
    depthDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    depthDesc.DepthFunc = D3D11_COMPARISON_GREATER_EQUAL; // reverse-Z
    device->CreateDepthStencilState(&depthDesc, &m_noDepthWriteState);
}

void LineRenderer::Render(ID3D11DeviceContext* context, const DeviceResources& deviceResources, bool otherView)
{
    ProfileFunction

#ifdef EDITOR
        // Same target as FXAA: a fullscreen game is drawn straight into the back buffer
        ID3D11RenderTargetView* renderTarget[] = { Editor::GetInstance()->IsGameFullscreen() && !otherView ?
            deviceResources.GetBackBufferTarget() : deviceResources.GetPostRenderTarget() };
#else
        ID3D11RenderTargetView* renderTarget[] = { deviceResources.GetBackBufferTarget() };
#endif
    ID3D11DepthStencilView* depthStencil = deviceResources.GetDepthStencil();

    context->OMSetRenderTargets(1, renderTarget, depthStencil);


    Render::UpdateConstantBuffer(Render::SHADER_TYPE_VERTEX, 0, m_pVertexConstantBufferData, &Render::GetViewProjectionMatrix(), context);
    Render::SetShaders(m_pPixelShader, m_pVertexShader, m_pInputLayout, context);

    // Blended so line colors can be see through (grids, faint guides)
    auto drawLines = [&](const std::vector<Vertex>& lines)
    {
        if (lines.empty())
        {
            return;
        }
        auto vertexBuffer = Render::CreateVertexBuffer(deviceResources.GetDevice(), lines);
        UINT stride = sizeof(LineRenderer::Vertex);
        UINT offset = 0;
        context->OMSetBlendState(deviceResources.GetTransparentBlendState(), Math::Vector4(0.0f, 0.0f ,0.0f ,0.0f).Data(), 0xffffffff);
        context->IASetVertexBuffers(0, 1, vertexBuffer.GetAddressOf(), &stride, &offset);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_LINELIST);
        context->Draw(static_cast<int>(lines.size()), 0);
    };
    if (!m_triangles.empty())
    {
        // Seen from both sides and see through: they must not hide each other or the lines drawn after them
        Microsoft::WRL::ComPtr<ID3D11RasterizerState> rasterizer;
        Microsoft::WRL::ComPtr<ID3D11DepthStencilState> depthState;
        UINT stencilRef = 0;
        context->RSGetState(&rasterizer);
        context->OMGetDepthStencilState(&depthState, &stencilRef);
        context->RSSetState(deviceResources.GetNoCullingRasterizer());
        context->OMSetDepthStencilState(m_noDepthWriteState.Get(), 0);
        auto vertexBuffer = Render::CreateVertexBuffer(deviceResources.GetDevice(), m_triangles);
        UINT stride = sizeof(LineRenderer::Vertex);
        UINT offset = 0;
        context->OMSetBlendState(deviceResources.GetTransparentBlendState(), Math::Vector4(0.0f, 0.0f, 0.0f, 0.0f).Data(), 0xffffffff);
        context->IASetVertexBuffers(0, 1, vertexBuffer.GetAddressOf(), &stride, &offset);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->Draw(static_cast<int>(m_triangles.size()), 0);
        context->RSSetState(rasterizer.Get());
        context->OMSetDepthStencilState(depthState.Get(), stencilRef);
        m_triangles.clear();
    }
    drawLines(m_linesToDraw);
    if (!m_linesOnTop.empty())
    {
        context->OMSetRenderTargets(1, renderTarget, nullptr);
        drawLines(m_linesOnTop);
        context->OMSetRenderTargets(1, renderTarget, depthStencil);
    }
    context->OMSetBlendState(deviceResources.GetDefaultBlendState(), Math::Vector4(0.0f, 0.0f, 0.0f, 0.0f).Data(), 0xffffffff);
    m_linesToDraw.clear();
    m_linesOnTop.clear();
}

void LineRenderer::AddLineOnTop(const Math::Vector3& start, const Math::Vector3& end, const Math::Vector4& color)
{
    m_linesOnTop.emplace_back(start, color);
    m_linesOnTop.emplace_back(end, color);
}

void LineRenderer::AddLines(const Math::Vector3* points, size_t pointCount, const Math::Vector4& color)
{
    m_linesToDraw.reserve(m_linesToDraw.size() + pointCount);
    for (size_t i = 0; i + 1 < pointCount; i += 2)
    {
        m_linesToDraw.emplace_back(points[i], color);
        m_linesToDraw.emplace_back(points[i + 1], color);
    }
}

void LineRenderer::AddTriangles(const Math::Vector3* points, size_t pointCount, const Math::Vector4& color)
{
    m_triangles.reserve(m_triangles.size() + pointCount);
    for (size_t i = 0; i + 2 < pointCount; i += 3)
    {
        m_triangles.emplace_back(points[i], color);
        m_triangles.emplace_back(points[i + 1], color);
        m_triangles.emplace_back(points[i + 2], color);
    }
}

void LineRenderer::AddLine(const Math::Vector3& start, const Math::Vector3& end, const Math::Vector4& color)
{
    m_linesToDraw.emplace_back(start, color);
    m_linesToDraw.emplace_back(end, color);
}
