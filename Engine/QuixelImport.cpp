#include "QuixelImport.h"
#include "Logger.h"
#include "ResourceManager.h"
#include "DefaultMaterial.h"
#include "IOManager.h"
#include "src/External/stb_image.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <vector>

namespace
{
    namespace fs = std::filesystem;

    // ---- A minimal zip reader: the central directory, stored and deflated entries (deflate through stb_image's
    // decoder, which the engine already has for PNGs). No zip64, Megascans zips are far below 4 GB
    struct ZipEntry
    {
        std::string Name;
        uint16_t Method = 0;
        uint32_t CompressedSize = 0;
        uint32_t Size = 0;
        uint32_t LocalOffset = 0;
    };

    uint16_t Read16(const std::vector<uint8_t>& data, size_t at)
    {
        return static_cast<uint16_t>(data[at] | (data[at + 1] << 8));
    }

    uint32_t Read32(const std::vector<uint8_t>& data, size_t at)
    {
        return static_cast<uint32_t>(data[at]) | (static_cast<uint32_t>(data[at + 1]) << 8) |
            (static_cast<uint32_t>(data[at + 2]) << 16) | (static_cast<uint32_t>(data[at + 3]) << 24);
    }

    bool ReadWholeFile(const fs::path& file, std::vector<uint8_t>& out)
    {
        std::ifstream stream(file, std::ios::binary | std::ios::ate);
        if (!stream)
        {
            return false;
        }
        const std::streamsize size = stream.tellg();
        if (size <= 0)
        {
            return false;
        }
        out.resize(static_cast<size_t>(size));
        stream.seekg(0);
        return static_cast<bool>(stream.read(reinterpret_cast<char*>(out.data()), size));
    }

    bool ReadZipDirectory(const std::vector<uint8_t>& data, std::vector<ZipEntry>& entries)
    {
        // End of central directory: 22 bytes plus a comment of up to 64 KB at the end of the file
        if (data.size() < 22)
        {
            return false;
        }
        size_t end = std::string::npos;
        const size_t lowest = data.size() > 22 + 65535 ? data.size() - 22 - 65535 : 0;
        for (size_t at = data.size() - 22 + 1; at-- > lowest;)
        {
            if (Read32(data, at) == 0x06054b50)
            {
                end = at;
                break;
            }
        }
        if (end == std::string::npos)
        {
            return false;
        }
        const uint16_t count = Read16(data, end + 10);
        size_t at = Read32(data, end + 16);
        for (uint16_t i = 0; i < count; i++)
        {
            if (at + 46 > data.size() || Read32(data, at) != 0x02014b50)
            {
                return false;
            }
            ZipEntry entry;
            entry.Method = Read16(data, at + 10);
            entry.CompressedSize = Read32(data, at + 20);
            entry.Size = Read32(data, at + 24);
            const uint16_t nameLength = Read16(data, at + 28);
            const uint16_t extraLength = Read16(data, at + 30);
            const uint16_t commentLength = Read16(data, at + 32);
            entry.LocalOffset = Read32(data, at + 42);
            if (at + 46 + nameLength > data.size())
            {
                return false;
            }
            entry.Name.assign(reinterpret_cast<const char*>(&data[at + 46]), nameLength);
            if (entry.CompressedSize == 0xFFFFFFFF || entry.Size == 0xFFFFFFFF || entry.LocalOffset == 0xFFFFFFFF)
            {
                Logger::Warning("Zip entry {} needs zip64, which isn't supported, it is skipped", entry.Name);
            }
            else if (!entry.Name.empty() && entry.Name.back() != '/')
            {
                entries.push_back(entry);
            }
            at += 46 + nameLength + extraLength + commentLength;
        }
        return true;
    }

