#include "MaterialEditor.h"
#include "ResourceManager.h"
#include "DefaultMaterial.h"
#include "src/IMGUI/imgui.h"
#include "Editor.h"
#include "PropertyWindowFactory.h"
#include "Thumbnail.h"
#include "UndoMaterial.h"
#include "Shader.h"
#include "Model.h"
#include <algorithm>

void MaterialEditor::ShaderStatus(const std::shared_ptr<Shader>& shader)
{
    const ImVec4 red(1.0f, 0.35f, 0.35f, 1.0f);
    const ImVec4 yellow(1.0f, 0.8f, 0.3f, 1.0f);
    const ImVec4 green(0.45f, 0.9f, 0.45f, 1.0f);
    if (!shader->GetPixelShader())
    {
        ImGui::TextColored(red, "Not compiled, materials draw with the standard shader");
    }
    else if (shader->LastCompileFailed())
    {
        ImGui::TextColored(red, "Compile failed, the last version that compiled is in use");
    }
    else if (shader->HasError())
    {
        ImGui::TextColored(yellow, "Compiled with problems");
    }
    else
    {
        ImGui::TextColored(green, "Compiled");
    }
    if (shader->HasError())
    {
        // Read only text box, so the compiler output can be selected and copied
        std::string text = shader->GetError();
        const float lines = static_cast<float>(std::min<size_t>(12, std::count(text.begin(), text.end(), '\n') + 2));
        ImGui::PushStyleColor(ImGuiCol_Text, shader->LastCompileFailed() ? red : yellow);
        ImGui::InputTextMultiline("##ShaderErrors", text.data(), text.size() + 1, ImVec2(-1.0f, ImGui::GetTextLineHeight() * lines), ImGuiInputTextFlags_ReadOnly);
        ImGui::PopStyleColor();
    }
    if (!shader->GetTransparentError().empty())
    {
        ImGui::TextColored(yellow, "Transparent variant doesn't compile, transparent materials use the standard shader");
        std::string text = shader->GetTransparentError();
        const float lines = static_cast<float>(std::min<size_t>(8, std::count(text.begin(), text.end(), '\n') + 2));
        ImGui::PushStyleColor(ImGuiCol_Text, yellow);
        ImGui::InputTextMultiline("##TransparentErrors", text.data(), text.size() + 1, ImVec2(-1.0f, ImGui::GetTextLineHeight() * lines), ImGuiInputTextFlags_ReadOnly);
        ImGui::PopStyleColor();
    }
}

void MaterialEditor::ShaderInfo(std::shared_ptr<Shader> shader)
{
    ImGui::PushID(shader.get());
    ShaderStatus(shader);
    if (shader->GetPixelShader())
    {
        ImGui::TextDisabled(shader->GetVertexShader() ? "Stages: VSMain + PSMain" : "Stages: PSMain (no VSMain, the engine's vertex shader runs)");
    }
    if (!shader->GetTextures().empty())
    {
        ImGui::SeparatorText("Textures");
        for (const Shader::TextureSlot& slot : shader->GetTextures())
        {
            std::string stages;
            if (slot.VertexSlot >= 0)
            {
                stages += "vertex t" + std::to_string(slot.VertexSlot);
            }
            if (slot.PixelSlot >= 0)
            {
                stages += (stages.empty() ? "pixel t" : ", pixel t") + std::to_string(slot.PixelSlot);
            }
            ImGui::BulletText("%s  (%s)", slot.Name.c_str(), stages.c_str());
        }
    }
    if (!shader->GetParameters().empty())
    {
        ImGui::SeparatorText("Parameters");
        static const char* typeNames[] = { "", "float", "float2", "float3", "float4" };
        for (const Shader::Parameter& parameter : shader->GetParameters())
        {
            ImGui::BulletText("%s %s", typeNames[parameter.Components], parameter.Name.c_str());
        }
    }
    if (shader->GetPixelShader() && shader->GetTextures().empty() && shader->GetParameters().empty())
    {
        ImGui::TextDisabled("No textures or Material parameters used");
    }
    ImGui::PopID();
}

