#include "iRender.h"
#include "RenderManager.h"
#include <fstream>
#include "IOManager.h"
#include "GuiManager.h"
#include "InstanceManager.h"
#include "MathFunctions.h"

namespace Render
{
	ID3D11Device* GetDevice()
	{
		return RenderManager::GetInstance()->GetDeviceResources()->GetDevice();
	}
	LockedContext GetContext()
	{
		return RenderManager::GetInstance()->GetDeviceResources()->GetLockedDeviceContext();
	}	
	ID3D11SamplerState* GetDefaultSamplerState()
	{
		return RenderManager::GetInstance()->GetDeviceResources()->GetDefaultSamplerState();
	}

	void DrawInstance(std::shared_ptr<Mesh> mesh, std::shared_ptr<IMaterial> material, const Math::Matrix& matrix)
	{
		RenderManager::GetInstance()->GetInstanceManager()->AddInstance(DrawableInstance{ mesh,material }, matrix);
	}

	const Math::Matrix& GetViewMatrix()
	{
		return RenderManager::GetInstance()->GetCamera()->GetViewMatrix();
	}
	const Math::Matrix& GetProjectionMatrix()
	{
		return RenderManager::GetInstance()->GetCamera()->GetProjectionMatrix();
	}
	const Math::Matrix& GetViewProjectionMatrix()
	{
		return RenderManager::GetInstance()->GetCamera()->GetViewProjectionMatrix();
	}
	Math::Vector3 GetCameraPosition()
	{
		return RenderManager::GetInstance()->GetCamera()->GetWorldMatrix().GetPosition();
	}
	Math::Vector3 GetCameraDirection()
	{
		return RenderManager::GetInstance()->GetCamera()->GetWorldMatrix().GetFront();
	}


	Camera* GetCamera()
	{
		return RenderManager::GetInstance()->GetCamera();
	}

	std::vector<char> LoadShaderBytecode(const std::string& filename)
	{
		std::ifstream file(filename, std::ios::binary | std::ios::ate);
		std::streamsize size = file.tellg();
		file.seekg(0, std::ios::beg);

		std::vector<char> buffer(size);
		file.read(buffer.data(), size);
		return buffer;
	}

	HRESULT CreatePixelShader(ID3D11Device* device, const std::string& filename, ID3D11PixelShader** pixelShader)
	{
		HRESULT hr = S_OK;
		auto buffer = LoadShaderBytecode((IOManager::ExecutableDirectory / "shaders" / filename).string());
		hr = device->CreatePixelShader(buffer.data(), buffer.size(), nullptr, pixelShader);

		ThrowIfFailed(hr);
		return hr;
	}
	HRESULT CreateVertexShader(ID3D11Device* device, const std::string& filename, ID3D11VertexShader** vertexShader, D3D11_INPUT_ELEMENT_DESC* inputDesc, size_t inputSize, ID3D11InputLayout** inputLayout)
	{
		HRESULT hr = S_OK;
		auto buffer = LoadShaderBytecode((IOManager::ExecutableDirectory / "shaders" / filename).string());
		hr = device->CreateVertexShader(buffer.data(), buffer.size(), nullptr, vertexShader);
		hr = device->CreateInputLayout(inputDesc, (UINT)inputSize, buffer.data(), buffer.size(), inputLayout);
		ThrowIfFailed(hr);
		return hr;
	}
	void SetShaders(Microsoft::WRL::ComPtr<ID3D11PixelShader>& pixelShader, Microsoft::WRL::ComPtr<ID3D11VertexShader>& vertexShader, Microsoft::WRL::ComPtr<ID3D11InputLayout>& inputLayout, ID3D11DeviceContext* context)
	{
		context->PSSetShader(pixelShader.Get(), nullptr, 0);
		context->VSSetShader(vertexShader.Get(), nullptr, 0);
		context->IASetInputLayout(inputLayout.Get());
	}


