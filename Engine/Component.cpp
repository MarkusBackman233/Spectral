#include "pch.h"
#include "Component.h"
#include "IOManager.h"
#include "ComponentFactory.h"
#include "Logger.h"
#ifdef EDITOR
#include "src/IMGUI/imgui.h"

struct ComponentIcon
{
	const char* Glyph;
	ImU32 Color;
};

// Font Awesome glyphs, indexed by Component::Type
static const ComponentIcon s_componentIcons[] =
{
	{ "\xef\x97\x8d", IM_COL32(230, 120, 90, 255) },  // Rigidbody: ICON_FA_WEIGHT_HANGING
	{ "\xef\x98\x9f", IM_COL32(120, 220, 120, 255) }, // PhysicsShape: ICON_FA_SHAPES
	{ "\xef\x83\x81", IM_COL32(200, 200, 200, 255) }, // Joint: ICON_FA_LINK
	{ "\xef\x86\xb2", IM_COL32(110, 180, 255, 255) }, // Mesh: ICON_FA_CUBE
	{ "\xef\x83\xab", IM_COL32(255, 220, 110, 255) }, // Light: ICON_FA_LIGHTBULB
	{ "\xee\x8b\x8a", IM_COL32(255, 150, 220, 255) }, // Particle: ICON_FA_WAND_MAGIC_SPARKLES
	{ "\xee\x94\xaf", IM_COL32(150, 200, 110, 255) }, // Terrain: ICON_FA_MOUNTAIN_SUN
	{ "\xef\x80\xbd", IM_COL32(180, 180, 255, 255) }, // Camera: ICON_FA_VIDEO
	{ "\xef\x84\xa1", IM_COL32(240, 220, 90, 255) },  // Script: ICON_FA_CODE
	{ "\xef\x95\x94", IM_COL32(100, 210, 230, 255) }, // CharacterController: ICON_FA_PERSON_WALKING
	{ "\xef\x80\xa8", IM_COL32(240, 170, 80, 255) },  // AudioSource: ICON_FA_VOLUME_HIGH
	{ "\xef\x93\x97", IM_COL32(90, 200, 170, 255) },  // NavmeshActor: ICON_FA_ROUTE
	{ "\xef\x86\xbb", IM_COL32(80, 190, 90, 255) },   // Vegetation: ICON_FA_TREE
	{ "\xef\x95\x94", IM_COL32(255, 160, 90, 255) },  // Animator: ICON_FA_PERSON_WALKING
	{ "\xef\x86\xb2", IM_COL32(255, 165, 75, 255) },  // Brush: ICON_FA_CUBE
	{ "\xef\x82\xac", IM_COL32(115, 205, 255, 255) }, // ReflectionProbe: ICON_FA_GLOBE
	{ "\xef\x83\xab", IM_COL32(255, 190, 80, 255) },  // GIVolume: ICON_FA_LIGHTBULB
	{ "\xef\x95\x94", IM_COL32(230, 110, 110, 255) }, // Ragdoll: ICON_FA_PERSON_WALKING
	{ "\xef\x89\x96", IM_COL32(255, 200, 140, 255) }, // ArmIK: ICON_FA_HAND
	{ "\xef\x89\xb9", IM_COL32(90, 200, 170, 255) },  // NavMeshBounds: ICON_FA_MAP
	{ "\xef\x86\xb9", IM_COL32(240, 200, 90, 255) },  // Vehicle: ICON_FA_CAR
	{ "\xef\x89\x95", IM_COL32(240, 180, 120, 255) }, // Grabbable: ICON_FA_HAND_BACK_FIST (U+f255)
	{ "\xef\x92\xbd", IM_COL32(240, 150, 100, 255) }, // Grabber: ICON_FA_HAND_HOLDING (U+f4bd)
	{ "\xef\x86\xb2", IM_COL32(120, 200, 255, 255) }, // CompoundBody: ICON_FA_CUBE
	{ "\xef\x86\xbb", IM_COL32(170, 130, 80, 255) },  // TreePiece: ICON_FA_TREE
	{ "\xef\x83\x81", IM_COL32(170, 130, 80, 255) },  // Rope: ICON_FA_LINK
};
static_assert(IM_ARRAYSIZE(s_componentIcons) == static_cast<size_t>(Component::Type::Num), "Every component type needs an icon");

const char* Component::GetIconGlyph()
{
	const size_t type = static_cast<size_t>(GetComponentType());
	return type < IM_ARRAYSIZE(s_componentIcons) ? s_componentIcons[type].Glyph : nullptr;
}

unsigned int Component::GetIconColor()
{
	const size_t type = static_cast<size_t>(GetComponentType());
	return type < IM_ARRAYSIZE(s_componentIcons) ? s_componentIcons[type].Color : IM_COL32_WHITE;
}

void Component::DisplayComponentIcon()
{
	const char* glyph = GetIconGlyph();
	if (glyph == nullptr)
	{
		return;
	}

	ImGui::SameLine();
	ImGui::PushStyleColor(ImGuiCol_Text, GetIconColor());
	ImGui::TextUnformatted(glyph);
	ImGui::PopStyleColor();
	if (ImGui::IsItemHovered())
	{
		ImGui::SetTooltip("%s", GetComponentName().c_str());
	}
}
#endif // EDITOR
Component::Component(GameObject* gameObject)
	: m_owner(gameObject)
{

}

std::string Component::GetComponentName()
{
	auto it = ComponentFactory::ComponentTypes.find(GetComponentType());
	if (it != ComponentFactory::ComponentTypes.end())
	{
		return it->second;
	}
	
	Logger::Error("Could not find component name!");
	return "Not Found!";
}
