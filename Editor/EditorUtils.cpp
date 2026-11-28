#include "EditorUtils.h"
#include "Matrix.h"
#include "GameObject.h"
#include "ComponentFactory.h"
#include "ObjectManager.h"
#include "src/IMGUI/ImGuizmo.h"
#include "iRender.h"
#include "Vector2.h"
#include "Editor.h"
#include "Vector4.h"
#include <shellapi.h>
#include "IOManager.h"
#include "DeviceResources.h"
#include <fstream>

void EditorUtils::DuplicateGameObject(GameObject* duplicate, GameObject* source, bool createViaObjectManager /*= true*/, bool duplicateId /*= false*/)
{
    for (GameObject* child : source->GetChildren())
    {
        GameObject* duplicateGameObject = nullptr;

        if (createViaObjectManager)
        {
            duplicateGameObject = ObjectManager::GetInstance()->CreateObject(child->GetName(), false, duplicateId ? child->GetId() : 0);
        }
        else
        {
            duplicateGameObject = new GameObject(child->GetId());
            duplicateGameObject->SetName(child->GetName());
        }


        duplicateGameObject->SetParent(duplicate);
        DuplicateGameObject(duplicateGameObject, child, createViaObjectManager);
    }
    for (const auto& component : source->GetComponents())
    {
        duplicate->AddComponent(ComponentFactory::CreateComponent(duplicate, component->GetComponentType(), component, createViaObjectManager));
    }
    duplicate->SetWorldMatrixNoUpdate(source->GetWorldMatrix());
    duplicate->SetLocalMatrixNoUpdate(source->GetLocalMatrix());
    if (duplicate->GetParent())
    {
        duplicate->SetParentBone(source->GetParentBone(), true);
        duplicate->SetLocalMatrixNoUpdate(source->GetLocalMatrix());
    }
    duplicate->SetPrefab(source->GetPrefab());
    duplicate->SetGroup(source->IsGroup());
    duplicate->SetEnabled(source->IsEnabled());
}

void EditorUtils::DecomposeMatrix(const Math::Matrix& matrix, Math::Vector3& position, Math::Vector3& rotation, Math::Vector3& scale)
{
    ImGuizmo::DecomposeMatrixToComponents(matrix.Data(), position.Data(), rotation.Data(), scale.Data());
}

void EditorUtils::RecomposeMatrix(Math::Matrix& matrix, const Math::Vector3& position, const Math::Vector3& rotation, const Math::Vector3& scale)
{
    ImGuizmo::RecomposeMatrixFromComponents(position.Data(), rotation.Data(), scale.Data(), matrix.Data());
}

bool EditorUtils::CursorToWorldDirection(Math::Vector3& origin, Math::Vector3& direction)
{
    auto viewProj = Render::GetViewMatrix() * Render::GetProjectionMatrix();

    auto mousePos = ImGui::GetMousePos();
    mousePos.x -= Render::GetViewportPosition().x;
    mousePos.y -= Render::GetViewportPosition().y;

    auto windowSize = Render::GetViewportSizef();

    if (mousePos.x < 0 || mousePos.x > windowSize.x ||
        mousePos.y < 0 || mousePos.y > windowSize.y)
    {
        return false;
    }

    // NDC space
    float ndcX = (2.0f * mousePos.x) / windowSize.x - 1.0f;
    float ndcY = 1.0f - (2.0f * mousePos.y) / windowSize.y;

    // REVERSE-Z FIX:
    // near = 1, far = 0
    Math::Vector4 nearPoint(ndcX, ndcY, 1.0f, 1.0f);
    Math::Vector4 farPoint(ndcX, ndcY, 0.0f, 1.0f);

    Math::Matrix inverseViewProj = viewProj.GetInverse();

    Math::Vector4 worldNear = nearPoint.Transform(inverseViewProj);
    Math::Vector4 worldFar = farPoint.Transform(inverseViewProj);

    // perspective divide
    worldNear /= worldNear.w;
    worldFar /= worldFar.w;

    origin = Math::Vector3(worldNear.x, worldNear.y, worldNear.z);
    direction = (Math::Vector3(worldFar.x, worldFar.y, worldFar.z) - origin).GetNormal();

    return true;
}

