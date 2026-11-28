#include "UndoMaterial.h"
#include "Thumbnail.h"

UndoMaterial::State UndoMaterial::State::Capture(DefaultMaterial* material)
{
    State state;
    state.Settings = material->GetMaterialSettings();
    for (int i = 0; i < DefaultMaterial::NumTextures; i++)
    {
        state.Textures[i] = material->GetTexture(i);
    }
    state.CustomShader = material->GetShader();
    state.ShaderTextures = material->GetShaderTextures();
    state.ShaderParameters = material->GetShaderParameters();
    state.GroundDetails = material->GetGroundDetails();
    return state;
}

bool UndoMaterial::State::operator==(const State& other) const
{
    const auto& a = Settings;
    const auto& b = other.Settings;
    const auto sameParameters = [&]()
    {
        if (ShaderParameters.size() != other.ShaderParameters.size())
        {
            return false;
        }
        for (const auto& [name, value] : ShaderParameters)
        {
            auto it = other.ShaderParameters.find(name);
            if (it == other.ShaderParameters.end() || it->second.x != value.x || it->second.y != value.y || it->second.z != value.z || it->second.w != value.w)
            {
                return false;
            }
        }
        return true;
    };
    return Textures == other.Textures && GroundDetails == other.GroundDetails &&
        CustomShader == other.CustomShader && ShaderTextures == other.ShaderTextures && sameParameters() &&
        a.Roughness == b.Roughness && a.Metallic == b.Metallic && a.TexelDensity == b.TexelDensity &&
        a.Color.x == b.Color.x && a.Color.y == b.Color.y && a.Color.z == b.Color.z && a.Color.w == b.Color.w &&
        a.BackfaceCulling == b.BackfaceCulling && a.LinearFiltering == b.LinearFiltering &&
        a.CombinedMaterialTexture == b.CombinedMaterialTexture && a.WorldSpaceUV == b.WorldSpaceUV &&
        a.DitheredAlpha == b.DitheredAlpha && a.BlendMode == b.BlendMode &&
        a.UVOffset.x == b.UVOffset.x && a.UVOffset.y == b.UVOffset.y;
}

UndoMaterial::UndoMaterial(std::shared_ptr<DefaultMaterial> material, State previousState)
    : m_material(material)
    , m_previousState(std::move(previousState))
{
}

UndoMaterial::~UndoMaterial()
{
}

void UndoMaterial::Execute()
{
    // Not kept alive, the asset may have been deleted since
    auto material = m_material.lock();
    if (!material)
    {
        return;
    }
    material->GetMaterialSettings() = m_previousState.Settings;
    for (int i = 0; i < DefaultMaterial::NumTextures; i++)
    {
        material->SetTexture(i, m_previousState.Textures[i]);
    }
    material->SetShader(m_previousState.CustomShader);
    material->GetShaderTextures() = m_previousState.ShaderTextures;
    material->GetShaderParameters() = m_previousState.ShaderParameters;
    material->GetGroundDetails() = m_previousState.GroundDetails;
    material->SetUnsaved();
    ThumbnailManager::RegenerateThumbnail(material.get());
}
