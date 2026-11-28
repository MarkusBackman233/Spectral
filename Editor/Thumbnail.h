#pragma once
#include <wrl/client.h>
#include <d3d11.h>
#include "Matrix.h"
#include "Vector4.h"
#include <unordered_map>
#include <memory>
#include <functional>

struct ID3D11Device;

class Mesh;
class DefaultMaterial;
class Model;
class Prefab;
struct SubMesh;


class Thumbnail
{
public:
	Thumbnail(Model* mesh);
	Thumbnail(DefaultMaterial* material);
	Thumbnail(Prefab* prefab);
	~Thumbnail();

	static void CreateResources(ID3D11Device* device);
	static void DestroyResources();

	void Render(Model* mesh, DefaultMaterial* material);
	// Renders every visible mesh in the prefab hierarchy, returns false when there is nothing to show
	bool Render(Prefab* prefab);
	void RenderSubMesh(Model* model, const SubMesh& subMesh, DefaultMaterial* material, const Math::Matrix& world, ID3D11DeviceContext* context);

	ID3D11ShaderResourceView* GetSRV() { return m_SRV.Get(); }
	// False for prefabs without any mesh, the asset browser shows an icon instead
	bool HasContent() const { return m_hasContent; }

private:
	void CreateRenderTarget();
	// Clears the target, frames the bounds with an orthographic camera looking from cameraPosition and calls draw
	void RenderScene(const Math::Vector3& center, float radius, const Math::Vector3& cameraPosition, const std::function<void(ID3D11DeviceContext*)>& draw);

	bool m_hasContent = true;

	Microsoft::WRL::ComPtr<ID3D11Texture2D> m_texture;
	Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_RTV;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_SRV;


	static struct GlobalThumbnailResources
	{
		Microsoft::WRL::ComPtr<ID3D11InputLayout>       m_pInputLayout;
		Microsoft::WRL::ComPtr<ID3D11VertexShader>      m_pVertexShader;
		Microsoft::WRL::ComPtr<ID3D11PixelShader>       m_pPixelShader;
		Microsoft::WRL::ComPtr<ID3D11Buffer>            m_pVertexConstantBufferData;
		Microsoft::WRL::ComPtr<ID3D11Buffer>            m_pPixelConstantBufferData;

		struct PixelConstantBuffer
		{
			Math::Vector4 data; // x = Shininess,  w = num lights
			Math::Vector4 data2; // x = hasBaseColor, y = hasNormal, z = linearFiltering, w = combined materials texture
			Math::Vector4 materialColor;
		};

		struct VertexConstantBuffer
		{
			Math::Matrix viewProjection;
			Math::Matrix modelPose;
			Math::Vector4 cameraPos;

		};

		static_assert((sizeof(VertexConstantBuffer) % 16) == 0, "Constant Buffer size must be 16-byte aligned");
		static_assert((sizeof(PixelConstantBuffer) % 16) == 0, "Constant Buffer size must be 16-byte aligned");

		VertexConstantBuffer m_vertexConstantBuffer;
		PixelConstantBuffer m_pixelConstantBuffer;
	} m_resources;

};

class ThumbnailManager
{
public:
	static std::shared_ptr<Thumbnail> GetThumbnail(Model* mesh);
	static void RegenerateThumbnail(Model* mesh);

	static std::shared_ptr<Thumbnail> GetThumbnail(DefaultMaterial* material);
	static void RegenerateThumbnail(DefaultMaterial* material);

	static std::shared_ptr<Thumbnail> GetThumbnail(Prefab* prefab);
	static void RegenerateThumbnail(Prefab* prefab);

	// Thumbnails are stored by file name, keeps the thumbnail of a renamed asset
	static void Rename(const std::string& oldFilename, const std::string& newFilename);


private:
	static std::unordered_map<std::string, std::shared_ptr<Thumbnail>> m_thumbnails;
};