	HRESULT CreateConstantBuffer(ID3D11Device* device, size_t size, Microsoft::WRL::ComPtr<ID3D11Buffer>& buffer)
	{
		HRESULT hr = S_OK;
		CD3D11_BUFFER_DESC bufferDesc((UINT)size, D3D11_BIND_CONSTANT_BUFFER);
		hr = device->CreateBuffer(&bufferDesc, nullptr, &buffer);
		ThrowIfFailed(hr);
		return hr;
	}

	void UpdateConstantBuffer(SHADER_TYPE shaderType, int slotIndex, Microsoft::WRL::ComPtr<ID3D11Buffer>& destinationData, const void* sourceData, ID3D11DeviceContext* context)
	{
		context->UpdateSubresource(destinationData.Get(), 0, nullptr, sourceData, 0, 0);
		switch (shaderType)
		{
		case SHADER_TYPE::SHADER_TYPE_PIXEL:
			context->PSSetConstantBuffers(slotIndex, 1, destinationData.GetAddressOf());
			break;
		case SHADER_TYPE::SHADER_TYPE_VERTEX:
			context->VSSetConstantBuffers(slotIndex, 1, destinationData.GetAddressOf());
			break;
		}

	}

	void CreateTexture(const void* textureData, Math::Vector2i size, Microsoft::WRL::ComPtr<ID3D11Texture2D>& texture, int format)
	{
		D3D11_TEXTURE2D_DESC texDesc = {};
		texDesc.Width = size.x;
		texDesc.Height = size.y;
		texDesc.MipLevels = texDesc.ArraySize = 1;
		texDesc.Format = static_cast<DXGI_FORMAT>(format);
		texDesc.SampleDesc.Count = 1;
		texDesc.Usage = D3D11_USAGE_DEFAULT;
		texDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

		D3D11_SUBRESOURCE_DATA initData = {};
		initData.pSysMem = textureData;

		int bytesPerPixel = 4;

		switch (format)
		{
		case DXGI_FORMAT_R8G8B8A8_UNORM: bytesPerPixel = 4; break;
		case DXGI_FORMAT_R32_FLOAT: bytesPerPixel = 4; break;
		case DXGI_FORMAT_R16G16_FLOAT: bytesPerPixel = 4; break;
		case DXGI_FORMAT_R16G16B16A16_FLOAT: bytesPerPixel = 8; break;
		case DXGI_FORMAT_R32G32B32A32_FLOAT: bytesPerPixel = 16; break;
		case DXGI_FORMAT_R32G32B32_FLOAT: bytesPerPixel = 12; break;
		default: bytesPerPixel = 4; break;
		}

		initData.SysMemPitch = size.x * bytesPerPixel;
		ThrowIfFailed(Render::GetDevice()->CreateTexture2D(&texDesc, &initData, &texture));
	}

	void DrawLine(const Math::Vector3& start, const Math::Vector3& end, const Math::Vector4& color)
	{
		RenderManager::GetInstance()->GetLineRenderer()->AddLine(start, end, color);
	}

	void DrawLines(const Math::Vector3* points, size_t pointCount, const Math::Vector4& color)
	{
		RenderManager::GetInstance()->GetLineRenderer()->AddLines(points, pointCount, color);
	}

	void DrawTriangles(const Math::Vector3* points, size_t pointCount, const Math::Vector4& color)
	{
		RenderManager::GetInstance()->GetLineRenderer()->AddTriangles(points, pointCount, color);
	}

	void DrawLineOnTop(const Math::Vector3& start, const Math::Vector3& end, const Math::Vector4& color)
	{
		RenderManager::GetInstance()->GetLineRenderer()->AddLineOnTop(start, end, color);
	}

	void DrawText2D(const std::string& text, const Math::Vector2& position)
	{
		RenderManager::GetInstance()->GetGuiManager()->Text(text, position);
	}

	void DrawGuizmo(const Math::Vector3& position, std::shared_ptr<Texture> texture, const Math::Vector4& color)
	{
		RenderManager::GetInstance()->GetGuizmoRenderer()->AddGuizmo(texture, position, color);
	}

