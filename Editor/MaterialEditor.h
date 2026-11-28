#pragma once
#include <memory>
class DefaultMaterial;
class Shader;

class MaterialEditor
{
public:

	static bool RenderGUI(std::shared_ptr<DefaultMaterial> material);
	// Compile status, errors, texture slots and parameters of a project shader
	static void ShaderInfo(std::shared_ptr<Shader> shader);

private:
	// Shader combo (Standard or a project .hlsl), also a drop target for shaders. True when it changed
	static bool ShaderPicker(const std::shared_ptr<DefaultMaterial>& material);
	// The shader's declared textures and Material cbuffer values. True when something changed
	static bool ShaderSlots(const std::shared_ptr<DefaultMaterial>& material);
	static void ShaderStatus(const std::shared_ptr<Shader>& shader);
};

