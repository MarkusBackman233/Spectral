#pragma once
#include <filesystem>
#include <string>

// Imports a Fab / Quixel Megascans surface (a zip, or the folder it was unzipped to) dropped on the editor: the
// textures the standard material uses are written into a folder named after the asset, plus a .material using them.
// Normal maps are converted to the DirectX convention Spectral uses (Megascans ships OpenGL normals), roughness is
// made from gloss when needed.
namespace QuixelImport
{
	// True when the zip or folder holds textures named like a Megascans surface (*_BaseColor / *_Albedo ...)
	bool LooksLikeSurface(const std::filesystem::path& source);
	// Writes the textures and the material into targetFolder / <asset name>. Returns the .material path, empty on failure
	std::filesystem::path Import(const std::filesystem::path& source, const std::filesystem::path& targetFolder);

	// Which way a normal map's green channel points, measured against a height map of the same surface.
	// +1 = OpenGL (green up), -1 = DirectX (green down), 0 = can't tell. Images are 8 bit, normal RGB(A), height 1+ channels
	int DetectNormalConvention(const unsigned char* normal, int normalChannels, const unsigned char* height, int heightChannels, int width, int heightPixels);
}