    bool ExtractEntry(const std::vector<uint8_t>& data, const ZipEntry& entry, std::vector<uint8_t>& out)
    {
        const size_t local = entry.LocalOffset;
        if (local + 30 > data.size() || Read32(data, local) != 0x04034b50)
        {
            return false;
        }
        const size_t start = local + 30 + Read16(data, local + 26) + Read16(data, local + 28);
        if (start + entry.CompressedSize > data.size())
        {
            return false;
        }
        if (entry.Method == 0)
        {
            out.assign(data.begin() + start, data.begin() + start + entry.CompressedSize);
            return true;
        }
        if (entry.Method != 8)
        {
            Logger::Warning("Zip entry {} uses compression method {}, only stored and deflate are supported", entry.Name, entry.Method);
            return false;
        }
        int length = 0;
        char* inflated = stbi_zlib_decode_noheader_malloc(reinterpret_cast<const char*>(&data[start]), static_cast<int>(entry.CompressedSize), &length);
        if (!inflated)
        {
            return false;
        }
        out.assign(inflated, inflated + length);
        free(inflated);
        return length == static_cast<int>(entry.Size);
    }

    // ---- Megascans map names: <Asset>_<id>_<res>_<Map>.<ext>
    enum class MapKind { Albedo, Normal, Roughness, Gloss, AO, Metallic, Displacement, Bump, Unknown };

    std::string Lower(std::string text)
    {
        for (char& c : text)
        {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        return text;
    }

    bool EndsWith(const std::string& text, const std::string& suffix)
    {
        return text.size() >= suffix.size() && text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
    }

    bool IsLoadableImage(const fs::path& file)
    {
        const std::string extension = Lower(file.extension().string());
        return extension == ".jpg" || extension == ".jpeg" || extension == ".png" || extension == ".tga";
    }

    MapKind Classify(const std::string& name)
    {
        const fs::path path = fs::path(name);
        if (!IsLoadableImage(path))
        {
            return MapKind::Unknown; // EXR and the rest: stb_image can't read them
        }
        const std::string stem = Lower(path.stem().string());
        const auto any = [&stem](std::initializer_list<const char*> suffixes)
        {
            for (const char* suffix : suffixes)
            {
                if (EndsWith(stem, suffix))
                {
                    return true;
                }
            }
            return false;
        };
        if (any({ "_basecolor", "_albedo", "_diffuse", "_color", "_col" })) return MapKind::Albedo;
        if (any({ "_normal", "_normalgl", "_normaldx", "_normal_gl", "_normal_dx", "_nrm" })) return MapKind::Normal;
        if (any({ "_roughness", "_rough" })) return MapKind::Roughness;
        if (any({ "_gloss", "_glossiness" })) return MapKind::Gloss;
        if (any({ "_ao", "_ambientocclusion", "_occlusion" })) return MapKind::AO;
        if (any({ "_metalness", "_metallic", "_metal" })) return MapKind::Metallic;
        if (any({ "_displacement", "_height", "_disp" })) return MapKind::Displacement;
        if (any({ "_bump" })) return MapKind::Bump;
        return MapKind::Unknown;
    }

    // The value of a top level string key in a JSON text (the Megascans json has nulls and nested "name" keys)
    std::string TopLevelString(const std::string& text, const std::string& key)
    {
        int depth = 0;
        for (size_t i = 0; i < text.size(); i++)
        {
            const char c = text[i];
            if (c == '{' || c == '[')
            {
                depth++;
            }
            else if (c == '}' || c == ']')
            {
                depth--;
            }
            else if (c == '"')
            {
                size_t close = i + 1;
                while (close < text.size() && text[close] != '"')
                {
                    close += text[close] == '\\' ? 2 : 1;
                }
                if (close >= text.size())
                {
                    return {};
                }
                const std::string token = text.substr(i + 1, close - i - 1);
                i = close;
                if (depth != 1 || token != key)
                {
                    continue;
                }
                size_t at = text.find_first_not_of(" \t\r\n", close + 1);
                if (at == std::string::npos || text[at] != ':')
                {
                    continue;
                }
                at = text.find_first_not_of(" \t\r\n", at + 1);
                if (at == std::string::npos || text[at] != '"')
                {
                    return {};
                }
                const size_t end = text.find('"', at + 1);
                return end == std::string::npos ? std::string() : text.substr(at + 1, end - at - 1);
            }
        }
        return {};
    }

    // "mossy_rocky_ground_vl0gbbco_2k" -> "Mossy Rocky Ground Vl0gbbco" (when the json has no name)
    std::string NameFromZip(const fs::path& zipFile)
    {
        std::string stem = zipFile.stem().string();
        std::vector<std::string> words;
        size_t start = 0;
        while (start <= stem.size())
        {
            size_t end = stem.find_first_of("_- ", start);
            if (end == std::string::npos) end = stem.size();
            std::string word = stem.substr(start, end - start);
            const std::string lower = Lower(word);
            const bool resolution = lower.size() == 2 && std::isdigit(static_cast<unsigned char>(lower[0])) && lower[1] == 'k';
            if (!word.empty() && !resolution)
            {
                word[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(word[0])));
                words.push_back(word);
            }
            start = end + 1;
        }
        std::string name;
        for (const std::string& word : words)
        {
            name += (name.empty() ? "" : " ") + word;
        }
        return name.empty() ? std::string("Imported Surface") : name;
    }

