#include "FXAA.h"
#include "iRender.h"
#include "ProfilerManager.h"
#include "DeviceResources.h"
#ifdef EDITOR
#include <Editor.h>
#endif
FXAA::FXAA()
    : PostProcessing()
{
}

void FXAA::CreateResources(ID3D11Device* device)
{
    Render::CreatePixelShader(device, "FXAA_PS.cso", &m_pixelShader);
    PostProcessing::CreatePostProcessingResources(device);
}

void FXAA::Process(ID3D11DeviceContext* context, const DeviceResources& deviceResources, ID3D11ShaderResourceView* input, bool otherView)
{
    ProfileFunction

        ID3D11RenderTargetView* renderTarget[1]{};
#ifdef EDITOR
    // A fullscreen game is the whole window, in the editor's viewport panel it is an image like the editor's view
    if (Editor::GetInstance()->IsGameFullscreen() && !otherView)
    {
        renderTarget[0] = {deviceResources.GetBackBufferTarget()};
    }
    else
    {
        renderTarget[0] = { deviceResources.GetPostRenderTarget() };
    }
#else
    renderTarget[0] = { deviceResources.GetBackBufferTarget() };
#endif
    context->OMSetRenderTargets(1, renderTarget, nullptr);

    PostProcessing::SetVertexBuffer(context);
    Render::SetShaders(m_pixelShader, m_vertexShader, m_inputLayout, context);
    ID3D11ShaderResourceView* srv = input;
    context->PSSetShaderResources(20, 1, &srv);
    context->Draw(4, 0);
    ID3D11ShaderResourceView* nullView = nullptr;
    context->PSSetShaderResources(20, 1, &nullView);
}