bool EditorUtils::IsCursorInViewport()
{
    
    // ImGuizmo answers for the last gizmo drawn, which is the prefab editor's when it has a tab open: the prefab view
    // remembers its own, the scene's is taken at the start of the frame
    const Editor* editor = Editor::GetInstance();
    const bool overGizmo = editor->IsEditingPrefab() ? editor->IsGizmoHovered() : editor->IsSceneGizmoOver() || editor->IsGizmoHovered();
    return !overGizmo && editor->IsViewportHovered();
}

bool EditorUtils::WorldToScreen(const Math::Vector3& position, Math::Vector2& screenPosition)
{
    const auto viewProj = Render::GetViewMatrix() * Render::GetProjectionMatrix();

    // Full 4D row vector transform, Vector4::Transform already divides by w which loses the sign needed below
    float clip[4];
    for (int c = 0; c < 4; c++)
    {
        clip[c] = position.x * viewProj.data[0][c] + position.y * viewProj.data[1][c] + position.z * viewProj.data[2][c] + viewProj.data[3][c];
    }
    const float clipW = clip[3];

    // w is the view depth, the point is behind the camera when it is negative
    if (clipW <= 0.01f)
    {
        return false;
    }

    const float ndcX = clip[0] / clipW;
    const float ndcY = clip[1] / clipW;
    if (ndcX < -1.0f || ndcX > 1.0f || ndcY < -1.0f || ndcY > 1.0f)
    {
        return false;
    }

    const auto viewportPosition = Render::GetViewportPosition();
    const auto viewportSize = Render::GetViewportSizef();
    screenPosition.x = viewportPosition.x + (ndcX + 1.0f) * 0.5f * viewportSize.x;
    screenPosition.y = viewportPosition.y + (1.0f - ndcY) * 0.5f * viewportSize.y;
    return true;
}

namespace
{
    // VS Code's Code.exe (user or system install, or the one whose bin\code.cmd is on PATH), empty when not installed
    std::filesystem::path FindVSCode()
    {
        namespace fs = std::filesystem;
        std::vector<fs::path> candidates;
        auto fromEnvironment = [](const wchar_t* name)
        {
            wchar_t buffer[32768];
            const DWORD length = GetEnvironmentVariableW(name, buffer, static_cast<DWORD>(std::size(buffer)));
            return length > 0 && length < std::size(buffer) ? std::wstring(buffer, length) : std::wstring();
        };
        const std::wstring localAppData = fromEnvironment(L"LOCALAPPDATA");
        if (!localAppData.empty())
        {
            candidates.push_back(fs::path(localAppData) / "Programs" / "Microsoft VS Code" / "Code.exe");
        }
        for (const wchar_t* programFiles : { L"ProgramFiles", L"ProgramW6432", L"ProgramFiles(x86)" })
        {
            const std::wstring folder = fromEnvironment(programFiles);
            if (!folder.empty())
            {
                candidates.push_back(fs::path(folder) / "Microsoft VS Code" / "Code.exe");
            }
        }
        const std::wstring path = fromEnvironment(L"PATH");
        for (size_t start = 0; start < path.size();)
        {
            size_t end = path.find(L';', start);
            if (end == std::wstring::npos)
            {
                end = path.size();
            }
            const fs::path folder = path.substr(start, end - start);
            if (!folder.empty() && fs::path(folder).filename() == "bin")
            {
                candidates.push_back(folder.parent_path() / "Code.exe");
            }
            start = end + 1;
        }

        std::error_code error;
        for (const fs::path& candidate : candidates)
        {
            if (fs::is_regular_file(candidate, error))
            {
                return candidate;
            }
        }
        return fs::path();
    }
}