    std::string SafeFileName(std::string name)
    {
        for (char& c : name)
        {
            if (std::strchr("<>:\"/\\|?*", c) || static_cast<unsigned char>(c) < 32)
            {
                c = '_';
            }
        }
        while (!name.empty() && (name.back() == ' ' || name.back() == '.'))
        {
            name.pop_back();
        }
        return name.empty() ? std::string("Imported Surface") : name;
    }

    // Uncompressed TGA, top-left origin. channels 1 (gray) or 3 (RGB, stored BGR)
    bool WriteTga(const fs::path& file, const unsigned char* pixels, int width, int height, int channels)
    {
        std::ofstream stream(file, std::ios::binary);
        if (!stream)
        {
            return false;
        }
        unsigned char header[18] = {};
        header[2] = channels == 1 ? 3 : 2;
        header[12] = static_cast<unsigned char>(width & 0xFF);
        header[13] = static_cast<unsigned char>(width >> 8);
        header[14] = static_cast<unsigned char>(height & 0xFF);
        header[15] = static_cast<unsigned char>(height >> 8);
        header[16] = static_cast<unsigned char>(channels * 8);
        header[17] = 0x20;
        stream.write(reinterpret_cast<const char*>(header), sizeof(header));
        const size_t count = static_cast<size_t>(width) * height;
        if (channels == 1)
        {
            stream.write(reinterpret_cast<const char*>(pixels), count);
        }
        else
        {
            std::vector<unsigned char> bgr(count * 3);
            for (size_t i = 0; i < count; i++)
            {
                bgr[i * 3 + 0] = pixels[i * 3 + 2];
                bgr[i * 3 + 1] = pixels[i * 3 + 1];
                bgr[i * 3 + 2] = pixels[i * 3 + 0];
            }
            stream.write(reinterpret_cast<const char*>(bgr.data()), bgr.size());
        }
        return static_cast<bool>(stream);
    }

    bool WriteBytes(const fs::path& file, const std::vector<uint8_t>& bytes)
    {
        std::ofstream stream(file, std::ios::binary);
        stream.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        return static_cast<bool>(stream);
    }

    // A file of the asset, in a zip or in a folder
    struct SourceFile
    {
        std::string Name; // Path inside the zip or folder
        std::function<bool(std::vector<uint8_t>&)> Read;
    };

    bool CollectZip(const fs::path& zipFile, std::vector<uint8_t>& data, std::vector<SourceFile>& files)
    {
        std::vector<ZipEntry> entries;
        if (!ReadWholeFile(zipFile, data) || !ReadZipDirectory(data, entries))
        {
            return false;
        }
        for (const ZipEntry& entry : entries)
        {
            files.push_back({ entry.Name, [&data, entry](std::vector<uint8_t>& out) { return ExtractEntry(data, entry, out); } });
        }
        return true;
    }