	void DrawWireCircle(const Math::Vector3& center, const Math::Vector3& axisA, const Math::Vector3& axisB, float radius, const Math::Vector4& color)
	{
		constexpr int segments = 32;
		Math::Vector3 previous = center + axisA * radius;
		for (int i = 1; i <= segments; i++)
		{
			const float angle = Math::TwoPI * static_cast<float>(i) / static_cast<float>(segments);
			const Math::Vector3 current = center + axisA * (cosf(angle) * radius) + axisB * (sinf(angle) * radius);
			DrawLine(previous, current, color);
			previous = current;
		}
	}

	void DrawWireSphere(const Math::Vector3& center, float radius, const Math::Vector4& color)
	{
		const Math::Vector3 x(1.0f, 0.0f, 0.0f), y(0.0f, 1.0f, 0.0f), z(0.0f, 0.0f, 1.0f);
		DrawWireCircle(center, x, y, radius, color);
		DrawWireCircle(center, x, z, radius, color);
		DrawWireCircle(center, y, z, radius, color);
	}

	void DrawWireBox(const Math::Vector3& center, const Math::Vector3& axisX, const Math::Vector3& axisY, const Math::Vector3& axisZ, const Math::Vector3& halfExtents, const Math::Vector4& color, bool onTop)
	{
		const Math::Vector3 x = axisX * halfExtents.x;
		const Math::Vector3 y = axisY * halfExtents.y;
		const Math::Vector3 z = axisZ * halfExtents.z;
		Math::Vector3 corners[8];
		for (int i = 0; i < 8; i++)
		{
			corners[i] = center + x * ((i & 1) ? 1.0f : -1.0f) + y * ((i & 2) ? 1.0f : -1.0f) + z * ((i & 4) ? 1.0f : -1.0f);
		}
		// Connect every corner to the corners that differ by one axis
		for (int i = 0; i < 8; i++)
		{
			for (int bit = 1; bit < 8; bit <<= 1)
			{
				if ((i & bit) == 0)
				{
					if (onTop)
					{
						DrawLineOnTop(corners[i], corners[i | bit], color);
					}
					else
					{
						DrawLine(corners[i], corners[i | bit], color);
					}
				}
			}
		}
	}

	void DrawWireCapsule(const Math::Vector3& center, float radius, float height, const Math::Vector4& color)
	{
		constexpr int segments = 16;
		const Math::Vector3 x(1.0f, 0.0f, 0.0f), y(0.0f, 1.0f, 0.0f), z(0.0f, 0.0f, 1.0f);
		const Math::Vector3 top = center + y * (height * 0.5f);
		const Math::Vector3 bottom = center - y * (height * 0.5f);
		DrawWireCircle(top, x, z, radius, color);
		DrawWireCircle(bottom, x, z, radius, color);
		for (const Math::Vector3& side : { x, z })
		{
			DrawLine(top + side * radius, bottom + side * radius, color);
			DrawLine(top - side * radius, bottom - side * radius, color);

			// Half circles closing the ends
			Math::Vector3 previousTop = top + side * radius;
			Math::Vector3 previousBottom = bottom + side * radius;
			for (int i = 1; i <= segments; i++)
			{
				const float angle = Math::PI * static_cast<float>(i) / static_cast<float>(segments);
				const Math::Vector3 currentTop = top + side * (cosf(angle) * radius) + y * (sinf(angle) * radius);
				const Math::Vector3 currentBottom = bottom + side * (cosf(angle) * radius) - y * (sinf(angle) * radius);
				DrawLine(previousTop, currentTop, color);
				DrawLine(previousBottom, currentBottom, color);
				previousTop = currentTop;
				previousBottom = currentBottom;
			}
		}
	}

	void DrawWireCylinder(const Math::Vector3& center, float radius, float height, const Math::Vector4& color)
	{
		const Math::Vector3 x(1.0f, 0.0f, 0.0f), y(0.0f, 1.0f, 0.0f), z(0.0f, 0.0f, 1.0f);
		const Math::Vector3 top = center + y * (height * 0.5f);
		const Math::Vector3 bottom = center - y * (height * 0.5f);
		DrawWireCircle(top, x, z, radius, color);
		DrawWireCircle(bottom, x, z, radius, color);
		for (const Math::Vector3& side : { x, z })
		{
			DrawLine(top + side * radius, bottom + side * radius, color);
			DrawLine(top - side * radius, bottom - side * radius, color);
		}
	}