bool MaterialEditor::ShaderPicker(const std::shared_ptr<DefaultMaterial>& material)
{
    auto current = material->GetShader();
    std::shared_ptr<Shader> picked = current;
    const std::string preview = current ? current->GetFilename() : "Standard";
    if (ImGui::BeginCombo("Shader", preview.c_str()))
    {
        if (ImGui::Selectable("Standard", !current))
        {
            picked = nullptr;
        }
        auto shaders = ResourceManager::GetInstance()->GetResources<Shader>();
        shaders.erase(std::remove(shaders.begin(), shaders.end(), nullptr), shaders.end());
        std::sort(shaders.begin(), shaders.end(), [](const auto& a, const auto& b) { return a->GetFilename() < b->GetFilename(); });
        for (const auto& shader : shaders)
        {
            if (ImGui::Selectable(shader->GetFilename().c_str(), shader == current))
            {
                picked = shader;
            }
        }
        ImGui::EndCombo();
    }
    std::shared_ptr<Shader> dropped;
    if (Editor::GetInstance()->GetDropResource(dropped))
    {
        picked = dropped;
    }
    ImGui::SetItemTooltip("Standard = the engine's PBR shader. Project shaders are .hlsl files (asset browser > Create > HLSL Shader)");
    if (picked != current)
    {
        material->SetShader(picked);
        return true;
    }
    return false;
}