    void CollectFolder(const fs::path& folder, std::vector<SourceFile>& files)
    {
        std::error_code error;
        for (const auto& item : fs::recursive_directory_iterator(folder, error))
        {
            if (item.is_regular_file())
            {
                const fs::path path = item.path();
                files.push_back({ fs::relative(path, folder).generic_string(), [path](std::vector<uint8_t>& out) { return ReadWholeFile(path, out); } });
            }
        }
    }

    fs::path ImportFiles(const std::vector<SourceFile>& files, const fs::path& source, const fs::path& targetFolder);
}

int QuixelImport::DetectNormalConvention(const unsigned char* normal, int normalChannels, const unsigned char* height, int heightChannels, int width, int heightPixels)
{
    // A height map's slopes against the normal's tilt. With rows going down the image, OpenGL normals have green
    // rising where the height rises down the image, DirectX the opposite. Red against the x slope checks that the
    // height map isn't inverted (it should always agree with red)
    const int step = std::max(1, std::min(width, heightPixels) / 512);
    double redDot = 0.0, greenDot = 0.0, red2 = 0.0, green2 = 0.0, slopeX2 = 0.0, slopeY2 = 0.0;
    const auto h = [&](int x, int y) { return static_cast<double>(height[(static_cast<size_t>(y) * width + x) * heightChannels]); };
    for (int y = step; y < heightPixels - step; y += step)
    {
        for (int x = step; x < width - step; x += step)
        {
            const double slopeX = h(x + step, y) - h(x - step, y);
            const double slopeY = h(x, y + step) - h(x, y - step);
            const unsigned char* n = &normal[(static_cast<size_t>(y) * width + x) * normalChannels];
            const double nx = n[0] - 127.5;
            const double ny = n[1] - 127.5;
            redDot += nx * -slopeX;
            greenDot += ny * slopeY;
            red2 += nx * nx;
            green2 += ny * ny;
            slopeX2 += slopeX * slopeX;
            slopeY2 += slopeY * slopeY;
        }
    }
    if (red2 <= 0.0 || green2 <= 0.0 || slopeX2 <= 0.0 || slopeY2 <= 0.0)
    {
        return 0;
    }
    const double redCorrelation = redDot / std::sqrt(red2 * slopeX2);
    double greenCorrelation = greenDot / std::sqrt(green2 * slopeY2);
    if (std::abs(redCorrelation) < 0.1 || std::abs(greenCorrelation) < 0.1)
    {
        return 0;
    }
    if (redCorrelation < 0.0)
    {
        greenCorrelation = -greenCorrelation; // Height map is inverted
    }
    return greenCorrelation > 0.0 ? 1 : -1;
}

bool QuixelImport::LooksLikeSurface(const fs::path& source)
{
    std::vector<uint8_t> data;
    std::vector<SourceFile> files;
    if (fs::is_directory(source))
    {
        CollectFolder(source, files);
    }
    else if (!CollectZip(source, data, files))
    {
        return false;
    }
    return std::any_of(files.begin(), files.end(), [](const SourceFile& f) { return Classify(f.Name) == MapKind::Albedo; });
}

fs::path QuixelImport::Import(const fs::path& source, const fs::path& targetFolder)
{
    std::vector<uint8_t> data; // The zip's bytes, the files read from it
    std::vector<SourceFile> files;
    if (fs::is_directory(source))
    {
        CollectFolder(source, files);
    }
    else if (!CollectZip(source, data, files))
    {
        Logger::Error("Can't read the zip file {}", source.string());
        return {};
    }
    return ImportFiles(files, source, targetFolder);
}