	void DrawArrow(const Math::Vector3& start, const Math::Vector3& end, const Math::Vector4& color)
	{
		DrawLine(start, end, color);

		Math::Vector3 direction = end - start;
		const float length = direction.Length();
		if (length <= 0.0001f)
		{
			return;
		}
		direction = direction * (1.0f / length);

		// Any vector that is not parallel to the direction works for building the head
		const Math::Vector3 reference = fabsf(direction.y) < 0.99f ? Math::Vector3(0.0f, 1.0f, 0.0f) : Math::Vector3(1.0f, 0.0f, 0.0f);
		const Math::Vector3 side = direction.Cross(reference).GetNormal();
		const Math::Vector3 up = direction.Cross(side).GetNormal();

		const float headLength = length * 0.2f;
		const float headRadius = headLength * 0.5f;
		const Math::Vector3 headBase = end - direction * headLength;
		DrawLine(end, headBase + side * headRadius, color);
		DrawLine(end, headBase - side * headRadius, color);
		DrawLine(end, headBase + up * headRadius, color);
		DrawLine(end, headBase - up * headRadius, color);
		DrawWireCircle(headBase, side, up, headRadius, color);
	}

	void DrawWireFrustum(const Math::Matrix& matrix, float fovRadians, float aspectRatio, float nearDistance, float farDistance, const Math::Vector4& color)
	{
		const Math::Vector3 position = matrix.GetPosition();
		const Math::Vector3 front = matrix.GetFront();
		const Math::Vector3 up = matrix.GetUp();
		const Math::Vector3 right = -matrix.GetLeft();

		const float tanHalfFov = tanf(fovRadians * 0.5f);
		Math::Vector3 nearCorners[4];
		Math::Vector3 farCorners[4];
		for (int i = 0; i < 4; i++)
		{
			// Top left, top right, bottom right, bottom left
			const float sx = (i == 0 || i == 3) ? -1.0f : 1.0f;
			const float sy = (i < 2) ? 1.0f : -1.0f;
			nearCorners[i] = position + front * nearDistance + right * (sx * tanHalfFov * aspectRatio * nearDistance) + up * (sy * tanHalfFov * nearDistance);
			farCorners[i] = position + front * farDistance + right * (sx * tanHalfFov * aspectRatio * farDistance) + up * (sy * tanHalfFov * farDistance);
		}
		for (int i = 0; i < 4; i++)
		{
			const int next = (i + 1) % 4;
			DrawLine(nearCorners[i], nearCorners[next], color);
			DrawLine(farCorners[i], farCorners[next], color);
			DrawLine(nearCorners[i], farCorners[i], color);
		}
		// Small triangle on top shows which way is up
		const Math::Vector3 topCenter = (farCorners[0] + farCorners[1]) * 0.5f;
		const float triangleSize = tanHalfFov * farDistance * 0.4f;
		const Math::Vector3 triangleTip = topCenter + up * triangleSize;
		DrawLine(topCenter - right * triangleSize, triangleTip, color);
		DrawLine(topCenter + right * triangleSize, triangleTip, color);
	}

	void DrawLight(const Light* light)
	{
		RenderManager::GetInstance()->GetPbrRenderer()->RenderLight(light);
	}

	Math::Vector2i GetWindowSize()
	{
		Math::Vector2 windowSize = RenderManager::GetInstance()->GetWindowsManager()->GetWindowSize();

		return Math::Vector2i(static_cast<int>(windowSize.x), static_cast<int>(windowSize.y));
	}

	Math::Vector2 GetViewportSizef()
	{
		return RenderManager::GetInstance()->GetViewportSize();
	}

	Math::Vector2 GetViewportPosition()
	{
		return RenderManager::GetInstance()->GetViewportPos();
	}