bool MaterialEditor::ShaderSlots(const std::shared_ptr<DefaultMaterial>& material)
{
    auto shader = material->GetShader();
    bool changed = false;
    ShaderStatus(shader);

    for (const Shader::TextureSlot& slot : shader->GetTextures())
    {
        ImGui::PushID(slot.Name.c_str());
        auto& textures = material->GetShaderTextures();
        auto found = textures.find(slot.Name);
        std::shared_ptr<Texture> texture = found != textures.end() ? found->second : nullptr;
        // Runs after this function returned, when a texture is picked in the property window
        auto onSelectedTexture = [material, name = slot.Name](std::shared_ptr<Texture> selectedTexture)
        {
            const UndoMaterial::State stateBeforeSelection = UndoMaterial::State::Capture(material.get());
            material->GetShaderTextures()[name] = selectedTexture;
            Editor::GetInstance()->AddUndoAction(std::make_shared<UndoMaterial>(material, stateBeforeSelection));
            material->SetUnsaved();
        };
        if (texture && texture->GetResourceView().Get())
        {
            ImGui::Text("%s: %s", slot.Name.c_str(), texture->GetFilename().c_str());
            if (ImGui::ImageButton("##Texture", texture->GetResourceView().Get(), Editor::GetInstance()->GetDefaultTextureSize()))
            {
                PropertyWindowFactory::SelectTexture(onSelectedTexture, texture->GetFilename());
            }
        }
        else
        {
            ImGui::Text("%s: Not selected", slot.Name.c_str());
            if (ImGui::Button("##Texture", Editor::GetInstance()->GetDefaultTextureSize()))
            {
                PropertyWindowFactory::SelectTexture(onSelectedTexture);
            }
        }
        std::shared_ptr<Texture> droppedTexture;
        if (Editor::GetInstance()->GetDropResource(droppedTexture))
        {
            textures[slot.Name] = droppedTexture;
            changed = true;
        }
        if (texture)
        {
            ImGui::SameLine();
            if (ImGui::SmallButton("Clear"))
            {
                textures.erase(slot.Name);
                changed = true;
            }
        }
        ImGui::Separator();
        ImGui::PopID();
    }

    if (!shader->GetParameters().empty())
    {
        ImGui::SeparatorText("Shader Parameters");
    }
    for (const Shader::Parameter& parameter : shader->GetParameters())
    {
        ImGui::PushID(parameter.Name.c_str());
        Math::Vector4 value = material->GetShaderParameter(parameter);
        bool edited = false;
        if (parameter.IsColor())
        {
            edited = parameter.Components == 3 ? ImGui::ColorEdit3(parameter.Name.c_str(), &value.x, ImGuiColorEditFlags_Float)
                                               : ImGui::ColorEdit4(parameter.Name.c_str(), &value.x, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_AlphaBar);
        }
        else
        {
            edited = ImGui::DragScalarN(parameter.Name.c_str(), ImGuiDataType_Float, &value.x, parameter.Components, 0.01f);
        }
        if (edited)
        {
            material->GetShaderParameters()[parameter.Name] = value;
            changed = true;
        }
        // Values left at the shader's default follow it when the shader's initializer changes
        if (material->GetShaderParameters().count(parameter.Name))
        {
            ImGui::SameLine();
            if (ImGui::SmallButton("Reset"))
            {
                material->GetShaderParameters().erase(parameter.Name);
                changed = true;
            }
            ImGui::SetItemTooltip("Back to the shader's default value");
        }
        ImGui::PopID();
    }
    if (!shader->GetPixelShader())
    {
        ImGui::TextDisabled("Texture slots and parameters show up once the shader compiles");
    }
    ImGui::Separator();
    return changed;
}
bool MaterialEditor::RenderGUI(std::shared_ptr<DefaultMaterial> material)
{

    ImGui::SetWindowFontScale(1.4f);
    ImGui::SeparatorText(material->GetFilename().c_str());

    static char chars[255]{};

    if (ImGui::InputText("Name: ", chars, 255, ImGuiInputTextFlags_EnterReturnsTrue))
    {
        // Renamed like in the asset browser, so references are updated and it can be undone
        std::filesystem::path newName = std::string(chars);
        newName.replace_extension(material->GetPath().extension());
        Editor::GetInstance()->GetAssetBrowser()->RenameAsset(material->GetPath(), newName.string());
    }

    ImGui::SetWindowFontScale(1.0f);

    ImGui::PushID(material.get());
    const UndoMaterial::State previousState = UndoMaterial::State::Capture(material.get());
    bool isDisabled = material->GetFilename() == "Default.material";

    if (isDisabled)
    {
        ImGui::BeginDisabled();
    }

    bool changed = false;

    enum TextureType
    {
        Albedo,
        Normal,
        Roughness,
        Metallic,
        AmbientOcclusion
    };

    static std::vector<std::pair<std::string, TextureType>> texturesNonCombined{
        {"Albedo", TextureType::Albedo},
        {"Normal", TextureType::Normal},
        {"Roughness", TextureType::Roughness},
        {"Metallic", TextureType::Metallic},
        {"Ao", TextureType::AmbientOcclusion},
    };
    static std::vector<std::pair<std::string, TextureType>> texturesCombined{
        {"Albedo", TextureType::Albedo},
        {"Normal", TextureType::Normal},
        {"MRO", TextureType::Roughness},
    };
    std::vector<std::pair<std::string, TextureType>>* textures = nullptr;


    if (material->GetMaterialSettings().CombinedMaterialTexture)
    {
        textures = &texturesCombined;
    }
    else
    {
        textures = &texturesNonCombined;
    }

    changed |= ShaderPicker(material);

    if (material->GetShader())
    {
        changed |= ShaderSlots(material);
    }
    else
    {
    changed |= ImGui::Checkbox("Combined Material Texture", &material->GetMaterialSettings().CombinedMaterialTexture);

    for (const auto& [textureName, textureId] : *textures)
    {
        auto texture = material->GetTexture(textureId);
        // Runs after this function returned, when a texture is picked in the property window
        auto onSelectedTexture = [material, textureId = textureId](std::shared_ptr<Texture> selectedTexture)
        {
            const UndoMaterial::State stateBeforeSelection = UndoMaterial::State::Capture(material.get());
            material->SetTexture(textureId, selectedTexture);
            Editor::GetInstance()->AddUndoAction(std::make_shared<UndoMaterial>(material, stateBeforeSelection));
            ThumbnailManager::RegenerateThumbnail(material.get());
            material->SetUnsaved();
        };
        if (texture && texture->GetResourceView().Get())
        {
            auto selectedTextureName = texture->GetFilename();
            ImGui::Text(std::string(textureName + ": " + selectedTextureName).c_str());
            auto resource = texture->GetResourceView().Get();
            if (ImGui::ImageButton(textureName.c_str(), resource, Editor::GetInstance()->GetDefaultTextureSize()))
            {

                PropertyWindowFactory::SelectTexture(onSelectedTexture, selectedTextureName);

            }
        }
        else
        {
            ImGui::Text(std::string(textureName + ": Not selected").c_str());

            if (ImGui::Button(std::string("##" + textureName).c_str(), Editor::GetInstance()->GetDefaultTextureSize()))
            {
                PropertyWindowFactory::SelectTexture(onSelectedTexture);
            }
        }

        

        std::shared_ptr<Texture> droppedTexture;
        if (Editor::GetInstance()->GetDropResource(droppedTexture))
        {
            material->SetTexture(textureId, droppedTexture);
            changed |= true;
        }

        ImGui::Separator();
    }
    }

    changed |= ImGui::DragFloat("Roughness", &material->GetMaterialSettings().Roughness, 0.05f, 0.0f, 1.0f);
    changed |= ImGui::DragFloat("Metallic", &material->GetMaterialSettings().Metallic, 0.05f, 0.0f, 1.0f);
    changed |= ImGui::DragFloat("TexelDensity", &material->GetMaterialSettings().TexelDensity, 0.05f, 0.0f, 100.0f);
    changed |= ImGui::DragFloat2("UV Offset", &material->GetMaterialSettings().UVOffset.x, 0.01f);
    ImGui::SetItemTooltip("Moves the textures, in whole textures (0.5 = half a texture). Added after TexelDensity");
    changed |= ImGui::Checkbox("World Space UV", &material->GetMaterialSettings().WorldSpaceUV);
    changed |= ImGui::Checkbox("Backface Culling", &material->GetMaterialSettings().BackfaceCulling);
    changed |= ImGui::Checkbox("Linear Filtering", &material->GetMaterialSettings().LinearFiltering);
    int& blendMode = material->GetMaterialSettings().BlendMode;
    if (ImGui::BeginCombo("Blend Mode", DefaultMaterial::GetBlendModeName(blendMode)))
    {
        for (int mode = 0; mode < DefaultMaterial::NumBlendModes; mode++)
        {
            if (ImGui::Selectable(DefaultMaterial::GetBlendModeName(mode), mode == blendMode) && mode != blendMode)
            {
                blendMode = mode;
                changed = true;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("Opaque: alpha under 0.1 is cut out (or dithered).\nTransparent: blended by alpha (base color texture alpha * Color alpha), reflections stay. Shadows are dithered by alpha.\nAdditive: added to what is behind it (glow), no shadow.\nTransparent surfaces are sorted by their center, drawn after the lighting and don't block GI.");
    if (blendMode == DefaultMaterial::Opaque)
    {
        changed |= ImGui::Checkbox("Dithered Alpha", &material->GetMaterialSettings().DitheredAlpha);
        ImGui::SetItemTooltip("Alpha (base color texture alpha * Color alpha) as a pattern of opaque pixels, also in the shadows.\nOff = pixels under 0.1 alpha are cut out");
    }
    changed |= ImGui::ColorPicker4("Color", &material->GetMaterialSettings().Color.x, Editor::ColorPickerMask);

    // Tiny meshes a terrain scatters around the camera where this material is painted
    if (ImGui::CollapsingHeader("Ground Details", material->GetGroundDetails().empty() ? 0 : ImGuiTreeNodeFlags_DefaultOpen))
    {
        ImGui::TextDisabled("Pebbles, twigs, leaves: scattered on terrain layers painted with this material,\nnear the camera only, no collision");
        auto& details = material->GetGroundDetails();
        int remove = -1;
        for (int i = 0; i < static_cast<int>(details.size()); i++)
        {
            DefaultMaterial::GroundDetail& detail = details[i];
            ImGui::PushID(i);
            ImGui::Separator();
            std::shared_ptr<Model> model = detail.Model.empty() ? nullptr : ResourceManager::GetInstance()->GetResource<Model>(detail.Model);
            if (model)
            {
                ImGui::Image(ThumbnailManager::GetThumbnail(model.get())->GetSRV(), ImVec2(48.0f, 48.0f));
            }
            else
            {
                ImGui::Button("Drop\nmodel", ImVec2(56.0f, 48.0f));
            }
            std::shared_ptr<Model> dropped;
            if (Editor::GetInstance()->GetDropResource(dropped) && dropped)
            {
                detail.Model = dropped->GetFilename();
                changed = true;
            }
            ImGui::SameLine();
            ImGui::BeginGroup();
            ImGui::TextUnformatted(detail.Model.empty() ? "No model" : detail.Model.c_str());
            if (ImGui::SmallButton("Remove"))
            {
                remove = i;
            }
            ImGui::EndGroup();
            changed |= ImGui::DragFloat("Density", &detail.Density, 0.05f, 0.0f, 200.0f, "%.2f / m2");
            ImGui::SetItemTooltip("Copies per square meter where the layer is fully painted, fewer where it blends out");
            changed |= ImGui::DragFloatRange2("Scale", &detail.ScaleMin, &detail.ScaleMax, 0.01f, 0.01f, 20.0f, "%.2f", "%.2f");
            changed |= ImGui::SliderFloat("Align To Ground", &detail.AlignToGround, 0.0f, 1.0f);
            changed |= ImGui::DragFloat("Sink", &detail.Sink, 0.005f, -1.0f, 1.0f, "%.3f m");
            ImGui::SetItemTooltip("How far into the ground, at scale 1");
            changed |= ImGui::Checkbox("Cast Shadows", &detail.CastShadows);
            ImGui::SetItemTooltip("Off by default: tiny meshes in the sun's shadow maps cost more than they show");
            ImGui::PopID();
        }
        if (remove >= 0)
        {
            details.erase(details.begin() + remove);
            changed = true;
        }
        if (ImGui::Button("Add Ground Detail"))
        {
            details.emplace_back();
            changed = true;
        }
    }

    if (isDisabled)
    {
        ImGui::EndDisabled();
    }

    if (changed)
    {
        ThumbnailManager::RegenerateThumbnail(material.get());
        material->SetUnsaved();
    }
    if (!(UndoMaterial::State::Capture(material.get()) == previousState))
    {
        Editor::GetInstance()->RecordEdit(material.get(), [&]() { return std::make_shared<UndoMaterial>(material, previousState); });
    }

    ImGui::PopID();

    return changed;
}
