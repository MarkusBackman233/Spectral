#include "CameraComponent.h"
#include "GameObject.h"
#include "iRender.h"
#include "Editor.h"
#include "PerspectiveCamera.h"
#include "MathFunctions.h"
#include <algorithm>

CameraComponent::CameraComponent(GameObject* owner)
	: Component(owner)
{
}

CameraComponent::CameraComponent(GameObject* owner, CameraComponent* camera)
	: Component(owner)
	, m_fov(camera->m_fov)
	, m_autoExposure(camera->m_autoExposure)
{
}

void CameraComponent::Render()
{
}

Json::Object CameraComponent::SaveComponent()
{
	Json::Object object;
	object.emplace("Fov", m_fov);
	object.emplace("AutoExposure", m_autoExposure.Enabled);
	object.emplace("ExposureCompensation", m_autoExposure.CompensationEV);
	object.emplace("ExposureMinEV", m_autoExposure.MinEV);
	object.emplace("ExposureMaxEV", m_autoExposure.MaxEV);
	object.emplace("ExposureBrightSpeed", m_autoExposure.BrightAdaptSpeed);
	object.emplace("ExposureDarkSpeed", m_autoExposure.DarkAdaptSpeed);
	return std::move(object);
}

void CameraComponent::LoadComponent(const rapidjson::Value& object)
{
	// Older scenes saved nothing for cameras and keep the defaults
	auto loadFloat = [&object](const char* name, float& value)
	{
		if (object.HasMember(name) && object[name].IsNumber())
		{
			value = object[name].GetFloat();
		}
	};
	loadFloat("Fov", m_fov);
	if (object.HasMember("AutoExposure") && object["AutoExposure"].IsBool())
	{
		m_autoExposure.Enabled = object["AutoExposure"].GetBool();
	}
	loadFloat("ExposureCompensation", m_autoExposure.CompensationEV);
	loadFloat("ExposureMinEV", m_autoExposure.MinEV);
	loadFloat("ExposureMaxEV", m_autoExposure.MaxEV);
	loadFloat("ExposureBrightSpeed", m_autoExposure.BrightAdaptSpeed);
	loadFloat("ExposureDarkSpeed", m_autoExposure.DarkAdaptSpeed);
}

float CameraComponent::GetFov() const
{
	return m_fov;
}

#ifdef EDITOR
void CameraComponent::DrawGizmos(bool selected)
{
	// The game camera copies the owner matrix, so preview it with the render camera's projection
	float fov = Math::ConvertToRadians(60.0f);
	float aspectRatio = 16.0f / 9.0f;
	if (auto* camera = dynamic_cast<PerspectiveCamera*>(Render::GetCamera()))
	{
		fov = camera->m_fov;
		aspectRatio = camera->m_aspectRatio;
	}
	const Math::Vector4 color = selected ? Math::Vector4(0.75f, 0.75f, 1.0f, 1.0f) : Math::Vector4(0.75f, 0.75f, 1.0f, 0.5f);
	Render::DrawWireFrustum(m_owner->GetWorldMatrix(), fov, aspectRatio, 0.1f, selected ? 4.0f : 1.5f, color);
}


void CameraComponent::ComponentEditor()
{
	ImGui::DragFloat("fov", &m_fov, 0.05f, 0.0f, 100.0f);

	ImGui::Checkbox("Auto Exposure", &m_autoExposure.Enabled);
	ImGui::SetItemTooltip("Adapts the exposure to the brightness of the view while playing, like eyes do.\nThe scene's Exposure EV is still applied on top");
	if (m_autoExposure.Enabled)
	{
		ImGui::DragFloat("Compensation EV", &m_autoExposure.CompensationEV, 0.05f, -10.0f, 10.0f, "%.2f");
		ImGui::SetItemTooltip("Stops added to the metered exposure, + is brighter");
		ImGui::DragFloat("Min EV", &m_autoExposure.MinEV, 0.05f, -16.0f, m_autoExposure.MaxEV, "%.2f");
		ImGui::SetItemTooltip("Lowest exposure, how far a very bright view can be darkened");
		ImGui::DragFloat("Max EV", &m_autoExposure.MaxEV, 0.05f, m_autoExposure.MinEV, 16.0f, "%.2f");
		ImGui::SetItemTooltip("Highest exposure, how far a dark view can be brightened");
		ImGui::DragFloat("Bright Adapt Speed", &m_autoExposure.BrightAdaptSpeed, 0.02f, 0.0f, 20.0f, "%.2f");
		ImGui::SetItemTooltip("How fast the exposure follows when the view gets brighter, 0 = instantly");
		ImGui::DragFloat("Dark Adapt Speed", &m_autoExposure.DarkAdaptSpeed, 0.02f, 0.0f, 20.0f, "%.2f");
		ImGui::SetItemTooltip("How fast the exposure follows when the view gets darker, 0 = instantly");
		m_autoExposure.MaxEV = std::max(m_autoExposure.MaxEV, m_autoExposure.MinEV);
	}
}

#endif // EDITOR
