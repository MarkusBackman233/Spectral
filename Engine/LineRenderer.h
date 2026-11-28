#pragma once
#include <d3d11.h>
#include "wrl.h"
#include "Vector3.h"
#include "Vector4.h"
#include <vector>
#include "ConstantBuffer.h"
#include "Matrix.h"
class DeviceResources;

class LineRenderer
{
public:
	void CreateResources(ID3D11Device* device);
	// otherView: a second view rendered into its own image (prefab editor), never the fullscreen game's back buffer
	void Render(ID3D11DeviceContext* context, const DeviceResources& deviceResources, bool otherView = false);
	void AddLine(const Math::Vector3& start, const Math::Vector3& end, const Math::Vector4& color);
	// Many lines at once: pairs of points (start, end, start, end...)
	void AddLines(const Math::Vector3* points, size_t pointCount, const Math::Vector4& color);
	// Drawn after the depth tested lines without a depth test, visible through geometry
	void AddLineOnTop(const Math::Vector3& start, const Math::Vector3& end, const Math::Vector4& color);
	// Blended, two sided, depth tested triangles without depth writes (corners in threes), drawn before the lines
	void AddTriangles(const Math::Vector3* points, size_t pointCount, const Math::Vector4& color);
	// A second view (the prefab editor) keeps its own lines: it swaps them in while it adds and draws them, and out again
	void SwapLineSet() { m_linesToDraw.swap(m_otherLinesToDraw); m_linesOnTop.swap(m_otherLinesOnTop); m_triangles.swap(m_otherTriangles); }
	// Drops the current set's lines without drawing them
	void Clear() { m_linesToDraw.clear(); m_linesOnTop.clear(); m_triangles.clear(); }

private:
	struct Vertex
	{
		Vertex(const Math::Vector3& position, const Math::Vector4& color)
		{
			memcpy(&Position, &position, sizeof(Position));
			memcpy(&Color, &color, sizeof(Color));
		}
		Math::Vector3 Position;
		Math::Vector4 Color;
	};

	Microsoft::WRL::ComPtr<ID3D11InputLayout>       m_pInputLayout;
	Microsoft::WRL::ComPtr<ID3D11VertexShader>      m_pVertexShader;
	Microsoft::WRL::ComPtr<ID3D11PixelShader>       m_pPixelShader;
	Microsoft::WRL::ComPtr<ID3D11Buffer>            m_pVertexConstantBufferData;
	Microsoft::WRL::ComPtr<ID3D11Buffer>            m_pPixelConstantBufferData;
	Microsoft::WRL::ComPtr<ID3D11DepthStencilState> m_noDepthWriteState;

	std::vector<Vertex> m_linesToDraw;
	std::vector<Vertex> m_linesOnTop;
	std::vector<Vertex> m_otherLinesToDraw;
	std::vector<Vertex> m_otherLinesOnTop;
	std::vector<Vertex> m_triangles;
	std::vector<Vertex> m_otherTriangles;
};

