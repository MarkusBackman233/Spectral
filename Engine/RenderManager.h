#pragma once
#include "pch.h"
#include "DeviceResources.h"
#include "PerspectiveCamera.h"
#include "FXAA.h"
#include "SSAO.h"
#include "Bloom.h"
#include "Tonemapper.h"
#include "ScreenSpaceReflections.h"
#include "ReflectionProbeManager.h"
#include "IrradianceVolumeManager.h"
#include "DeferredPipeline.h"
#include "PbrRender.h"
#include "SkyboxManager.h"
#include "ShadowManager.h"
#include "LineRenderer.h"
#include "GuizmoRenderer.h"
#include "WindowsManager.h"
#include "InstanceManager.h"
#include "GuiManager.h"
#include "CloudGenerator.h"
#include "BillboardRenderer.h"
#include "Vector2.h"
class RenderManager
{
public:
	static RenderManager* GetInstance() {
		static RenderManager instance;
		return &instance;
	}
	RenderManager();
	void OnWindowResize(Math::Vector2 newSize);
	void OnViewportResize(Math::Vector2 topLeft, Math::Vector2 newSize);
    void Render();
    void Present();

	// The image of a second view, e.g. the prefab editor's own world
	struct ViewTarget
	{
		Microsoft::WRL::ComPtr<ID3D11Texture2D> Texture;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> SRV;
		// The image before the last resize: it can be in this frame's ImGui draw data already, so it lives a frame longer
		Microsoft::WRL::ComPtr<ID3D11Texture2D> PreviousTexture;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> PreviousSRV;
	};
	// Draws what was submitted since Render() (the other world's objects, lines and lights) with the current camera
	// into target, after the frame's own Render(). It has its own targets at the current viewport rectangle's size (the
	// view's panel while SwapViewportRect has it swapped in), so the image is shown pixel for pixel.
	// Leaves out what belongs to the scene: GI volume, reflection probes, local shadow slots, SSR history, grass
	void RenderView(ViewTarget& target);
	// Editor tools with their own view (the prefab editor) swap in their camera and viewport rectangle while they work,
	// and swap them back after. Swapping the rectangle doesn't resize anything
	void SwapCamera(std::unique_ptr<PerspectiveCamera>& camera) { std::swap(m_camera, camera); }
	void SwapViewportRect(Math::Vector2& position, Math::Vector2& size) { std::swap(m_currentViewportPos, position); std::swap(m_currentViewportSize, size); }
	// The viewport panel moves without resizing when the OS window or the dock layout moves
	void SetViewportPos(const Math::Vector2& position) { m_currentViewportPos = position; }

	InstanceManager*	GetInstanceManager()	{ return &m_instanceManager; }
	GuizmoRenderer*		GetGuizmoRenderer()		{ return &m_guizmoRenderer; }
	LineRenderer*		GetLineRenderer()		{ return &m_lineRenderer; }
	WindowsManager*		GetWindowsManager()		{ return &m_windowsManager; }
	DeviceResources*	GetDeviceResources()	{ return &m_deviceResources; }
	GuiManager*			GetGuiManager()			{ return &m_guiManager; }
	PbrRender*			GetPbrRenderer()		{ return &m_pbrRender; }
	ReflectionProbeManager* GetReflectionProbeManager() { return &m_reflectionProbeManager; }
	IrradianceVolumeManager* GetIrradianceVolumeManager() { return &m_irradianceVolumeManager; }
	PerspectiveCamera*	GetCamera()				{ return m_camera.get(); }

	Math::Vector2	    GetViewportSize() const     { return m_currentViewportSize; }
	Math::Vector2	    GetViewportPos() const     { return m_currentViewportPos; }
	BillboardRenderer m_billboardRenderer;

private:
	WindowsManager m_windowsManager;
	DeviceResources m_deviceResources;
	DeferredPipeline m_deferredPipeline;
	InstanceManager m_instanceManager;
	PbrRender m_pbrRender;
	SkyboxManager m_skyboxManager;
	ShadowManager m_shadowManager;
	LineRenderer m_lineRenderer;
	GuizmoRenderer m_guizmoRenderer;
	GuiManager m_guiManager;
	CloudGenerator m_cloudGenerator;
    FXAA m_FXAA;
	SSAO m_ssao;
	Bloom m_bloom;
	Tonemapper m_tonemapper;
	ScreenSpaceReflections m_ssr;
	ReflectionProbeManager m_reflectionProbeManager;
	IrradianceVolumeManager m_irradianceVolumeManager;
	std::unique_ptr<PerspectiveCamera> m_camera;
	// Swapped in for m_camera while a reflection probe is captured, so everything that asks Render:: for the camera sees it
	std::unique_ptr<PerspectiveCamera> m_captureCamera;
	void CaptureReflectionProbe(ID3D11DeviceContext* context, const ReflectionProbeManager::CaptureJob& job);
	// Draws the lit scene seen from position through one cube face (D3D order) into the top left size x size of the frame's
	// targets, with m_captureCamera swapped in as m_camera
	void RenderCaptureFace(ID3D11DeviceContext* context, const Math::Vector3& position, int face, float size, bool lit = true);

	Math::Vector2 m_currentViewportSize;
	Math::Vector2 m_currentViewportPos;
	// Size of the frame's targets, m_currentViewportSize can be another view's while it is swapped
	Math::Vector2 m_targetSize;
	// RenderView's own viewport sized targets and passes, so the second view has its own resolution. Made on first use,
	// resized when the view's size changes
	struct ViewPipeline
	{
		DeviceResources::ViewportTargets Targets;
		DeferredPipeline Deferred;
		SSAO Ssao;
		Bloom BloomPass;
		Tonemapper TonemapPass;
		Math::Vector2 Size;
	};
	std::unique_ptr<ViewPipeline> m_viewPipeline;

};