namespace
{
fs::path ImportFiles(const std::vector<SourceFile>& files, const fs::path& zipFile, const fs::path& targetFolder)
{

    // The first loadable file of each kind
    const SourceFile* maps[static_cast<int>(MapKind::Unknown)] = {};
    std::string jsonText;
    for (const SourceFile& entry : files)
    {
        const MapKind kind = Classify(entry.Name);
        if (kind != MapKind::Unknown && !maps[static_cast<int>(kind)])
        {
            maps[static_cast<int>(kind)] = &entry;
        }
        if (jsonText.empty() && Lower(fs::path(entry.Name).extension().string()) == ".json")
        {
            std::vector<uint8_t> bytes;
            if (entry.Read(bytes))
            {
                jsonText.assign(bytes.begin(), bytes.end());
            }
        }
    }
    const auto entryOf = [&maps](MapKind kind) { return maps[static_cast<int>(kind)]; };
    if (!entryOf(MapKind::Albedo))
    {
        Logger::Error("{} doesn't look like a Fab / Quixel surface (no *_BaseColor or *_Albedo texture), nothing was imported", zipFile.filename().string());
        return {};
    }

    std::string name = TopLevelString(jsonText, "name");
    if (name.empty())
    {
        name = NameFromZip(zipFile);
    }
    name = SafeFileName(name);
    fs::path folder = targetFolder / fs::path(name);
    std::error_code error;
    // Resources are found by file name anywhere in the project: importing the same asset again updates the copy that
    // is already there instead of making a second file with the same name
    const fs::path materialName = fs::path(name + ".material");
    for (auto it = fs::recursive_directory_iterator(IOManager::ProjectDirectory, error); !error && it != fs::recursive_directory_iterator(); it.increment(error))
    {
        if (it->is_regular_file() && it->path().filename() == materialName)
        {
            if (it->path().parent_path() != folder)
            {
                Logger::Warning("{} is already in the project, updating it in {}", materialName.string(), it->path().parent_path().string());
            }
            folder = it->path().parent_path();
            break;
        }
    }
    error.clear();
    fs::create_directories(folder, error);
    if (error)
    {
        Logger::Error("Can't create the folder {}: {}", folder.string(), error.message());
        return {};
    }

    // Writes a map as it is, returns its file name (what the material refers to)
    const auto copyMap = [&](MapKind kind) -> std::string
    {
        const SourceFile* entry = entryOf(kind);
        std::vector<uint8_t> bytes;
        if (!entry || !entry->Read(bytes))
        {
            return {};
        }
        const fs::path file = folder / fs::path(entry->Name).filename();
        if (!WriteBytes(file, bytes))
        {
            Logger::Error("Can't write {}", file.string());
            return {};
        }
        return file.filename().string();
    };

    const std::string albedo = copyMap(MapKind::Albedo);
    const std::string ao = copyMap(MapKind::AO);
    const std::string metallic = copyMap(MapKind::Metallic);

    // Roughness, or made from gloss (1 - gloss)
    std::string roughness = copyMap(MapKind::Roughness);
    if (roughness.empty() && entryOf(MapKind::Gloss))
    {
        std::vector<uint8_t> bytes;
        int w = 0, h = 0, channels = 0;
        if (entryOf(MapKind::Gloss)->Read(bytes))
        {
            if (unsigned char* gloss = stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &w, &h, &channels, 1))
            {
                for (size_t i = 0, count = static_cast<size_t>(w) * h; i < count; i++)
                {
                    gloss[i] = static_cast<unsigned char>(255 - gloss[i]);
                }
                const fs::path file = folder / (fs::path(entryOf(MapKind::Gloss)->Name).stem().string() + "_Roughness.tga");
                if (WriteTga(file, gloss, w, h, 1))
                {
                    roughness = file.filename().string();
                }
                stbi_image_free(gloss);
            }
        }
    }

