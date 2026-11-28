#pragma once
#include "Undo.h"
#include "DefaultMaterial.h"

// Restores the settings and textures of a material asset
class UndoMaterial :
    public Undo
{
public:
    struct State
    {
        DefaultMaterial::MaterialSettings Settings;
        std::array<std::shared_ptr<Texture>, DefaultMaterial::NumTextures> Textures;
        std::shared_ptr<Shader> CustomShader;
        std::map<std::string, std::shared_ptr<Texture>> ShaderTextures;
        std::map<std::string, Math::Vector4> ShaderParameters;
        std::vector<DefaultMaterial::GroundDetail> GroundDetails;

        static State Capture(DefaultMaterial* material);
        bool operator==(const State& other) const;
    };

    UndoMaterial(std::shared_ptr<DefaultMaterial> material, State previousState);
    ~UndoMaterial() override;

    void Execute() override;

private:
    std::weak_ptr<DefaultMaterial> m_material;
    State m_previousState;
};
