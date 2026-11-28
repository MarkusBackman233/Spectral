#include "Scene.h"
#include "ObjectManager.h"

#include "iRender.h"
#include "IOManager.h"

#include "src/External/DDSTextureLoader/DDSTextureLoader11.h"
#include "DeviceResources.h"
#include "Component.h"
#include "LightComponent.h"
#include "Light.h"

Scene::Scene()
{
	m_lightingSettings.AmbientLight.x = 0.01f;
	m_lightingSettings.AmbientLight.y = 0.01f;
	m_lightingSettings.AmbientLight.z = 0.01f;
	m_lightingSettings.AmbientLight.w = 1.0f;


	m_lightingSettings.FogColor.x = 0.3f;
	m_lightingSettings.FogColor.y = 0.3f;
	m_lightingSettings.FogColor.z = 0.3f;
	m_lightingSettings.FogColor.w = 0.1f;

	m_lightingSettings.ShadowCameraSize = 600.0f;
	m_lightingSettings.NearDepth = 18.0f;
	m_lightingSettings.FarDepth = 524.0f;
	m_lightingSettings.CameraDistance = 335.0f;
	m_lightingSettings.ShadowDistance = 200.0f;
	m_lightingSettings.ShadowCascadeSplit = 0.8f;
	m_lightingSettings.gamma = 2.2f;


	// SSAO never ran before, these are tuned for the working pass. Radius and bias are in world units
	m_lightingSettings.SSAOIntensity = 2.0f;
	m_lightingSettings.SSAORadius = 1.0f;
	m_lightingSettings.SSAOBias = 0.02f;

	m_lightingSettings.SSRIntensity = 1.0f;
	m_lightingSettings.SSRMaxDistance = 40.0f;
	m_lightingSettings.SSRThickness = 0.3f;

	m_lightingSettings.ExposureEV = 0.0f;
	m_lightingSettings.EditorExposureEV = 0.0f;
	m_lightingSettings.BloomIntensity = 0.05f;
	m_lightingSettings.BloomThreshold = 0.0f;
	m_lightingSettings.Tonemapper = 0;
	m_lightingSettings.LookPreset = 0;
	m_lightingSettings.LookOffset = Math::Vector4(0.0f, 0.0f, 0.0f, 0.0f);
	m_lightingSettings.LookSlope = Math::Vector4(1.0f, 1.0f, 1.0f, 0.0f);
	m_lightingSettings.LookPower = Math::Vector4(1.0f, 1.0f, 1.0f, 0.0f);
	m_lightingSettings.LookSaturation = 1.0f;
}

void Scene::LoadSceneSkybox()
{
	auto lockedContext = Render::GetContext();
	//ThrowIfFailed(DirectX::CreateDDSTextureFromFile(Render::GetDevice(), lockedContext.GetContext(), (IOManager::ProjectDirectory / L"DiffuseHDR.dds").c_str(), nullptr, &m_radianceResourceView));
	//ThrowIfFailed(DirectX::CreateDDSTextureFromFile(Render::GetDevice(), lockedContext.GetContext(), (IOManager::ProjectDirectory / L"SpecularHDR.dds").c_str(), nullptr, &m_specularResourceView));
	ThrowIfFailed(DirectX::CreateDDSTextureFromFile(Render::GetDevice(), lockedContext.GetContext(), (IOManager::ExecutableDirectory / L"brdf.dds").c_str(), nullptr, &m_specularIntegrationResourceView));
	//ThrowIfFailed(DirectX::CreateDDSTextureFromFile(Render::GetDevice(), lockedContext.GetContext(), (IOManager::ProjectDirectory / L"EnvHDR.dds").c_str(), nullptr, &m_skyboxResourceView));
}

Light* Scene::GetSun()
{
	
	auto lights = ObjectManager::GetInstance()->GetComponentsOfType(Component::Type::Light);
	for (auto& component : lights)
	{
		auto lightComponent = std::dynamic_pointer_cast<LightComponent>(component.lock());
			
		if (lightComponent->GetLight()->Type == Light::LightType::Directional)
		{
			return lightComponent->GetLight().get();
		}
	}
	return nullptr;
}