	Math::Vector2 GetWindowSizef()
	{
		return RenderManager::GetInstance()->GetWindowsManager()->GetWindowSize();
	}

	void SetWindowSize(const Math::Vector2i& size) 
	{
		RECT desktop;
		GetWindowRect(GetDesktopWindow(), &desktop);

		MoveWindow(Render::GetWindowHandle(),
			desktop.right / 2 - size.x / 2,
			desktop.bottom / 2 - size.y / 2,
			size.x,
			size.y,
			TRUE
		);
	}

	void SetWindowIcon(const std::string& iconName)
	{
		auto windowHandle = Render::GetWindowHandle();

		HANDLE hIcon = LoadImageA(0, iconName.c_str(), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE | LR_LOADFROMFILE);
		SendMessage(windowHandle, WM_SETICON, ICON_SMALL, (LPARAM)hIcon);
		SendMessage(windowHandle, WM_SETICON, ICON_BIG, (LPARAM)hIcon);
	}

	void SetWindowTitle(const std::string& windowTitle)
	{
		SetWindowTextA(Render::GetWindowHandle(), windowTitle.c_str());

	}

	void ShowWindow(const bool show)
	{
		ShowWindow(Render::GetWindowHandle(), show ? SW_SHOW : SW_HIDE);
	}

	void EnableDraggableBorders(const bool enable)
	{
		if (enable)
		{
			::SetWindowLong(Render::GetWindowHandle(), GWL_STYLE, GetWindowLong(Render::GetWindowHandle(), GWL_STYLE) | WS_SIZEBOX);
		}
		else
		{
			::SetWindowLong(Render::GetWindowHandle(), GWL_STYLE, GetWindowLong(Render::GetWindowHandle(), GWL_STYLE) & ~WS_SIZEBOX);
		}
	}
	HWND GetWindowHandle()
	{
		return RenderManager::GetInstance()->GetWindowsManager()->GetWindowHandle();
	}
	HINSTANCE GetWinInstance()
	{
		return RenderManager::GetInstance()->GetWindowsManager()->GetWinInstance();
	}

	void CopyRenderTarget(ID3D11DeviceContext* context, ID3D11RenderTargetView* destination, ID3D11RenderTargetView* source)
	{
		ID3D11Resource* pSrcResource = nullptr;
		ID3D11Resource* pDstResource = nullptr;
		destination->GetResource(&pDstResource);
		source->GetResource(&pSrcResource);
		context->CopyResource(pDstResource, pSrcResource);
		pSrcResource->Release();
		pDstResource->Release();
	}

	/*
	Math::Vector2 RenderManager::WorldspaceToScreenspace(const Math::Vector3& worldspace) const
	{
		DirectX::XMMATRIX viewProjMatrix = DirectX::XMMatrixMultiply(m_viewMatrix, m_projectionMatrix);
		DirectX::XMVECTOR worldCoords = DirectX::XMVectorSet(worldspace.x, worldspace.y, worldspace.z, 1.0f);
		DirectX::XMVECTOR clipCoords = DirectX::XMVector4Transform(worldCoords, viewProjMatrix);

		DirectX::XMFLOAT4 clipCoordsFloat;
		DirectX::XMStoreFloat4(&clipCoordsFloat, clipCoords);

		if (clipCoordsFloat.w == 0.0f) {
			return Math::Vector2(100, 100);
		}

		DirectX::XMVECTOR ndcCoords = DirectX::XMVectorDivide(clipCoords, DirectX::XMVectorSplatW(clipCoords));
		Math::Vector2 screenCoords;
		DirectX::XMFLOAT4 ndcCoordsFloat;
		DirectX::XMStoreFloat4(&ndcCoordsFloat, ndcCoords);
		screenCoords.x = (ndcCoordsFloat.x + 1.0f) * 0.5f * Render::GetWindowSize().x;
		screenCoords.y = (1.0f - ndcCoordsFloat.y) * 0.5f * Render::GetWindowSize().y;
		return screenCoords;
	}
	*/
};
