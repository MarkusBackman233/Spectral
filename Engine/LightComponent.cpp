#include "LightComponent.h"
#include "iRender.h"
#include "ResourceManager.h"
#include "Editor.h"
#include "GameObject.h"
#include "Texture.h"
#include "Light.h"
#include "MathFunctions.h"



LightComponent::LightComponent(GameObject* owner)
	: Component(owner)
{
	m_light = std::make_shared<Light>();
	m_light->Type = Light::LightType::Point;
	m_light->Color.r = 255;
	m_light->Color.g = 255;
	m_light->Color.b = 255;
	m_light->Color.a = 255;
	m_light->Attenuation = 40.0f;
}


LightComponent::LightComponent(GameObject* owner, LightComponent* LightComponent)
	: Component(owner)
{
	SetLight(LightComponent->GetLight());
}

void LightComponent::Update(float deltaTime)
{

}

void LightComponent::Start()
{
	m_initialLight = *m_light;
	m_hasInitialLight = true;
	m_enabled = true;
}

void LightComponent::Reset()
{
	if (m_hasInitialLight)
	{
		*m_light = m_initialLight;
	}
	m_enabled = true;
}

void LightComponent::SetColor(int r, int g, int b)
{
	m_light->Color.r = static_cast<uint8_t>(std::clamp(r, 0, 255));
	m_light->Color.g = static_cast<uint8_t>(std::clamp(g, 0, 255));
	m_light->Color.b = static_cast<uint8_t>(std::clamp(b, 0, 255));
}

void LightComponent::SetAttenuation(float attenuation)
{
	m_light->Attenuation = std::max(attenuation, 0.0f);
}

float LightComponent::GetAttenuation() const
{
	return m_light->Attenuation;
}

void LightComponent::SetConeAngles(float innerDegrees, float outerDegrees)
{
	// The spot shadow is a perspective projection with a field of view of twice the outer angle, it has to stay below 180
	m_light->OuterConeAngle = std::clamp(outerDegrees, 1.0f, 89.0f);
	m_light->InnerConeAngle = std::clamp(innerDegrees, 0.0f, m_light->OuterConeAngle);
}

void LightComponent::Render()
{
	m_light->Position = m_owner->GetWorldMatrix().GetPosition();
	m_light->Direction = m_owner->GetWorldMatrix().GetFront();
	if (m_enabled)
	{
		Render::DrawLight(m_light.get());
	}
}


void LightComponent::SetLight(std::shared_ptr<Light> light)
{
	m_light = std::make_shared<Light>(*light.get());
}

Json::Object LightComponent::SaveComponent()
{
	Json::Object object;
	object.emplace("Type", static_cast<int>(m_light->Type));
	object.emplace("Color", Json::Array{ m_light->Color.r, m_light->Color.g ,m_light->Color.b ,m_light->Color.a });
	object.emplace("Attenuation", m_light->Attenuation);
	object.emplace("InnerConeAngle", m_light->InnerConeAngle);
	object.emplace("OuterConeAngle", m_light->OuterConeAngle);
	object.emplace("CastShadows", m_light->CastShadows);

	return std::move(object);
}

void LightComponent::LoadComponent(const rapidjson::Value& object)
{
	if (object.HasMember("Type"))
	{
		m_light->Type = static_cast<Light::LightType>(object["Type"].GetInt());
	}
	const rapidjson::Value& jsonColor = object["Color"];
	m_light->Color.r = jsonColor[0].GetInt();
	m_light->Color.g = jsonColor[1].GetInt();
	m_light->Color.b = jsonColor[2].GetInt();
	m_light->Color.a = jsonColor[3].GetInt();
	m_light->Attenuation = object["Attenuation"].GetFloat();
	// Older scenes have no cone or shadow settings and keep the defaults
	if (object.HasMember("InnerConeAngle") && object.HasMember("OuterConeAngle"))
	{
		SetConeAngles(object["InnerConeAngle"].GetFloat(), object["OuterConeAngle"].GetFloat());
	}
	if (object.HasMember("CastShadows") && object["CastShadows"].IsBool())
	{
		m_light->CastShadows = object["CastShadows"].GetBool();
	}
}