    // Normal map in the DirectX convention (green down): file names that say which convention they are are trusted,
    // otherwise it is measured against the height map. Megascans ships OpenGL normals
    std::string normal;
    if (const SourceFile* normalEntry = entryOf(MapKind::Normal))
    {
        const std::string stem = Lower(fs::path(normalEntry->Name).stem().string());
        std::vector<uint8_t> bytes;
        if (normalEntry->Read(bytes))
        {
            int convention = 0;
            const char* reason = "";
            if (EndsWith(stem, "dx") || EndsWith(stem, "_directx"))
            {
                convention = -1;
                reason = "its file name";
            }
            else if (EndsWith(stem, "gl") || EndsWith(stem, "_opengl"))
            {
                convention = 1;
                reason = "its file name";
            }

            int w = 0, h = 0, channels = 0;
            unsigned char* pixels = stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &w, &h, &channels, 3);
            if (pixels && convention == 0)
            {
                const SourceFile* heightEntry = entryOf(MapKind::Displacement) ? entryOf(MapKind::Displacement) : entryOf(MapKind::Bump);
                std::vector<uint8_t> heightBytes;
                if (heightEntry && heightEntry->Read(heightBytes))
                {
                    int hw = 0, hh = 0, hc = 0;
                    if (unsigned char* heights = stbi_load_from_memory(heightBytes.data(), static_cast<int>(heightBytes.size()), &hw, &hh, &hc, 1))
                    {
                        if (hw == w && hh == h)
                        {
                            convention = QuixelImport::DetectNormalConvention(pixels, 3, heights, 1, w, h);
                            reason = "comparing it with the height map";
                        }
                        stbi_image_free(heights);
                    }
                }
                if (convention == 0)
                {
                    convention = 1;
                    Logger::Warning("Couldn't measure which way the normal map {} points, assuming OpenGL like Megascans", normalEntry->Name);
                }
            }

            if (pixels && convention > 0)
            {
                for (size_t i = 0, count = static_cast<size_t>(w) * h; i < count; i++)
                {
                    pixels[i * 3 + 1] = static_cast<unsigned char>(255 - pixels[i * 3 + 1]);
                }
                const fs::path file = folder / (fs::path(normalEntry->Name).stem().string() + "_DX.tga");
                if (WriteTga(file, pixels, w, h, 3))
                {
                    normal = file.filename().string();
                    Logger::Info("Normal map {} is OpenGL style ({}), flipped its green channel for Spectral", normalEntry->Name, reason);
                }
            }
            else if (pixels)
            {
                normal = copyMap(MapKind::Normal);
                Logger::Info("Normal map {} is already DirectX style ({})", normalEntry->Name, reason);
            }
            if (pixels)
            {
                stbi_image_free(pixels);
            }
            else
            {
                Logger::Warning("Can't decode the normal map {}, the material has none", normalEntry->Name);
            }
        }
    }

    // The material. Mesh UVs, one texture repeat per UV unit (Megascans surfaces tile)
    const fs::path materialFile = folder / fs::path(name + ".material");
    {
        const auto texture = [](const std::string& file) { return file.empty() ? std::string("None") : file; };
        std::ofstream stream(materialFile);
        stream << "{\n"
            << "    \"Name\": \"" << materialFile.filename().string() << "\",\n"
            << "    \"Albedo\": \"" << texture(albedo) << "\",\n"
            << "    \"Normal\": \"" << texture(normal) << "\",\n"
            << "    \"Roughness\": \"" << texture(roughness) << "\",\n"
            << "    \"Metallic\": \"" << texture(metallic) << "\",\n"
            << "    \"AmbientOcclusion\": \"" << texture(ao) << "\",\n"
            << "    \"RougnessFloat\": 0.8,\n"
            << "    \"MetallicFloat\": 0.0,\n"
            << "    \"TexelDensity\": 1.0,\n"
            << "    \"BackfaceCulling\": true,\n"
            << "    \"LinearFiltering\": true,\n"
            << "    \"CombinedMaterialTexture\": false,\n"
            << "    \"WorldSpaceUV\": false,\n"
            << "    \"DitheredAlpha\": false,\n"
            << "    \"BlendMode\": \"Opaque\",\n"
            << "    \"UVOffset\": [\n        0.0,\n        0.0\n    ],\n"
            << "    \"Color\": [\n        1.0,\n        1.0,\n        1.0,\n        1.0\n    ]\n"
            << "}\n";
        if (!stream)
        {
            Logger::Error("Can't write {}", materialFile.string());
            return {};
        }
    }

    Logger::Warning("Imported {} from {} into {}{}", materialFile.filename().string(), zipFile.filename().string(), folder.string(),
        roughness.empty() ? " (no roughness or gloss map, the material uses its roughness value)" : "");
    ResourceManager::GetInstance()->GetResource<DefaultMaterial>(materialFile.filename(), true);
    return materialFile;
}
}