void EditorUtils::OpenWithDefaultApp(const std::filesystem::path& path, bool isTextFile)
{
    // Scripts and shaders go to VS Code when it is installed: the project has its settings for both (LuaLS definitions,
    // HLSL Tools include paths), and .lua / .hlsl often have no app registered, or Visual Studio / Notepad.
    // The project folder is opened with the file so those settings apply
    if (isTextFile)
    {
        static const std::filesystem::path vsCode = FindVSCode();
        if (!vsCode.empty())
        {
            std::wstring arguments;
            std::error_code error;
            const std::filesystem::path project = IOManager::ProjectDirectory;
            const std::filesystem::path relative = project.empty() ? std::filesystem::path() : std::filesystem::relative(path, project, error);
            if (!project.empty() && !error && !relative.empty() && relative.native().rfind(L"..", 0) != 0)
            {
                arguments = L"\"" + project.wstring() + L"\" ";
            }
            arguments += L"\"" + path.wstring() + L"\"";
            const INT_PTR codeResult = reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", vsCode.wstring().c_str(), arguments.c_str(), nullptr, SW_SHOWNORMAL));
            if (codeResult > 32)
            {
                return;
            }
            Logger::Warning("Could not start VS Code ({}), opening {} with the default app", vsCode.string(), path.filename().string());
        }
    }

    const INT_PTR result = reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", path.wstring().c_str(), nullptr, path.parent_path().wstring().c_str(), SW_SHOWNORMAL));
    if (result > 32)
    {
        return;
    }

    if (result == SE_ERR_NOASSOC)
    {
        if (isTextFile)
        {
            // Nothing is registered for the extension (common for .lua), Notepad is always there
            const std::wstring arguments = L"\"" + path.wstring() + L"\"";
            ShellExecuteW(nullptr, L"open", L"notepad.exe", arguments.c_str(), nullptr, SW_SHOWNORMAL);
        }
        else
        {
            ShellExecuteW(nullptr, L"openas", path.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
        return;
    }

    Logger::Error("Could not open {} (ShellExecute error {})", path.string(), static_cast<long long>(result));
}

void EditorUtils::ShowInExplorer(const std::filesystem::path& path)
{
    const std::wstring arguments = L"/select,\"" + path.wstring() + L"\"";
    ShellExecuteW(nullptr, L"open", L"explorer.exe", arguments.c_str(), nullptr, SW_SHOWNORMAL);
}


bool EditorUtils::SaveTextureToBitmap(ID3D11Texture2D* texture, const std::filesystem::path& path)
{
    D3D11_TEXTURE2D_DESC description;
    texture->GetDesc(&description);
    // RGBA (ImGui's OS windows) is swapped to the BGRA bitmaps store
    const bool rgba = description.Format == DXGI_FORMAT_R8G8B8A8_UNORM;
    if (description.Format != DXGI_FORMAT_B8G8R8A8_UNORM && !rgba)
    {
        Logger::Error("SaveTextureToBitmap only writes BGRA8 and RGBA8 textures");
        return false;
    }
    description.Usage = D3D11_USAGE_STAGING;
    description.BindFlags = 0;
    description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    description.MiscFlags = 0;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
    if (FAILED(Render::GetDevice()->CreateTexture2D(&description, nullptr, staging.GetAddressOf())))
    {
        return false;
    }
    LockedContext lockedContext = Render::GetContext();
    ID3D11DeviceContext* context = lockedContext.GetContext();
    context->CopyResource(staging.Get(), texture);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
    {
        return false;
    }
    // Bitmaps store rows bottom up
    const uint32_t width = description.Width, height = description.Height, imageSize = width * height * 4;
    BITMAPFILEHEADER fileHeader{};
    fileHeader.bfType = 0x4D42;
    fileHeader.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    fileHeader.bfSize = fileHeader.bfOffBits + imageSize;
    BITMAPINFOHEADER infoHeader{};
    infoHeader.biSize = sizeof(BITMAPINFOHEADER);
    infoHeader.biWidth = static_cast<LONG>(width);
    infoHeader.biHeight = static_cast<LONG>(height);
    infoHeader.biPlanes = 1;
    infoHeader.biBitCount = 32;
    infoHeader.biCompression = BI_RGB;
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(&fileHeader), sizeof(fileHeader));
    out.write(reinterpret_cast<const char*>(&infoHeader), sizeof(infoHeader));
    std::vector<char> line(static_cast<size_t>(width) * 4);
    for (uint32_t row = height; row-- > 0;)
    {
        memcpy(line.data(), static_cast<const char*>(mapped.pData) + static_cast<size_t>(row) * mapped.RowPitch, line.size());
        if (rgba)
        {
            for (size_t pixel = 0; pixel < line.size(); pixel += 4)
            {
                std::swap(line[pixel], line[pixel + 2]);
            }
        }
        out.write(line.data(), line.size());
    }
    context->Unmap(staging.Get(), 0);
    return out.good();
}