#ifdef EDITOR
void LightComponent::ComponentEditor()
{
	const char* items[] = { "Point","Directional","Spot" };
	int selectedLightType = static_cast<int>(m_light->Type);
	if (ImGui::Combo("Light Type", &selectedLightType, items, IM_ARRAYSIZE(items)))
	{
		GetLight()->Type = static_cast<Light::LightType>(selectedLightType);
	}

	//if (m_light->Type == Light::LightType::Point)
	{
		float colorRGBA[4]{ (float)GetLight()->Color.r / 255,(float)GetLight()->Color.g / 255 ,(float)GetLight()->Color.b / 255,(float)GetLight()->Color.a / 255 };
		if (ImGui::ColorPicker4("Light Color", colorRGBA, Editor::ColorPickerMask))
		{
			GetLight()->Color.r = static_cast<int>(colorRGBA[0] * 255);
			GetLight()->Color.g = static_cast<int>(colorRGBA[1] * 255);
			GetLight()->Color.b = static_cast<int>(colorRGBA[2] * 255);
			GetLight()->Color.a = static_cast<int>(colorRGBA[3] * 255);
		}

		ImGui::DragFloat("Attenuation", &m_light->Attenuation, 1.0f, 0.0f, 100000.0f);
	}

	if (m_light->Type == Light::LightType::Spot)
	{
		float inner = m_light->InnerConeAngle;
		float outer = m_light->OuterConeAngle;
		const bool innerChanged = ImGui::DragFloat("Inner Cone Angle", &inner, 0.25f, 0.0f, 89.0f, "%.1f deg");
		const bool outerChanged = ImGui::DragFloat("Outer Cone Angle", &outer, 0.25f, 1.0f, 89.0f, "%.1f deg");
		if (innerChanged || outerChanged)
		{
			// Dragging the inner angle past the outer one pushes the outer angle along instead of stopping
			if (innerChanged && inner > outer)
			{
				outer = inner;
			}
			SetConeAngles(inner, outer);
		}
	}

	if (m_light->Type != Light::LightType::Directional)
	{
		ImGui::Checkbox("Cast Shadows", &m_light->CastShadows);
		if (ImGui::IsItemHovered())
		{
			ImGui::SetTooltip("Keeps the light from shining through walls. On by default.\nThe 16 point lights and 8 spot lights closest to the camera get shadows, the others are lit without.\nTurn it off for small lights that can't reach a wall, it saves a shadow map.");
		}
	}
}
const char* LightComponent::GetIconGlyph()
{
	return m_light->Type == Light::LightType::Directional ? "\xef\x86\x85" : "\xef\x83\xab"; // ICON_FA_SUN : ICON_FA_LIGHTBULB
}

unsigned int LightComponent::GetIconColor()
{
	// Tinted by the light color so lights are easy to tell apart
	const auto color = m_light->Color.GetNormalizedColor();
	return ImGui::ColorConvertFloat4ToU32(ImVec4(color.x, color.y, color.z, 1.0f));
}

void LightComponent::DrawGizmos(bool selected)
{
	const auto& matrix = m_owner->GetWorldMatrix();
	const Math::Vector3 position = matrix.GetPosition();
	Math::Vector4 color = m_light->Color.GetNormalizedColor();
	color.w = selected ? 1.0f : 0.6f;

	if (m_light->Type == Light::LightType::Directional)
	{
		Render::DrawArrow(position, position + matrix.GetFront() * 3.0f, color);
		if (selected)
		{
			// A ring of parallel rays makes the direction readable from any angle
			const Math::Vector3 right = -matrix.GetLeft();
			const Math::Vector3 up = matrix.GetUp();
			Render::DrawWireCircle(position, right, up, 0.75f, color);
			for (int i = 0; i < 4; i++)
			{
				const float angle = Math::HalfPI * static_cast<float>(i);
				const Math::Vector3 offset = right * (cosf(angle) * 0.75f) + up * (sinf(angle) * 0.75f);
				Render::DrawLine(position + offset, position + offset + matrix.GetFront() * 2.0f, color);
			}
		}
	}
	else if (m_light->Type == Light::LightType::Spot)
	{
		const Math::Vector3 front = matrix.GetFront();
		Render::DrawArrow(position, position + front * 1.5f, color);
		if (selected)
		{
			// Cone out to where the intensity falls below full strength, like the point light sphere
			const Math::Vector3 right = -matrix.GetLeft();
			const Math::Vector3 up = matrix.GetUp();
			const float length = std::max(sqrtf(std::max(m_light->Attenuation, 0.0f)), 0.5f);
			const auto drawCone = [&](float angleDegrees, const Math::Vector4& coneColor)
			{
				const float radius = length * tanf(Math::ConvertToRadians(angleDegrees));
				const Math::Vector3 center = position + front * length;
				Render::DrawWireCircle(center, right, up, radius, coneColor);
				for (int i = 0; i < 4; i++)
				{
					const float angle = Math::HalfPI * static_cast<float>(i);
					Render::DrawLine(position, center + right * (cosf(angle) * radius) + up * (sinf(angle) * radius), coneColor);
				}
			};
			drawCone(m_light->OuterConeAngle, color);
			Math::Vector4 innerColor = color;
			innerColor.w *= 0.4f;
			drawCone(m_light->InnerConeAngle, innerColor);
		}
	}
	else if (selected)
	{
		// Intensity is attenuation / distance^2, the sphere marks where it falls below full strength
		Render::DrawWireSphere(position, sqrtf(std::max(m_light->Attenuation, 0.0f)), color);
	}
}
#endif