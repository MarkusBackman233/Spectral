#include "LevelBuilder.h"
#include "Editor.h"
#include "EditorUtils.h"
#include "GameObject.h"
#include "ObjectManager.h"
#include "ComponentFactory.h"
#include "BrushComponent.h"
#include "ResourceManager.h"
#include "IOManager.h"
#include "Texture.h"
#include "DefaultMaterial.h"
#include "Thumbnail.h"
#include "iRender.h"
#include "iInput.h"
#include "Camera.h"
#include "UndoComponent.h"
#include "UndoCreateGameObject.h"
#include "UndoDeleteGameObject.h"
#include "UndoSetParent.h"
#include "UndoGroup.h"
#include "src/IMGUI/ImGuizmo.h"
#include "src/IMGUI/imgui_internal.h"
#include "iPhysics.h"
#include "rapidjson/document.h"
#include "RenderManager.h"
#include "DeviceResources.h"
#include <set>
#include <fstream>

namespace
{
	constexpr float GridSizes[] = { 0.0625f, 0.125f, 0.25f, 0.5f, 1.0f, 2.0f, 4.0f, 8.0f };
	constexpr int GridSizeCount = static_cast<int>(sizeof(GridSizes) / sizeof(GridSizes[0]));

	const Math::Vector4 PreviewColor(0.3f, 0.85f, 1.0f, 1.0f);
	const Math::Vector4 HoverColor(0.3f, 0.85f, 1.0f, 1.0f);
	const Math::Vector4 SelectedColor(1.0f, 0.6f, 0.1f, 1.0f);
	const Math::Vector4 ElementColor(1.0f, 1.0f, 1.0f, 0.9f);
	const Math::Vector4 CutColor(1.0f, 0.3f, 0.25f, 1.0f);

	const char* ToolNames[] = { "Object", "Vertex", "Edge", "Face", "Shape", "Poly", "Opening", "Cut" };
	const char* ToolKeys[] = { "1", "2", "3", "4", "B", "P", "O", "C" };
	// Font Awesome: arrow-pointer, circle-dot, slash, square, cube, draw-polygon, door-open, table-columns
	const char* ToolIcons[] = { "\xef\x89\x85", "\xef\x86\x92", "\xef\x9c\x95", "\xef\x83\x88", "\xef\x86\xb2", "\xef\x97\xae", "\xef\x94\xab", "\xef\x83\x9b" };
	const char* ToolHelp[] = {
		"Select whole brushes (also inside groups), Ctrl+click adds.\nW / E / R move, rotate and scale with grid snapping, F frames the selection.",
		"Edit the corners of the selected brushes. Click or Ctrl+click vertices, then W / E / R.\nShapes stay convex.",
		"Edit the edges of the selected brushes. Click or Ctrl+click edges, then W / E / R,\ne.g. raise one top edge for a slanted roof.",
		"Edit faces: click, Ctrl+click adds, double click selects the whole brush. Drag a selected face to push or pull\nthe selection. W / E / R, Shift+drag on the gizmo extrudes. Alt+click paints the current texture, Shift+click picks a face's texture.",
		"Draw blocks, floors, ceilings, rooms, stairs and more. Drag a footprint, then set the height.\nFloors and ceilings: click inside a room to fill it.",
		"Click corners to draw connected walls (click the first corner to close a room)\nor the outline of a solid shape such as an L-shaped floor.",
		"Cut doors and windows: point at a wall and click, or drag a rectangle on any face.",
		"Loop cut: split a brush in two across the edge nearest the mouse, like a loop cut in Blender.\nThe pieces can then be moved, textured and edited on their own. Shift cuts every piece of the object.",
	};

	// Order of the shapes in the panel, floors and ceilings next to the block because they are used the most
	const Brush::Shape ShapeOrder[] = { Brush::Shape::Block, Brush::Shape::Floor, Brush::Shape::Ceiling, Brush::Shape::Room, Brush::Shape::Stairs,
		Brush::Shape::Ramp, Brush::Shape::Cylinder, Brush::Shape::Arch, Brush::Shape::Pyramid };
	const char* GetShapeHelp(Brush::Shape shape)
	{
		switch (shape)
		{
		case Brush::Shape::Block:    return "A box. Drag the footprint, then move the mouse for the height and click";
		case Brush::Shape::Floor:    return "A floor slab whose top is where you click.\nClick inside a room to fill it wall to wall, or drag a footprint";
		case Brush::Shape::Ceiling:  return "A ceiling slab resting on top of the walls.\nClick inside a room to cover it, or drag a footprint";
		case Brush::Shape::Room:     return "A closed hollow box: four walls, floor and ceiling. Cut doors with the Opening tool";
		case Brush::Shape::Stairs:   return "Steps rising toward the facing direction (T turns it)";
		case Brush::Shape::Ramp:     return "A slope rising toward the facing direction (T turns it)";
		case Brush::Shape::Cylinder: return "A round column";
		case Brush::Shape::Arch:     return "A wall with an arched opening across the facing direction (T turns it)";
		case Brush::Shape::Pyramid:  return "A pyramid, e.g. for roofs";
		default:                     return "";
		}
	}

	const ImU32 AccentColor = IM_COL32(255, 170, 40, 255);
	// Selected tiles and segments: dark, so the orange text and frame stand out
	const ImU32 SelectedTileColor = IM_COL32(52, 44, 34, 255);

	// Lengths in meters without trailing zeros: 4, 2.5, 0.25
	std::string FormatMeters(float value)
	{
		char buffer[32];
		snprintf(buffer, sizeof(buffer), "%.3f", value);
		std::string text = buffer;
		text.erase(text.find_last_not_of('0') + 1);
		if (!text.empty() && text.back() == '.')
		{
			text.pop_back();
		}
		return text == "-0" ? "0" : text;
	}

	// Little line drawings of the brush shapes for the shape buttons, in a square of radius r around center
	void DrawShapeIcon(ImDrawList* drawList, ImVec2 center, float r, ImU32 color, Brush::Shape shape)
	{
		auto p = [&](float x, float y) { return ImVec2(center.x + x * r, center.y + y * r); };
		const float thickness = 1.5f;
		const ImU32 fill = (color & 0x00FFFFFF) | 0x50000000;
		const ImU32 faint = (color & 0x00FFFFFF) | 0x60000000;
		switch (shape)
		{
		case Brush::Shape::Block:
		{
			const ImVec2 top[4] = { p(0, -1), p(0.9f, -0.5f), p(0, 0), p(-0.9f, -0.5f) };
			drawList->AddConvexPolyFilled(top, 4, fill);
			drawList->AddPolyline(top, 4, color, ImDrawFlags_Closed, thickness);
			const ImVec2 sides[5] = { p(-0.9f, -0.5f), p(-0.9f, 0.5f), p(0, 1), p(0.9f, 0.5f), p(0.9f, -0.5f) };
			drawList->AddPolyline(sides, 5, color, 0, thickness);
			drawList->AddLine(p(0, 0), p(0, 1), color, thickness);
			break;
		}
		case Brush::Shape::Floor:
		case Brush::Shape::Ceiling:
		{
			// A room outline with the slab drawn solid at the bottom or the top
			drawList->AddRect(p(-1, -0.9f), p(1, 0.9f), faint, 0.0f, 0, 1.0f);
			const bool floor = shape == Brush::Shape::Floor;
			const ImVec2 min = floor ? p(-1, 0.55f) : p(-1, -0.9f);
			const ImVec2 max = floor ? p(1, 0.9f) : p(1, -0.55f);
			drawList->AddRectFilled(min, max, color);
			// Arrow toward the slab
			const float direction = floor ? 1.0f : -1.0f;
			drawList->AddLine(p(0, -0.35f * direction), p(0, 0.3f * direction), color, thickness);
			drawList->AddTriangleFilled(p(-0.25f, 0.15f * direction), p(0.25f, 0.15f * direction), p(0, 0.42f * direction), color);
			break;
		}
		case Brush::Shape::Room:
		{
			drawList->AddRectFilled(p(-1, -0.9f), p(1, 0.9f), fill);
			drawList->AddRect(p(-1, -0.9f), p(1, 0.9f), color, 0.0f, 0, thickness);
			drawList->AddRectFilled(p(-0.7f, -0.6f), p(0.7f, 0.6f), ImGui::GetColorU32(ImGuiCol_Button));
			drawList->AddRect(p(-0.7f, -0.6f), p(0.7f, 0.6f), color, 0.0f, 0, thickness);
			break;
		}
		case Brush::Shape::Stairs:
		{
			const ImVec2 outline[8] = { p(-1, 0.9f), p(-1, 0.35f), p(-0.33f, 0.35f), p(-0.33f, -0.2f), p(0.33f, -0.2f), p(0.33f, -0.75f), p(1, -0.75f), p(1, 0.9f) };
			drawList->AddPolyline(outline, 8, color, ImDrawFlags_Closed, thickness);
			break;
		}
		case Brush::Shape::Ramp:
		{
			const ImVec2 triangle[3] = { p(-1, 0.8f), p(1, 0.8f), p(1, -0.8f) };
			drawList->AddConvexPolyFilled(triangle, 3, fill);
			drawList->AddPolyline(triangle, 3, color, ImDrawFlags_Closed, thickness);
			break;
		}
		case Brush::Shape::Cylinder:
		{
			drawList->AddEllipse(p(0, -0.6f), ImVec2(0.8f * r, 0.3f * r), color, 0.0f, 24, thickness);
			drawList->AddLine(p(-0.8f, -0.6f), p(-0.8f, 0.6f), color, thickness);
			drawList->AddLine(p(0.8f, -0.6f), p(0.8f, 0.6f), color, thickness);
			drawList->PathArcTo(p(0, 0.6f), 0.8f * r, 0.0f, 3.14159265f, 16);
			drawList->PathStroke(color, 0, thickness);
			break;
		}
		case Brush::Shape::Arch:
		{
			drawList->PathLineTo(p(-1, 0.9f));
			drawList->PathLineTo(p(-1, -0.8f));
			drawList->PathLineTo(p(1, -0.8f));
			drawList->PathLineTo(p(1, 0.9f));
			drawList->PathLineTo(p(0.5f, 0.9f));
			drawList->PathLineTo(p(0.5f, 0.15f));
			drawList->PathArcTo(p(0, 0.15f), 0.5f * r, 0.0f, -3.14159265f, 16);
			drawList->PathLineTo(p(-0.5f, 0.9f));
			drawList->PathStroke(color, ImDrawFlags_Closed, thickness);
			break;
		}
		case Brush::Shape::Pyramid:
		{
			const ImVec2 triangle[3] = { p(0, -1), p(1, 0.8f), p(-1, 0.8f) };
			drawList->AddConvexPolyFilled(triangle, 3, fill);
			drawList->AddPolyline(triangle, 3, color, ImDrawFlags_Closed, thickness);
			drawList->AddLine(p(0, -1), p(0.25f, 0.8f), color, thickness);
			break;
		}
		default:
			break;
		}
	}

	// A button with an icon (a Font Awesome glyph or a shape drawing) above a short label, and the shortcut key in
	// the corner. The selected one gets an accent frame
	bool Tile(const char* label, const char* icon, const char* key, bool selected, const ImVec2& size, int shape = -1)
	{
		ImGui::PushID(label);
		const bool pressed = ImGui::InvisibleButton("##Tile", size);
		const bool hovered = ImGui::IsItemHovered();
		const bool held = ImGui::IsItemActive();
		const ImVec2 min = ImGui::GetItemRectMin();
		const ImVec2 max = ImGui::GetItemRectMax();
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		const float rounding = 4.0f;
		const ImU32 background = selected ? SelectedTileColor : ImGui::GetColorU32(held ? ImGuiCol_ButtonActive : hovered ? ImGuiCol_ButtonHovered : ImGuiCol_Button);
		drawList->AddRectFilled(min, max, background, rounding);
		if (selected)
		{
			drawList->AddRect(min, max, AccentColor, rounding, 0, 2.0f);
		}
		const ImU32 textColor = selected ? AccentColor : ImGui::GetColorU32(ImGuiCol_Text);
		const float lineHeight = ImGui::GetTextLineHeight();
		const ImVec2 iconCenter((min.x + max.x) * 0.5f, min.y + (size.y - lineHeight) * 0.5f);
		if (shape >= 0)
		{
			DrawShapeIcon(drawList, iconCenter, lineHeight * 0.55f, selected ? AccentColor : textColor, static_cast<Brush::Shape>(shape));
		}
		else if (icon)
		{
			const ImVec2 iconSize = ImGui::CalcTextSize(icon);
			drawList->AddText(ImVec2(iconCenter.x - iconSize.x * 0.5f, iconCenter.y - iconSize.y * 0.5f), selected ? AccentColor : textColor, icon);
		}
		const ImVec2 labelSize = ImGui::CalcTextSize(label);
		drawList->PushClipRect(min, max, true);
		drawList->AddText(ImVec2((min.x + max.x - labelSize.x) * 0.5f, max.y - lineHeight - 3.0f), textColor, label);
		if (key)
		{
			const ImVec2 keySize = ImGui::CalcTextSize(key);
			drawList->AddText(ImVec2(max.x - keySize.x - 4.0f, min.y + 2.0f), ImGui::GetColorU32(ImGuiCol_TextDisabled), key);
		}
		drawList->PopClipRect();
		ImGui::PopID();
		return pressed;
	}

	// Equal width buttons in one row, the selected one highlighted. Returns the clicked index or -1
	int Segmented(const char* const* labels, int count, int selected, float totalWidth = 0.0f)
	{
		int clicked = -1;
		const float spacing = 2.0f;
		const float width = ((totalWidth > 0.0f ? totalWidth : ImGui::GetContentRegionAvail().x) - spacing * (count - 1)) / count;
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(spacing, ImGui::GetStyle().ItemSpacing.y));
		for (int i = 0; i < count; i++)
		{
			if (i > 0)
			{
				ImGui::SameLine();
			}
			const bool active = i == selected;
			if (active)
			{
				ImGui::PushStyleColor(ImGuiCol_Button, ImGui::ColorConvertU32ToFloat4(SelectedTileColor));
				ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImGui::ColorConvertU32ToFloat4(SelectedTileColor));
				ImGui::PushStyleColor(ImGuiCol_Border, ImGui::ColorConvertU32ToFloat4(AccentColor));
				ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(AccentColor));
			}
			if (ImGui::Button(labels[i], ImVec2(width, 0.0f)))
			{
				clicked = i;
			}
			if (active)
			{
				ImGui::PopStyleColor(4);
			}
		}
		ImGui::PopStyleVar();
		return clicked;
	}

	// Label on the left of a full width widget, like a property sheet
	void PropertyLabel(const char* label, float labelWidth = 118.0f)
	{
		ImGui::AlignTextToFramePadding();
		ImGui::TextUnformatted(label);
		ImGui::SameLine(labelWidth);
		ImGui::SetNextItemWidth(-1.0f);
	}

	bool IsKeyPressed(ImGuiKey key)
	{
		return ImGui::IsKeyPressed(key, false);
	}

	Math::Vector3 Horizontal(const Math::Vector3& v)
	{
		return Math::Vector3(v.x, 0.0f, v.z);
	}

	float Cross2D(const Math::Vector3& a, const Math::Vector3& b)
	{
		return a.x * b.z - a.z * b.x;
	}

	// Intersection of two lines in the xz plane, false when they are parallel
	bool IntersectLines(const Math::Vector3& pointA, const Math::Vector3& directionA, const Math::Vector3& pointB, const Math::Vector3& directionB, Math::Vector3& result)
	{
		const float denominator = Cross2D(directionA, directionB);
		if (std::abs(denominator) < 1e-5f)
		{
			return false;
		}
		const float t = Cross2D(pointB - pointA, directionB) / denominator;
		result = pointA + directionA * t;
		return true;
	}

	bool IsConvex(const std::vector<Math::Vector3>& polygon)
	{
		float sign = 0.0f;
		for (size_t i = 0; i < polygon.size(); i++)
		{
			const Math::Vector3& a = polygon[i];
			const Math::Vector3& b = polygon[(i + 1) % polygon.size()];
			const Math::Vector3& c = polygon[(i + 2) % polygon.size()];
			const float cross = Cross2D(b - a, c - b);
			if (std::abs(cross) < 1e-6f)
			{
				continue;
			}
			if (sign != 0.0f && (cross > 0.0f) != (sign > 0.0f))
			{
				return false;
			}
			sign = cross;
		}
		return sign != 0.0f;
	}

	void CollectBrushObjects(GameObject* object, std::vector<GameObject*>& objects)
	{
		if (object->GetComponentOfType<BrushComponent>() && std::find(objects.begin(), objects.end(), object) == objects.end())
		{
			objects.push_back(object);
		}
		for (GameObject* child : object->GetChildren())
		{
			CollectBrushObjects(child, objects);
		}
	}

	bool BoundsOverlap(const Math::Vector3& minA, const Math::Vector3& maxA, const Math::Vector3& minB, const Math::Vector3& maxB)
	{
		return minA.x < maxB.x && maxA.x > minB.x && minA.y < maxB.y && maxA.y > minB.y && minA.z < maxB.z && maxA.z > minB.z;
	}

	bool GetWorldBounds(BrushComponent* brush, Math::Vector3& min, Math::Vector3& max)
	{
		min = Math::Vector3(FLT_MAX, FLT_MAX, FLT_MAX);
		max = Math::Vector3(-FLT_MAX, -FLT_MAX, -FLT_MAX);
		bool any = false;
		for (size_t i = 0; i < brush->GetSolids().size(); i++)
		{
			Math::Vector3 solidMin, solidMax;
			if (Brush::GetBounds(brush->GetWorldSolid(i), solidMin, solidMax))
			{
				min = Math::Vector3(std::min(min.x, solidMin.x), std::min(min.y, solidMin.y), std::min(min.z, solidMin.z));
				max = Math::Vector3(std::max(max.x, solidMax.x), std::max(max.y, solidMax.y), std::max(max.z, solidMax.z));
				any = true;
			}
		}
		return any;
	}

	void AddUndo(std::vector<std::shared_ptr<Undo>> actions)
	{
		if (actions.empty())
		{
			return;
		}
		Editor::GetInstance()->AddUndoAction(actions.size() == 1 ? actions.front() : std::make_shared<UndoGroup>(std::move(actions)));
	}

	bool SamePosition(const Math::Vector3& a, const Math::Vector3& b)
	{
		return (a - b).LengthSquared() < 1e-6f;
	}

	// Outward normal of a polygon that is clockwise seen from outside
	Math::Vector3 PolygonNormal(const std::vector<Math::Vector3>& polygon)
	{
		Math::Vector3 sum;
		for (size_t i = 0; i < polygon.size(); i++)
		{
			sum += polygon[i].Cross(polygon[(i + 1) % polygon.size()]);
		}
		return sum.LengthSquared() > 1e-12f ? -sum.GetNormal() : Math::Vector3(0.0f, 1.0f, 0.0f);
	}

	Math::Vector3 Centroid(const std::vector<Math::Vector3>& points)
	{
		Math::Vector3 sum;
		for (const Math::Vector3& point : points)
		{
			sum += point;
		}
		return points.empty() ? sum : sum / static_cast<float>(points.size());
	}

	Math::Matrix BasisMatrix(const Math::Vector3& u, const Math::Vector3& v, const Math::Vector3& n, const Math::Vector3& position)
	{
		Math::Matrix matrix = Math::Matrix::MakeIdentity();
		const Math::Vector3 rows[4] = { u, v, n, position };
		for (int row = 0; row < 4; row++)
		{
			matrix.data[row][0] = rows[row].x;
			matrix.data[row][1] = rows[row].y;
			matrix.data[row][2] = rows[row].z;
		}
		return matrix;
	}

	// World size of a pixel at a position, for handles that keep their size on screen
	float PixelSize(const Math::Vector3& position)
	{
		return std::max(0.0005f, (Render::GetCameraPosition() - position).Length() * 0.0012f);
	}

	void DrawMarker(const Math::Vector3& position, const Math::Vector4& color, float pixels)
	{
		Camera* camera = Render::GetCamera();
		const Math::Vector3 right = camera->GetWorldMatrix().GetLeft() * (PixelSize(position) * pixels);
		const Math::Vector3 up = camera->GetWorldMatrix().GetUp() * (PixelSize(position) * pixels);
		for (float offset = -1.0f; offset <= 1.0f; offset += 0.5f)
		{
			Render::DrawLineOnTop(position - right + up * offset, position + right + up * offset, color);
		}
	}

	bool ToScreen(const Math::Vector3& position, ImVec2& screen)
	{
		Math::Vector2 point;
		if (!EditorUtils::WorldToScreen(position, point))
		{
			return false;
		}
		screen = ImVec2(point.x, point.y);
		return true;
	}

	// The part of a segment in front of the camera, in screen pixels. Unlike ToScreen the ends may be off screen:
	// walls and floors are long, and their edges were not pickable while one end was outside the view
	bool SegmentToScreen(const Math::Vector3& a, const Math::Vector3& b, ImVec2& screenA, ImVec2& screenB)
	{
		const Math::Matrix viewProj = Render::GetViewMatrix() * Render::GetProjectionMatrix();
		auto toClip = [&viewProj](const Math::Vector3& p, float clip[4])
		{
			for (int c = 0; c < 4; c++)
			{
				clip[c] = p.x * viewProj.data[0][c] + p.y * viewProj.data[1][c] + p.z * viewProj.data[2][c] + viewProj.data[3][c];
			}
		};
		float clipA[4], clipB[4];
		toClip(a, clipA);
		toClip(b, clipB);
		// w is the view depth, cut the segment where it goes behind the camera
		const float nearW = 0.01f;
		if (clipA[3] < nearW && clipB[3] < nearW)
		{
			return false;
		}
		if (clipA[3] < nearW || clipB[3] < nearW)
		{
			float* behind = clipA[3] < nearW ? clipA : clipB;
			const float* front = clipA[3] < nearW ? clipB : clipA;
			const float t = (nearW - behind[3]) / (front[3] - behind[3]);
			for (int c = 0; c < 4; c++)
			{
				behind[c] += (front[c] - behind[c]) * t;
			}
		}
		const Math::Vector2 position = Render::GetViewportPosition();
		const Math::Vector2 size = Render::GetViewportSizef();
		screenA = ImVec2(position.x + (clipA[0] / clipA[3] + 1.0f) * 0.5f * size.x, position.y + (1.0f - clipA[1] / clipA[3]) * 0.5f * size.y);
		screenB = ImVec2(position.x + (clipB[0] / clipB[3] + 1.0f) * 0.5f * size.x, position.y + (1.0f - clipB[1] / clipB[3]) * 0.5f * size.y);
		return true;
	}

	float DistanceToSegment(const ImVec2& p, const ImVec2& a, const ImVec2& b)
	{
		const float dx = b.x - a.x, dy = b.y - a.y;
		const float lengthSquared = dx * dx + dy * dy;
		float t = lengthSquared > 0.0f ? ((p.x - a.x) * dx + (p.y - a.y) * dy) / lengthSquared : 0.0f;
		t = std::clamp(t, 0.0f, 1.0f);
		const float x = a.x + dx * t - p.x, y = a.y + dy * t - p.y;
		return std::sqrt(x * x + y * y);
	}

	// Edges of the brush in world space, every edge once
	std::vector<std::pair<Math::Vector3, Math::Vector3>> GetWorldEdges(BrushComponent* brush)
	{
		std::vector<std::pair<Math::Vector3, Math::Vector3>> edges;
		for (size_t solid = 0; solid < brush->GetSolids().size(); solid++)
		{
			for (const Brush::Polygon& polygon : brush->GetWorldPolygons(solid))
			{
				for (size_t i = 0; i < polygon.Vertices.size(); i++)
				{
					const Math::Vector3& a = polygon.Vertices[i];
					const Math::Vector3& b = polygon.Vertices[(i + 1) % polygon.Vertices.size()];
					const bool known = std::any_of(edges.begin(), edges.end(), [&](const auto& edge)
					{
						return (SamePosition(edge.first, a) && SamePosition(edge.second, b)) || (SamePosition(edge.first, b) && SamePosition(edge.second, a));
					});
					if (!known)
					{
						edges.emplace_back(a, b);
					}
				}
			}
		}
		return edges;
	}

	std::vector<Math::Vector3> GetWorldVertices(BrushComponent* brush)
	{
		std::vector<Math::Vector3> vertices;
		for (size_t solid = 0; solid < brush->GetSolids().size(); solid++)
		{
			for (const Math::Vector3& vertex : Brush::GetVertices(brush->GetWorldSolid(solid)))
			{
				if (std::none_of(vertices.begin(), vertices.end(), [&](const Math::Vector3& other) { return SamePosition(other, vertex); }))
				{
					vertices.push_back(vertex);
				}
			}
		}
		return vertices;
	}

	// Parameter t of the point on the line point + axis * t closest to the ray, false when they are nearly parallel
	bool ClosestOnLine(const Math::Vector3& point, const Math::Vector3& axis, const Math::Vector3& origin, const Math::Vector3& direction, float& t)
	{
		const Math::Vector3 d = direction.GetNormal();
		const float b = axis.Dot(d);
		const float denominator = 1.0f - b * b;
		if (denominator < 1e-3f)
		{
			return false;
		}
		const Math::Vector3 w = point - origin;
		t = (b * d.Dot(w) - axis.Dot(w)) / denominator;
		return true;
	}

	// Convex outline of the points seen from above (x and z), counterclockwise
	std::vector<Math::Vector3> ConvexHull2D(std::vector<Math::Vector3> points)
	{
		std::sort(points.begin(), points.end(), [](const Math::Vector3& a, const Math::Vector3& b) { return a.x < b.x || (a.x == b.x && a.z < b.z); });
		if (points.size() < 3)
		{
			return points;
		}
		// Monotone chain: the lower then the upper side
		std::vector<Math::Vector3> hull(points.size() * 2);
		size_t count = 0;
		for (int pass = 0; pass < 2; pass++)
		{
			const size_t start = count;
			for (size_t i = 0; i < points.size(); i++)
			{
				const Math::Vector3& point = pass == 0 ? points[i] : points[points.size() - 1 - i];
				while (count >= start + 2 && Cross2D(hull[count - 1] - hull[count - 2], point - hull[count - 1]) <= 1e-6f)
				{
					count--;
				}
				hull[count++] = point;
			}
			count--;
		}
		hull.resize(count);
		return hull;
	}

	// Where a ray enters and leaves a convex solid and through which faces. False when it misses or starts inside
	bool RayThroughSolid(const Brush::Solid& solid, const Math::Vector3& origin, const Math::Vector3& direction, float& enter, int& enterFace, float& exit, int& exitFace)
	{
		enter = -FLT_MAX;
		exit = FLT_MAX;
		enterFace = -1;
		exitFace = -1;
		for (size_t i = 0; i < solid.Faces.size(); i++)
		{
			const Brush::Face& face = solid.Faces[i];
			const float denominator = face.Normal.Dot(direction);
			const float planeDistance = face.Distance - face.Normal.Dot(origin);
			if (std::abs(denominator) < 1e-8f)
			{
				if (planeDistance < 0.0f)
				{
					return false;
				}
				continue;
			}
			const float t = planeDistance / denominator;
			if (denominator < 0.0f && t > enter)
			{
				enter = t;
				enterFace = static_cast<int>(i);
			}
			else if (denominator > 0.0f && t < exit)
			{
				exit = t;
				exitFace = static_cast<int>(i);
			}
		}
		return enterFace >= 0 && exitFace >= 0 && enter > 0.0f && enter < exit;
	}

	// Floor areas are worked out on footprints seen from above: convex polygons of x and z in double precision,
	// with a positive signed area (counterclockwise with x right and z up)
	struct Point2
	{
		double x = 0.0;
		double z = 0.0;
	};
	using Polygon2 = std::vector<Point2>;
	// Corners closer than this are one corner. Brush corners are floats, far from the origin they are off by 0.1 mm
	constexpr double PointEpsilon = 1e-3;

	double Cross2(const Point2& a, const Point2& b, const Point2& c)
	{
		return (b.x - a.x) * (c.z - a.z) - (b.z - a.z) * (c.x - a.x);
	}

	double SignedArea(const Polygon2& polygon)
	{
		double area = 0.0;
		for (size_t i = 0; i < polygon.size(); i++)
		{
			const Point2& a = polygon[i];
			const Point2& b = polygon[(i + 1) % polygon.size()];
			area += a.x * b.z - b.x * a.z;
		}
		return area * 0.5;
	}

	// Narrower than width: nothing, or a strip where two footprints only touch. Real thin pieces left by cuts along
	// nearly the same line are kept by default, dropping them leaves holes
	bool IsSliver(const Polygon2& polygon, double width = 1e-6)
	{
		if (polygon.size() < 3)
		{
			return true;
		}
		double longest = 0.0;
		for (size_t i = 0; i < polygon.size(); i++)
		{
			const Point2& a = polygon[i];
			const Point2& b = polygon[(i + 1) % polygon.size()];
			longest = std::max(longest, std::hypot(b.x - a.x, b.z - a.z));
		}
		const double area = SignedArea(polygon);
		return area < 1e-9 || area / longest < width;
	}

	void GetBounds2(const Polygon2& polygon, Point2& min, Point2& max)
	{
		min = { DBL_MAX, DBL_MAX };
		max = { -DBL_MAX, -DBL_MAX };
		for (const Point2& point : polygon)
		{
			min = { std::min(min.x, point.x), std::min(min.z, point.z) };
			max = { std::max(max.x, point.x), std::max(max.z, point.z) };
		}
	}

	bool BoundsTouch2(const Polygon2& a, const Polygon2& b, double margin)
	{
		Point2 minA, maxA, minB, maxB;
		GetBounds2(a, minA, maxA);
		GetBounds2(b, minB, maxB);
		return minA.x <= maxB.x + margin && maxA.x >= minB.x - margin && minA.z <= maxB.z + margin && maxA.z >= minB.z - margin;
	}

	// The part of a convex polygon left of the line from a to b (right with keepLeft false)
	Polygon2 ClipToLine(const Polygon2& polygon, const Point2& a, const Point2& b, bool keepLeft)
	{
		const double length = std::hypot(b.x - a.x, b.z - a.z);
		if (length < 1e-12)
		{
			return polygon;
		}
		auto side = [&](const Point2& p) { return Cross2(a, b, p) / length * (keepLeft ? 1.0 : -1.0); };
		Polygon2 result;
		for (size_t i = 0; i < polygon.size(); i++)
		{
			const Point2& current = polygon[i];
			const Point2& next = polygon[(i + 1) % polygon.size()];
			const double sideCurrent = side(current);
			const double sideNext = side(next);
			if (sideCurrent >= -1e-9)
			{
				result.push_back(current);
			}
			if ((sideCurrent > 1e-9 && sideNext < -1e-9) || (sideCurrent < -1e-9 && sideNext > 1e-9))
			{
				const double t = sideCurrent / (sideCurrent - sideNext);
				result.push_back({ current.x + (next.x - current.x) * t, current.z + (next.z - current.z) * t });
			}
		}
		// Without repeated corners
		Polygon2 cleaned;
		for (const Point2& point : result)
		{
			if (cleaned.empty() || std::hypot(point.x - cleaned.back().x, point.z - cleaned.back().z) > 1e-7)
			{
				cleaned.push_back(point);
			}
		}
		while (cleaned.size() > 1 && std::hypot(cleaned.front().x - cleaned.back().x, cleaned.front().z - cleaned.back().z) <= 1e-7)
		{
			cleaned.pop_back();
		}
		return cleaned.size() >= 3 ? cleaned : Polygon2();
	}

	Polygon2 IntersectConvex(Polygon2 polygon, const Polygon2& clip)
	{
		for (size_t i = 0; i < clip.size() && !polygon.empty(); i++)
		{
			polygon = ClipToLine(polygon, clip[i], clip[(i + 1) % clip.size()], true);
		}
		return polygon;
	}

	// Convex pieces of polygon outside cutter, appended to pieces
	void SubtractConvex(const Polygon2& polygon, const Polygon2& cutter, std::vector<Polygon2>& pieces)
	{
		if (!BoundsTouch2(polygon, cutter, 0.0) || IsSliver(IntersectConvex(polygon, cutter)))
		{
			pieces.push_back(polygon);
			return;
		}
		Polygon2 remaining = polygon;
		for (size_t i = 0; i < cutter.size() && !remaining.empty(); i++)
		{
			const Polygon2 outside = ClipToLine(remaining, cutter[i], cutter[(i + 1) % cutter.size()], false);
			if (!IsSliver(outside))
			{
				pieces.push_back(outside);
			}
			remaining = ClipToLine(remaining, cutter[i], cutter[(i + 1) % cutter.size()], true);
		}
	}

	// Pieces of the polygons outside every cutter
	std::vector<Polygon2> SubtractAll(std::vector<Polygon2> polygons, const std::vector<Polygon2>& cutters)
	{
		for (const Polygon2& cutter : cutters)
		{
			std::vector<Polygon2> remaining;
			for (const Polygon2& polygon : polygons)
			{
				SubtractConvex(polygon, cutter, remaining);
			}
			polygons = std::move(remaining);
		}
		return polygons;
	}

	// Neighbouring pieces: an edge of one lies along an edge of the other for some length
	bool SharesEdge(const Polygon2& a, const Polygon2& b)
	{
		if (!BoundsTouch2(a, b, PointEpsilon))
		{
			return false;
		}
		for (size_t i = 0; i < a.size(); i++)
		{
			const Point2& a0 = a[i];
			const Point2& a1 = a[(i + 1) % a.size()];
			const double length = std::hypot(a1.x - a0.x, a1.z - a0.z);
			if (length < 1e-9)
			{
				continue;
			}
			const Point2 direction = { (a1.x - a0.x) / length, (a1.z - a0.z) / length };
			for (size_t j = 0; j < b.size(); j++)
			{
				const Point2& b0 = b[j];
				const Point2& b1 = b[(j + 1) % b.size()];
				if (std::abs(Cross2(a0, a1, b0)) / length > PointEpsilon || std::abs(Cross2(a0, a1, b1)) / length > PointEpsilon)
				{
					continue;
				}
				const double t0 = (b0.x - a0.x) * direction.x + (b0.z - a0.z) * direction.z;
				const double t1 = (b1.x - a0.x) * direction.x + (b1.z - a0.z) * direction.z;
				if (std::min(length, std::max(t0, t1)) - std::max(0.0, std::min(t0, t1)) > 1e-3)
				{
					return true;
				}
			}
		}
		return false;
	}

	bool ContainsPoint(const Polygon2& polygon, const Point2& point)
	{
		for (size_t i = 0; i < polygon.size(); i++)
		{
			if (Cross2(polygon[i], polygon[(i + 1) % polygon.size()], point) < -1e-6)
			{
				return false;
			}
		}
		return polygon.size() >= 3;
	}

	Polygon2 ToPolygon2(const std::vector<Math::Vector3>& points)
	{
		Polygon2 polygon;
		for (const Math::Vector3& point : points)
		{
			polygon.push_back({ point.x, point.z });
		}
		if (SignedArea(polygon) < 0.0)
		{
			std::reverse(polygon.begin(), polygon.end());
		}
		return polygon;
	}

	std::vector<Math::Vector3> ToPoints(const Polygon2& polygon, float y)
	{
		std::vector<Math::Vector3> points;
		for (const Point2& point : polygon)
		{
			points.emplace_back(static_cast<float>(point.x), y, static_cast<float>(point.z));
		}
		return points;
	}

	// The solid seen from above
	Polygon2 GetFootprint(const Brush::Solid& solid)
	{
		return ToPolygon2(ConvexHull2D(Brush::GetVertices(solid)));
	}

	// Thickness of a convex footprint: its smallest width across any of its edges
	double GetMinimumWidth(const Polygon2& polygon)
	{
		double width = DBL_MAX;
		for (size_t i = 0; i < polygon.size(); i++)
		{
			const Point2& a = polygon[i];
			const Point2& b = polygon[(i + 1) % polygon.size()];
			const double length = std::hypot(b.x - a.x, b.z - a.z);
			if (length < 1e-9)
			{
				continue;
			}
			double farthest = 0.0;
			for (const Point2& point : polygon)
			{
				farthest = std::max(farthest, Cross2(a, b, point) / length);
			}
			width = std::min(width, farthest);
		}
		return width;
	}

	// The polygon grown by distance in x and z: a square around every corner, so every point within distance is in
	Polygon2 Grow(const Polygon2& polygon, double distance)
	{
		std::vector<Point2> corners;
		for (const Point2& point : polygon)
		{
			for (int corner = 0; corner < 4; corner++)
			{
				corners.push_back({ point.x + (corner & 1 ? distance : -distance), point.z + (corner & 2 ? distance : -distance) });
			}
		}
		// Monotone chain hull, like ConvexHull2D in double precision
		std::sort(corners.begin(), corners.end(), [](const Point2& a, const Point2& b) { return a.x < b.x || (a.x == b.x && a.z < b.z); });
		Polygon2 hull(corners.size() * 2);
		size_t count = 0;
		for (int pass = 0; pass < 2; pass++)
		{
			const size_t start = count;
			for (size_t i = 0; i < corners.size(); i++)
			{
				const Point2& point = pass == 0 ? corners[i] : corners[corners.size() - 1 - i];
				while (count >= start + 2 && Cross2(hull[count - 2], hull[count - 1], point) <= 1e-12)
				{
					count--;
				}
				hull[count++] = point;
			}
			count--;
		}
		hull.resize(count);
		return hull;
	}

	// Free space inside walls: the box minus the wall footprints, without the pieces connected to the box's border.
	// With a seed only the space around it, empty when the seed is in a wall or the space reaches the border
	std::vector<Polygon2> FindEnclosedPieces(const std::vector<Polygon2>& walls, const Point2& min, const Point2& max, const Point2* seed)
	{
		const Polygon2 box = { { min.x, min.z }, { max.x, min.z }, { max.x, max.z }, { min.x, max.z } };
		const std::vector<Polygon2> free = SubtractAll({ box }, walls);
		auto onBorder = [&](const Polygon2& piece)
		{
			return std::any_of(piece.begin(), piece.end(), [&](const Point2& point)
			{
				return point.x < min.x + PointEpsilon || point.x > max.x - PointEpsilon || point.z < min.z + PointEpsilon || point.z > max.z - PointEpsilon;
			});
		};
		std::vector<int> component(free.size(), -1);
		std::vector<Polygon2> enclosed;
		for (size_t start = 0; start < free.size(); start++)
		{
			if (component[start] >= 0 || (seed && !ContainsPoint(free[start], *seed)))
			{
				continue;
			}
			// Flood through neighbouring pieces
			std::vector<size_t> members = { start };
			component[start] = static_cast<int>(start);
			bool open = false;
			for (size_t i = 0; i < members.size(); i++)
			{
				const Polygon2& piece = free[members[i]];
				open |= onBorder(piece);
				for (size_t other = 0; other < free.size(); other++)
				{
					if (component[other] < 0 && SharesEdge(piece, free[other]))
					{
						component[other] = static_cast<int>(start);
						members.push_back(other);
					}
				}
			}
			if (!open)
			{
				for (size_t member : members)
				{
					enclosed.push_back(free[member]);
				}
			}
			if (seed)
			{
				break;
			}
		}
		return enclosed;
	}

	// Outline around pieces that cover one area without overlapping. False when the area has holes or falls apart
	bool GetUnionOutline(const std::vector<Polygon2>& pieces, Polygon2& outline)
	{
		// Corners closer than PointEpsilon are one corner
		std::vector<Point2> vertices;
		auto weld = [&vertices](const Point2& point)
		{
			for (size_t i = 0; i < vertices.size(); i++)
			{
				if (std::abs(vertices[i].x - point.x) < PointEpsilon && std::abs(vertices[i].z - point.z) < PointEpsilon)
				{
					return static_cast<int>(i);
				}
			}
			vertices.push_back(point);
			return static_cast<int>(vertices.size() - 1);
		};
		std::vector<std::vector<int>> loops;
		for (const Polygon2& piece : pieces)
		{
			std::vector<int> loop;
			for (const Point2& point : piece)
			{
				const int index = weld(point);
				if (loop.empty() || loop.back() != index)
				{
					loop.push_back(index);
				}
			}
			while (loop.size() > 1 && loop.front() == loop.back())
			{
				loop.pop_back();
			}
			if (loop.size() >= 3)
			{
				loops.push_back(std::move(loop));
			}
		}
		// Edges split where a corner of another piece lies on them, so shared stretches match exactly
		std::map<std::pair<int, int>, int> edges;
		for (const std::vector<int>& loop : loops)
		{
			for (size_t i = 0; i < loop.size(); i++)
			{
				const int from = loop[i];
				const int to = loop[(i + 1) % loop.size()];
				const Point2& a = vertices[from];
				const Point2& b = vertices[to];
				const double length = std::hypot(b.x - a.x, b.z - a.z);
				std::vector<std::pair<double, int>> splits;
				for (size_t v = 0; v < vertices.size(); v++)
				{
					if (static_cast<int>(v) == from || static_cast<int>(v) == to)
					{
						continue;
					}
					const Point2& p = vertices[v];
					const double t = ((p.x - a.x) * (b.x - a.x) + (p.z - a.z) * (b.z - a.z)) / (length * length);
					if (t > 0.0 && t < 1.0 && std::abs(Cross2(a, b, p)) / length < PointEpsilon)
					{
						splits.emplace_back(t, static_cast<int>(v));
					}
				}
				std::sort(splits.begin(), splits.end());
				int previous = from;
				for (const auto& split : splits)
				{
					edges[{ previous, split.second }]++;
					previous = split.second;
				}
				edges[{ previous, to }]++;
			}
		}
		// Inside edges are there both ways, the outline's only one way
		std::map<int, int> next;
		size_t boundaryCount = 0;
		for (const auto& edge : edges)
		{
			if (edges.count({ edge.first.second, edge.first.first }))
			{
				continue;
			}
			if (next.count(edge.first.first))
			{
				return false; // two outlines touch at a corner
			}
			next[edge.first.first] = edge.first.second;
			boundaryCount++;
		}
		if (boundaryCount < 3)
		{
			return false;
		}
		std::vector<int> chain = { next.begin()->first };
		while (chain.size() <= boundaryCount)
		{
			auto it = next.find(chain.back());
			if (it == next.end())
			{
				return false;
			}
			if (it->second == chain.front())
			{
				break;
			}
			chain.push_back(it->second);
		}
		if (chain.size() != boundaryCount)
		{
			return false; // holes or separate areas
		}
		// Without straight corners, ear clipping can't cut at them
		outline.clear();
		for (size_t i = 0; i < chain.size(); i++)
		{
			const Point2& previous = vertices[chain[(i + chain.size() - 1) % chain.size()]];
			const Point2& current = vertices[chain[i]];
			const Point2& following = vertices[chain[(i + 1) % chain.size()]];
			if (std::abs(Cross2(previous, current, following)) / std::max(1e-9, std::hypot(following.x - previous.x, following.z - previous.z)) > PointEpsilon)
			{
				outline.push_back(current);
			}
		}
		return outline.size() >= 3 && SignedArea(outline) > 0.0;
	}

	// Convex polygons for slab prisms covering the pieces: their outline split into as few convex parts as possible,
	// or the pieces themselves when the outline has holes
	std::vector<std::vector<Math::Vector3>> ToSlabPieces(const std::vector<Polygon2>& pieces, float y)
	{
		Polygon2 outline;
		if (GetUnionOutline(pieces, outline))
		{
			return Brush::DecomposePolygon(ToPoints(outline, y));
		}
		std::vector<std::vector<Math::Vector3>> result;
		for (const Polygon2& piece : pieces)
		{
			result.push_back(ToPoints(piece, y));
		}
		return result;
	}

	// The enclosed area and the wall parts next to it, out to the outside of the walls. walls[i] is thickness[i]
	// thick. A wall reaching on past the room is covered as far as the room's corner plus its thickness, which
	// fills the corner square without spilling into the next room
	std::vector<Polygon2> CoverWalls(std::vector<Polygon2> area, const std::vector<Polygon2>& walls, const std::vector<double>& thickness)
	{
		const size_t enclosedCount = area.size();
		for (size_t wall = 0; wall < walls.size(); wall++)
		{
			for (size_t piece = 0; piece < enclosedCount; piece++)
			{
				if (!BoundsTouch2(walls[wall], area[piece], thickness[wall]))
				{
					continue;
				}
				const Polygon2 part = IntersectConvex(walls[wall], Grow(area[piece], thickness[wall]));
				if (IsSliver(part, 1e-3))
				{
					continue;
				}
				for (const Polygon2& added : SubtractAll({ part }, area))
				{
					if (!IsSliver(added))
					{
						area.push_back(added);
					}
				}
			}
		}
		return area;
	}

	// Moves point onto the candidate (at the point's height) nearest to the mouse on screen, within a few pixels.
	// The point itself wins when the mouse is nearer to it, so drawing on the grid still works next to brushes
	bool SnapOnScreen(Math::Vector3& point, const std::vector<Math::Vector3>& candidates)
	{
		const ImVec2 mouse = ImGui::GetMousePos();
		auto distance = [&mouse](const ImVec2& screen) { return std::sqrt((screen.x - mouse.x) * (screen.x - mouse.x) + (screen.y - mouse.y) * (screen.y - mouse.y)); };
		float best = 12.0f;
		ImVec2 screen;
		if (ToScreen(point, screen))
		{
			best = std::min(best, distance(screen));
		}
		bool found = false;
		Math::Vector3 result;
		for (const Math::Vector3& candidate : candidates)
		{
			const Math::Vector3 level(candidate.x, point.y, candidate.z);
			if (ToScreen(level, screen) && distance(screen) < best)
			{
				best = distance(screen);
				result = level;
				found = true;
			}
		}
		if (found)
		{
			point = result;
		}
		return found;
	}
}

void LevelBuilder::SetActive(bool active)
{
	if (m_active == active)
	{
		return;
	}
	CancelTool();
	m_active = active;
	if (!active)
	{
		BrushComponent::SetEditorHideAbove(FLT_MAX);
	}
	m_selectedFaces.clear();
	m_selectedVertices.clear();
	m_selectedEdges.clear();
	Editor::GetInstance()->SetGizmoGridSnap(active ? GetGridSize() : 0.0f);
}

float LevelBuilder::GetGridSize() const
{
	return GridSizes[std::clamp(m_gridIndex, 0, GridSizeCount - 1)];
}

float LevelBuilder::Snap(float value) const
{
	const float grid = GetGridSize();
	return std::round(value / grid) * grid;
}

Math::Vector3 LevelBuilder::SnapHorizontal(const Math::Vector3& point) const
{
	return Math::Vector3(Snap(point.x), point.y, Snap(point.z));
}

bool LevelBuilder::CanClickViewport() const
{
	return EditorUtils::IsCursorInViewport() && !Input::GetKeyHeld(InputId::Mouse2);
}

void LevelBuilder::SetTool(Tool tool)
{
	if (m_drag.Active)
	{
		return;
	}
	CancelTool();
	m_tool = tool;
}

void LevelBuilder::Update()
{
	if (!m_active)
	{
		return;
	}
	Editor::GetInstance()->SetGizmoGridSnap(GetGridSize());
	m_measure.clear();
	m_cornerSnapped = false;
	BrushComponent::SetEditorHideAbove(m_hideAbove ? m_baseHeight + HideAboveMargin : FLT_MAX);
	ValidateSelection();
	HandleShortcuts();
	Window();

	if (m_showEdges)
	{
		DrawBrushEdges();
	}
	switch (m_tool)
	{
	case Tool::Object:  UpdateObject();   break;
	case Tool::Vertex:
	case Tool::Edge:    UpdateElements(); break;
	case Tool::Face:    UpdateFace();     break;
	case Tool::Shape:   UpdateShape();    break;
	case Tool::Poly:    UpdatePoly();     break;
	case Tool::Opening: UpdateOpening();  break;
	case Tool::Cut:     UpdateCut();      break;
	default: break;
	}
}

void LevelBuilder::CancelTool()
{
	m_drawState = DrawPhase::Idle;
	m_polyPoints.clear();
	m_openingDragging = false;
	if (m_facePress.Dragging)
	{
		EndElementDrag();
	}
	m_facePress = FacePress();
}

void LevelBuilder::HandleShortcuts()
{
	// Keys are for the viewport, not for other windows or text fields, and not while flying the camera (WASD, Q, Z)
	if (ImGui::GetIO().WantTextInput || Input::GetKeyHeld(InputId::Mouse2) || !Editor::GetInstance()->IsViewportHovered())
	{
		return;
	}
	const bool control = ImGui::GetIO().KeyCtrl;
	const bool shift = ImGui::GetIO().KeyShift;

	// While the height is being set, digits, minus and the period type it in (TypeHeight)
	const bool typingHeight = m_tool == Tool::Shape && m_drawState == DrawPhase::Height;
	if (!control && !typingHeight)
	{
		const ImGuiKey toolKeys[] = { ImGuiKey_1, ImGuiKey_2, ImGuiKey_3, ImGuiKey_4, ImGuiKey_B, ImGuiKey_P, ImGuiKey_O, ImGuiKey_C };
		for (int i = 0; i < static_cast<int>(Tool::Num); i++)
		{
			if (IsKeyPressed(toolKeys[i]))
			{
				SetTool(static_cast<Tool>(i));
			}
		}
		if (m_tool == Tool::Vertex || m_tool == Tool::Edge || m_tool == Tool::Face)
		{
			if (IsKeyPressed(ImGuiKey_W)) m_elementOperation = 0;
			if (IsKeyPressed(ImGuiKey_E)) m_elementOperation = 1;
			if (IsKeyPressed(ImGuiKey_R)) m_elementOperation = 2;
		}
	}
	// Brackets are hard to reach on some layouts, plus and minus work too
	if (IsKeyPressed(ImGuiKey_LeftBracket) || (!typingHeight && (IsKeyPressed(ImGuiKey_Minus) || IsKeyPressed(ImGuiKey_KeypadSubtract))))
	{
		m_gridIndex = std::max(0, m_gridIndex - 1);
	}
	if (IsKeyPressed(ImGuiKey_RightBracket) || IsKeyPressed(ImGuiKey_Equal) || IsKeyPressed(ImGuiKey_KeypadAdd))
	{
		m_gridIndex = std::min(GridSizeCount - 1, m_gridIndex + 1);
	}
	// Tab steps through the shapes in the order of the panel
	if (m_tool == Tool::Shape && m_drawState == DrawPhase::Idle && IsKeyPressed(ImGuiKey_Tab))
	{
		const int count = static_cast<int>(std::size(ShapeOrder));
		const int current = static_cast<int>(std::find(std::begin(ShapeOrder), std::end(ShapeOrder), m_shape) - std::begin(ShapeOrder));
		m_shape = ShapeOrder[(current + (shift ? count - 1 : 1)) % count];
	}
	// The object gizmo is only shown in Object mode (it took drags meant for drawing), delete and duplicate still
	// work in the create tools
	if (m_tool == Tool::Shape || m_tool == Tool::Poly || m_tool == Tool::Opening || m_tool == Tool::Cut)
	{
		ObjectSelector* selector = Editor::GetInstance()->GetObjectSelector();
		if (IsKeyPressed(ImGuiKey_Delete) && m_polyPoints.empty() && m_drawState == DrawPhase::Idle)
		{
			selector->DeleteSelected(Editor::GetInstance());
		}
		if (control && IsKeyPressed(ImGuiKey_D))
		{
			selector->DuplicateSelected(Editor::GetInstance());
		}
	}
	if (ImGui::IsKeyPressed(ImGuiKey_PageUp))
	{
		m_baseHeight += GetGridSize();
	}
	if (ImGui::IsKeyPressed(ImGuiKey_PageDown))
	{
		m_baseHeight -= GetGridSize();
	}
	if (IsKeyPressed(ImGuiKey_H) && !control)
	{
		SetHideAbove(!m_hideAbove);
	}
	if (IsKeyPressed(ImGuiKey_T) && !control)
	{
		m_shapeSettings.Facing = (m_shapeSettings.Facing + 1) % 4;
	}
	if (IsKeyPressed(ImGuiKey_Escape))
	{
		if (m_drawState != DrawPhase::Idle || !m_polyPoints.empty() || m_openingDragging)
		{
			CancelTool();
		}
		else if (HasElementSelection())
		{
			m_selectedFaces.clear();
			m_selectedVertices.clear();
			m_selectedEdges.clear();
		}
		else if (m_tool != Tool::Object)
		{
			SetTool(Tool::Object);
		}
	}
	if (control && shift && IsKeyPressed(ImGuiKey_C))
	{
		Carve();
	}
	if (control && IsKeyPressed(ImGuiKey_H))
	{
		HollowSelection();
	}
	if (control && IsKeyPressed(ImGuiKey_G))
	{
		GroupSelection();
	}
	if (!control && IsKeyPressed(ImGuiKey_F))
	{
		Editor::GetInstance()->FocusSelection();
	}
}


bool LevelBuilder::IntersectHorizontalPlane(const Math::Vector3& origin, const Math::Vector3& direction, float height, Math::Vector3& point) const
{
	if (std::abs(direction.y) < 1e-5f)
	{
		return false;
	}
	const float t = (height - origin.y) / direction.y;
	if (t < 0.0f || t > 5000.0f)
	{
		return false;
	}
	point = origin + direction * t;
	point.y = height;
	return true;
}

bool LevelBuilder::RaycastBrushes(const Math::Vector3& origin, const Math::Vector3& direction, BrushHit& hit) const
{
	hit.Distance = FLT_MAX;
	hit.Object = nullptr;
	for (const auto& object : ObjectManager::GetInstance()->GetGameObjects())
	{
		if (!object->IsActive() || object->GetName().rfind("__", 0) == 0)
		{
			continue;
		}
		auto brush = object->GetComponentOfType<BrushComponent>();
		float distance = 0.0f;
		int solid = -1, face = -1;
		if (brush && !brush->IsHiddenInEditor() && brush->Raycast(origin, direction, distance, solid, face) && distance < hit.Distance)
		{
			hit.Object = object.get();
			hit.Brush = brush.get();
			hit.Solid = solid;
			hit.Face = face;
			hit.Distance = distance;
		}
	}
	if (!hit.Object)
	{
		return false;
	}
	hit.Position = origin + direction * hit.Distance;
	hit.Normal = hit.Brush->GetWorldSolid(hit.Solid).Faces[hit.Face].Normal;
	return true;
}

bool LevelBuilder::GetCursorPlacement(const Math::Vector3& origin, const Math::Vector3& direction, Math::Vector3& point) const
{
	if (m_buildOnSurfaces)
	{
		// Building on top of a brush stacks on it (a second floor starts on the first floor's ceiling),
		// meshes and terrain are built on where the cursor hits them
		BrushHit brushHit;
		const bool hitBrush = RaycastBrushes(origin, direction, brushHit);
		float sceneDistance = 0.0f;
		GameObject* sceneObject = nullptr;
		const bool hitScene = Editor::GetInstance()->RaycastScene(origin, direction, sceneDistance, sceneObject) && !sceneObject->GetComponentOfType<BrushComponent>();
		if (hitBrush && (!hitScene || brushHit.Distance <= sceneDistance))
		{
			if (brushHit.Normal.y > 0.7f)
			{
				const float height = std::abs(brushHit.Normal.y) > 0.999f ? brushHit.Position.y : Snap(brushHit.Position.y);
				Math::Vector3 onTop;
				if (IntersectHorizontalPlane(origin, direction, height, onTop))
				{
					point = SnapHorizontal(onTop);
					return true;
				}
			}
			else if (brushHit.Normal.y > -0.7f)
			{
				// The side of a wall (or the edge of a floor): build on what is under that spot, not at the base
				// height, which put walls aimed at a floor's edge on the ground
				const Math::Vector3 inFront = brushHit.Position + brushHit.Normal * 0.05f;
				BrushHit below;
				const bool hasBelow = RaycastBrushes(inFront, Math::Vector3(0.0f, -1.0f, 0.0f), below) && below.Normal.y > 0.7f;
				point = SnapHorizontal(Math::Vector3(inFront.x, hasBelow ? below.Position.y : m_baseHeight, inFront.z));
				return true;
			}
		}
		else if (hitScene)
		{
			point = SnapHorizontal(origin + direction * sceneDistance);
			return true;
		}
	}
	Math::Vector3 onPlane;
	if (IntersectHorizontalPlane(origin, direction, m_baseHeight, onPlane))
	{
		point = SnapHorizontal(onPlane);
		return true;
	}
	return false;
}

void LevelBuilder::UpdateObject()
{
	Math::Vector3 origin, direction;
	const bool hasRay = EditorUtils::CursorToWorldDirection(origin, direction);
	m_cursorValid = hasRay && GetCursorPlacement(origin, direction, m_cursorPoint);
	if (m_cursorValid)
	{
		DrawWorkGrid(m_cursorPoint);
	}
	// The brush under the cursor is outlined, so it is clear what a click selects
	BrushHit hit;
	if (hasRay && EditorUtils::IsCursorInViewport() && RaycastBrushes(origin, direction, hit) && !Editor::GetInstance()->GetObjectSelector()->IsGameObjectSelected(hit.Object))
	{
		for (size_t solid = 0; solid < hit.Brush->GetSolids().size(); solid++)
		{
			BrushComponent::DrawEdges(hit.Brush->GetWorldPolygons(solid), HoverColor, 2.0f);
		}
	}
	if (Input::GetKeyPressed(InputId::Mouse1) && CanClickViewport())
	{
		ClickSelect();
	}
}

void LevelBuilder::ClickSelect()
{
	ObjectSelector* selector = Editor::GetInstance()->GetObjectSelector();
	if (GameObject* iconObject = Editor::GetInstance()->PickViewportIcon(ImGui::GetMousePos()))
	{
		selector->AddSelectedGameObject(iconObject);
		return;
	}
	Math::Vector3 origin, direction;
	BrushHit hit;
	if (EditorUtils::CursorToWorldDirection(origin, direction) && RaycastBrushes(origin, direction, hit))
	{
		// Brushes are picked one by one, also inside groups
		selector->AddSelectedGameObject(hit.Object);
		return;
	}
	// Everything else is selected as usual
	selector->HandleRaycastSelection(false);
}

void LevelBuilder::GetSlabRange(const Math::Vector3& min, const Math::Vector3& max, float startY, float& bottom, float& top) const
{
	if (m_shape == Brush::Shape::Floor)
	{
		top = startY;
		bottom = startY - m_slabThickness;
		return;
	}
	// A ceiling rests on the highest wall standing on this level under or around the footprint. Thin things (the
	// floor) and things above this level (other ceilings, the next story) are not walls. Aiming at a wall top
	// counts too: then the wall reaches up to the cursor
	float wallTop = -FLT_MAX;
	const float touch = 0.01f;
	for (const auto& object : ObjectManager::GetInstance()->GetGameObjects())
	{
		auto brush = object->GetComponentOfType<BrushComponent>();
		Math::Vector3 brushMin, brushMax;
		if (!brush || !object->IsActive() || !GetWorldBounds(brush.get(), brushMin, brushMax))
		{
			continue;
		}
		const bool overlaps = brushMin.x < max.x + touch && brushMax.x > min.x - touch && brushMin.z < max.z + touch && brushMax.z > min.z - touch;
		// Stairs reaching up to the next story are not walls, the ceiling floated on them with a gap all around
		if (overlaps && brushMax.y - brushMin.y > 0.5f && brushMax.y > startY - touch && brushMin.y < startY + 0.5f && HasLevelTop(brush.get()))
		{
			wallTop = std::max(wallTop, brushMax.y);
		}
	}
	bottom = wallTop > -FLT_MAX ? wallTop : startY + m_wallHeight;
	top = bottom + m_slabThickness;
}

bool LevelBuilder::HasLevelTop(BrushComponent* brush) const
{
	// Most pieces of a wall end at the same height, even with doors and windows cut into it. Stairs are columns of
	// rising heights: each step is thin and the top ones are tall, but they are not walls
	float top = -FLT_MAX;
	std::vector<float> tops;
	for (size_t solid = 0; solid < brush->GetSolids().size(); solid++)
	{
		Math::Vector3 min, max;
		if (Brush::GetBounds(brush->GetWorldSolid(solid), min, max))
		{
			tops.push_back(max.y);
			top = std::max(top, max.y);
		}
	}
	const size_t level = std::count_if(tops.begin(), tops.end(), [top](float value) { return value > top - 0.02f; });
	return level * 2 >= tops.size();
}

bool LevelBuilder::CastToWall(const Math::Vector3& from, int direction, float floorY, float& outside) const
{
	// Along +X, -X, +Z, -Z. A wall is thin along the ray and reaches well above the floor, stairs and furniture are
	// looked past. Two heights: low for short walls, high to pass over doorways instead of through them into the
	// next room. The nearer wall wins
	const Math::Vector3 directions[4] = { Math::Vector3(1, 0, 0), Math::Vector3(-1, 0, 0), Math::Vector3(0, 0, 1), Math::Vector3(0, 0, -1) };
	bool found = false;
	float nearest = FLT_MAX;
	for (const float height : { 0.3f, 2.4f })
	{
		Math::Vector3 start(from.x, floorY + height, from.z);
		for (int attempt = 0; attempt < 32; attempt++)
		{
			BrushHit hit;
			Math::Vector3 solidMin, solidMax;
			if (!RaycastBrushes(start, directions[direction], hit) || (hit.Position - from).Length() > 60.0f || !Brush::GetBounds(hit.Brush->GetWorldSolid(hit.Solid), solidMin, solidMax))
			{
				break;
			}
			const float depth = direction < 2 ? solidMax.x - solidMin.x : solidMax.z - solidMin.z;
			if (depth <= 1.0f && solidMax.y >= floorY + 1.5f && HasLevelTop(hit.Brush))
			{
				const float distance = Horizontal(hit.Position - from).Length();
				if (distance < nearest)
				{
					nearest = distance;
					// The far side of the wall, so the slab covers the walls too
					outside = direction == 0 ? solidMax.x : direction == 1 ? solidMin.x : direction == 2 ? solidMax.z : solidMin.z;
					found = true;
				}
				break;
			}
			// On past the far side of what was hit
			switch (direction)
			{
			case 0:  start.x = solidMax.x + 0.01f; break;
			case 1:  start.x = solidMin.x - 0.01f; break;
			case 2:  start.z = solidMax.z + 0.01f; break;
			default: start.z = solidMin.z - 0.01f; break;
			}
		}
	}
	return found;
}

bool LevelBuilder::FindRoomRect(const Math::Vector3& point, Math::Vector3& min, Math::Vector3& max) const
{
	// The walls to both sides along one axis give the room's width there. The other axis is then narrowed to what is
	// enclosed over that whole width, so an L-shaped room gives one wing instead of its bounding box (which covered
	// the empty corner outside). Both orders are tried, the bigger rectangle wins
	bool found = false;
	float bestArea = 0.0f;
	for (int firstAxis = 0; firstAxis < 2; firstAxis++)
	{
		const int along = firstAxis == 0 ? 0 : 2;	// direction index of the first axis (+X or +Z)
		const int across = firstAxis == 0 ? 2 : 0;
		float firstLow = 0.0f, firstHigh = 0.0f;
		if (!CastToWall(point, along, point.y, firstHigh) || !CastToWall(point, along + 1, point.y, firstLow))
		{
			continue;
		}
		float secondLow = -FLT_MAX, secondHigh = FLT_MAX;
		bool anySample = false;
		const float inset = std::min(1.05f, (firstHigh - firstLow) * 0.25f);
		for (int sample = 0; sample <= 4; sample++)
		{
			const float t = firstLow + inset + (firstHigh - firstLow - 2.0f * inset) * (static_cast<float>(sample) / 4.0f);
			const Math::Vector3 from = firstAxis == 0 ? Math::Vector3(t, point.y, point.z) : Math::Vector3(point.x, point.y, t);
			float low = 0.0f, high = 0.0f;
			// A sample in a doorway or past the room's end finds no wall on one side, it doesn't narrow anything
			if (CastToWall(from, across, point.y, high) && CastToWall(from, across + 1, point.y, low))
			{
				secondLow = std::max(secondLow, low);
				secondHigh = std::min(secondHigh, high);
				anySample = true;
			}
		}
		if (!anySample || secondHigh - secondLow < 0.1f)
		{
			continue;
		}
		const float area = (firstHigh - firstLow) * (secondHigh - secondLow);
		if (area > bestArea)
		{
			bestArea = area;
			found = true;
			if (firstAxis == 0)
			{
				min = Math::Vector3(firstLow, point.y, secondLow);
				max = Math::Vector3(firstHigh, point.y, secondHigh);
			}
			else
			{
				min = Math::Vector3(secondLow, point.y, firstLow);
				max = Math::Vector3(secondHigh, point.y, firstHigh);
			}
		}
	}
	return found && max.x - min.x > 0.1f && max.z - min.z > 0.1f;
}

bool LevelBuilder::FindRoomOutline(const Math::Vector3& point, std::vector<Math::Vector3>& outline) const
{
	// The solids that can be walls of this room, in world space once instead of for every ray
	struct Candidate
	{
		Brush::Solid Solid;
		float Top = 0.0f;
		bool LevelTop = false;
	};
	std::vector<Candidate> candidates;
	const float reach = 60.0f;
	for (const auto& object : ObjectManager::GetInstance()->GetGameObjects())
	{
		auto brush = object->GetComponentOfType<BrushComponent>();
		Math::Vector3 min, max;
		if (!brush || !object->IsActive() || brush->IsHiddenInEditor() || object->GetName().rfind("__", 0) == 0 || !GetWorldBounds(brush.get(), min, max) ||
			min.x > point.x + reach || max.x < point.x - reach || min.z > point.z + reach || max.z < point.z - reach || max.y < point.y + 1.5f)
		{
			continue;
		}
		const bool levelTop = HasLevelTop(brush.get());
		for (size_t solid = 0; solid < brush->GetSolids().size(); solid++)
		{
			Candidate candidate;
			candidate.Solid = brush->GetWorldSolid(solid);
			Math::Vector3 solidMin, solidMax;
			if (Brush::GetBounds(candidate.Solid, solidMin, solidMax))
			{
				candidate.Top = solidMax.y;
				candidate.LevelTop = levelTop;
				candidates.push_back(std::move(candidate));
			}
		}
	}

	// Like CastToWall in any direction: the nearest thin, tall wall at the two heights. Its thickness is measured
	// across its face, so a wall hit at a slant is still thin. The far face of the wall becomes a line of the
	// outline when it is parallel to the inside face, a ray that leaves through the end of a wall piece (a mitered
	// joint) gives no line
	struct Sample
	{
		Math::Vector3 Point;
		Math::Vector3 Normal;
		float Distance = 0.0f;
	};
	constexpr int RayCount = 144;
	std::vector<Sample> samples;
	int hits = 0;
	bool angled = false;
	for (int ray = 0; ray < RayCount; ray++)
	{
		const float angle = 6.28318531f * ray / RayCount;
		const Math::Vector3 direction(std::cos(angle), 0.0f, std::sin(angle));
		float nearest = FLT_MAX;
		bool found = false;
		Sample sample;
		bool hasLine = false;
		for (const float height : { 0.3f, 2.4f })
		{
			const Math::Vector3 origin(point.x, point.y + height, point.z);
			float travelled = 0.0f;
			for (int attempt = 0; attempt < 32 && travelled < reach; attempt++)
			{
				const Candidate* best = nullptr;
				float bestEnter = FLT_MAX, bestExit = 0.0f;
				int bestEnterFace = -1, bestExitFace = -1;
				for (const Candidate& candidate : candidates)
				{
					float enter, exit;
					int enterFace, exitFace;
					if (RayThroughSolid(candidate.Solid, origin + direction * travelled, direction, enter, enterFace, exit, exitFace) && enter < bestEnter)
					{
						best = &candidate;
						bestEnter = enter;
						bestExit = exit;
						bestEnterFace = enterFace;
						bestExitFace = exitFace;
					}
				}
				if (!best || travelled + bestEnter > reach)
				{
					break;
				}
				const Brush::Face& inside = best->Solid.Faces[bestEnterFace];
				const Brush::Face& outside = best->Solid.Faces[bestExitFace];
				const float thickness = (bestExit - bestEnter) * std::abs(direction.Dot(inside.Normal));
				if (thickness <= 1.0f && best->Top >= point.y + 1.5f && best->LevelTop)
				{
					if (travelled + bestEnter < nearest)
					{
						nearest = travelled + bestEnter;
						found = true;
						sample.Point = point + direction * (travelled + bestExit);
						sample.Normal = outside.Normal;
						sample.Distance = outside.Distance;
						hasLine = outside.Normal.Dot(inside.Normal) < -0.999f && std::abs(outside.Normal.y) < 0.01f;
						angled |= std::abs(inside.Normal.x) < 0.999f && std::abs(inside.Normal.z) < 0.999f && std::abs(inside.Normal.y) < 0.5f;
					}
					break;
				}
				travelled += bestExit + 0.01f;
			}
		}
		hits += found ? 1 : 0;
		if (found && hasLine)
		{
			samples.push_back(sample);
		}
	}
	// Boxy rooms keep the rectangle (an L-shaped room gives one wing), and a room open on one side has no outline
	if (!angled || hits < RayCount * 3 / 4 || samples.size() < 3)
	{
		return false;
	}

	// Rays in a row on the same wall face make one line. Neighbouring lines meet at the corners between their rays,
	// so the outline has exact corners and reaches the outside of every wall piece
	auto sameLine = [](const Sample& a, const Sample& b) { return a.Normal.Dot(b.Normal) > 0.9999f && std::abs(a.Distance - b.Distance) < 1e-3f; };
	size_t first = 0;
	while (first < samples.size() && sameLine(samples[first], samples[(first + samples.size() - 1) % samples.size()]))
	{
		first++;
	}
	if (first == samples.size())
	{
		return false;
	}
	std::rotate(samples.begin(), samples.begin() + first, samples.end());
	std::vector<std::pair<size_t, size_t>> lines;
	for (size_t i = 0; i < samples.size();)
	{
		size_t last = i;
		while (last + 1 < samples.size() && sameLine(samples[last + 1], samples[i]))
		{
			last++;
		}
		lines.emplace_back(i, last);
		i = last + 1;
	}
	std::vector<Math::Vector3> points;
	for (size_t line = 0; line < lines.size(); line++)
	{
		const Sample& end = samples[lines[line].second];
		const Sample& start = samples[lines[(line + 1) % lines.size()].first];
		const float determinant = end.Normal.x * start.Normal.z - end.Normal.z * start.Normal.x;
		bool corner = false;
		if (std::abs(determinant) > 0.02f)
		{
			const Math::Vector3 meet((end.Distance * start.Normal.z - start.Distance * end.Normal.z) / determinant, point.y,
				(end.Normal.x * start.Distance - start.Normal.x * end.Distance) / determinant);
			// Only between the two rays and near them: the lines around a missed short wall piece can meet far outside
			const float gap = Horizontal(start.Point - end.Point).Length();
			corner = Cross2D(end.Point - point, meet - point) >= -1e-4f && Cross2D(meet - point, start.Point - point) >= -1e-4f &&
				Horizontal(meet - end.Point).Length() < gap * 2.0f + 0.5f && Horizontal(meet - start.Point).Length() < gap * 2.0f + 0.5f;
			if (corner)
			{
				points.push_back(meet);
			}
		}
		if (!corner)
		{
			points.push_back(Math::Vector3(end.Point.x, point.y, end.Point.z));
			points.push_back(Math::Vector3(start.Point.x, point.y, start.Point.z));
		}
	}
	// Without repeated and straight corners, ear clipping can't cut at a straight corner
	outline.clear();
	for (size_t i = 0; i < points.size(); i++)
	{
		const Math::Vector3& previous = outline.empty() ? points.back() : outline.back();
		const Math::Vector3& next = points[(i + 1) % points.size()];
		if (Horizontal(points[i] - previous).Length() < 1e-3f || std::abs(Cross2D(points[i] - previous, next - points[i])) < 1e-4f * Horizontal(next - previous).Length())
		{
			continue;
		}
		outline.push_back(points[i]);
	}
	if (outline.size() > 1 && Horizontal(outline.back() - outline.front()).Length() < 1e-3f)
	{
		outline.pop_back();
	}
	// Seen from the point the corners go around once, otherwise the outline crosses itself
	if (outline.size() < 3)
	{
		return false;
	}
	for (size_t i = 0; i < outline.size(); i++)
	{
		if (Cross2D(outline[i] - point, outline[(i + 1) % outline.size()] - point) <= 0.0f)
		{
			return false;
		}
	}
	return true;
}

bool LevelBuilder::FindRoomArea(const Math::Vector3& point, std::vector<std::vector<Math::Vector3>>& pieces) const
{
	// Wall solids like CastToWall's: thin, reaching well above the floor, of a brush with a level top. Only up to
	// door height, the walls of the next story stand on this room's ceiling. Lintels over doors close the doorways
	const float reach = 60.0f;
	std::vector<Polygon2> walls;
	std::vector<double> thickness;
	Point2 min = { DBL_MAX, DBL_MAX }, max = { -DBL_MAX, -DBL_MAX };
	for (const auto& object : ObjectManager::GetInstance()->GetGameObjects())
	{
		auto brush = object->GetComponentOfType<BrushComponent>();
		Math::Vector3 brushMin, brushMax;
		if (!brush || !object->IsActive() || brush->IsHiddenInEditor() || object->GetName().rfind("__", 0) == 0 || !GetWorldBounds(brush.get(), brushMin, brushMax) ||
			brushMin.x > point.x + reach || brushMax.x < point.x - reach || brushMin.z > point.z + reach || brushMax.z < point.z - reach || brushMax.y < point.y + 1.5f ||
			!HasLevelTop(brush.get()))
		{
			continue;
		}
		for (size_t solid = 0; solid < brush->GetSolids().size(); solid++)
		{
			const Brush::Solid world = brush->GetWorldSolid(solid);
			Math::Vector3 solidMin, solidMax;
			if (!Brush::GetBounds(world, solidMin, solidMax) || solidMax.y < point.y + 1.5f || solidMin.y > point.y + 2.4f)
			{
				continue;
			}
			Polygon2 footprint = GetFootprint(world);
			const double width = GetMinimumWidth(footprint);
			if (footprint.size() < 3 || width > 1.0 || width < 1e-3)
			{
				continue;
			}
			Point2 footprintMin, footprintMax;
			GetBounds2(footprint, footprintMin, footprintMax);
			min = { std::min(min.x, footprintMin.x), std::min(min.z, footprintMin.z) };
			max = { std::max(max.x, footprintMax.x), std::max(max.z, footprintMax.z) };
			walls.push_back(std::move(footprint));
			thickness.push_back(width);
		}
	}
	const Point2 seed = { point.x, point.z };
	if (walls.size() < 3 || seed.x <= min.x || seed.x >= max.x || seed.z <= min.z || seed.z >= max.z)
	{
		return false;
	}
	const std::vector<Polygon2> enclosed = FindEnclosedPieces(walls, { min.x - 0.5, min.z - 0.5 }, { max.x + 0.5, max.z + 0.5 }, &seed);
	if (enclosed.empty())
	{
		return false;
	}
	pieces = ToSlabPieces(CoverWalls(enclosed, walls, thickness), point.y);
	return !pieces.empty();
}

bool LevelBuilder::FindRoom(const Math::Vector3& point, std::vector<std::vector<Math::Vector3>>& pieces)
{
	// Only again when the point moves, or now and then because the walls can change
	const int frame = ImGui::GetFrameCount();
	if ((point - m_roomCachePoint).LengthSquared() < 1e-6f && frame - m_roomCacheFrame < 30)
	{
		pieces = m_roomCachePieces;
		return m_roomCacheFound;
	}
	// The exact area first. The ray based outlines are for rooms open on a side, where nothing is enclosed
	bool found = FindRoomArea(point, pieces);
	std::vector<Math::Vector3> outline;
	Math::Vector3 min, max;
	if (!found && FindRoomOutline(point, outline))
	{
		pieces = Brush::DecomposePolygon(outline);
		found = true;
	}
	if (!found && FindRoomRect(point, min, max))
	{
		pieces = { { Math::Vector3(min.x, point.y, min.z), Math::Vector3(max.x, point.y, min.z), Math::Vector3(max.x, point.y, max.z), Math::Vector3(min.x, point.y, max.z) } };
		found = true;
	}
	m_roomCachePoint = point;
	m_roomCacheFrame = frame;
	m_roomCacheFound = found;
	m_roomCachePieces = found ? pieces : std::vector<std::vector<Math::Vector3>>();
	return found;
}

bool LevelBuilder::GetRoomProbe(const Math::Vector3& origin, const Math::Vector3& direction, Math::Vector3& probe) const
{
	auto floorBelow = [this](const Math::Vector3& point)
	{
		BrushHit below;
		const bool hit = RaycastBrushes(point, Math::Vector3(0.0f, -1.0f, 0.0f), below) && below.Normal.y > 0.7f;
		return Math::Vector3(point.x, hit ? below.Position.y : m_baseHeight, point.z);
	};
	BrushHit hit;
	if (!RaycastBrushes(origin, direction, hit))
	{
		// No floor brush yet: the ground or the build height under the cursor. Looking up at the sky from inside
		// a room without a ceiling: under the camera
		Math::Vector3 onGround;
		probe = GetCursorPlacement(origin, direction, onGround) ? onGround : floorBelow(origin);
		return true;
	}
	if (hit.Normal.y > 0.7f)
	{
		probe = hit.Position;
		return true;
	}
	// A wall seen from inside, or a ceiling from below: the room is in front of it
	probe = floorBelow(hit.Position + hit.Normal * 0.3f);
	return true;
}

std::vector<Brush::Solid> LevelBuilder::BuildSlabSolids(const std::vector<std::vector<Math::Vector3>>& pieces, float startY) const
{
	Math::Vector3 min(FLT_MAX, startY, FLT_MAX), max(-FLT_MAX, startY, -FLT_MAX);
	for (const auto& piece : pieces)
	{
		for (const Math::Vector3& point : piece)
		{
			min = Math::Vector3(std::min(min.x, point.x), startY, std::min(min.z, point.z));
			max = Math::Vector3(std::max(max.x, point.x), startY, std::max(max.z, point.z));
		}
	}
	if (pieces.empty() || max.x - min.x < 1e-4f || max.z - min.z < 1e-4f)
	{
		return {};
	}
	float bottom = 0.0f, top = 0.0f;
	GetSlabRange(min, max, startY, bottom, top);
	std::vector<Brush::Solid> solids;
	for (const auto& piece : pieces)
	{
		Brush::Solid solid = Brush::CreatePrism(piece, bottom, top, GetNewSurface());
		if (Brush::Clean(solid))
		{
			solids.push_back(std::move(solid));
		}
	}
	return solids;
}

void LevelBuilder::CreateSlab(const std::vector<std::vector<Math::Vector3>>& pieces, float startY)
{
	std::vector<Brush::Solid> solids = BuildSlabSolids(pieces, startY);
	// Parts of the room that already have a floor or ceiling (the other wing of an L-shaped room) are cut out, two
	// overlapping slabs z-fight
	for (const auto& object : ObjectManager::GetInstance()->GetGameObjects())
	{
		auto brush = object->GetComponentOfType<BrushComponent>();
		if (!brush || !object->IsActive())
		{
			continue;
		}
		for (size_t index = 0; index < brush->GetSolids().size(); index++)
		{
			const Brush::Solid existing = brush->GetWorldSolid(index);
			Math::Vector3 existingMin, existingMax;
			// Only other slabs: thin and flat. Walls standing on a floor only touch it
			if (!Brush::GetBounds(existing, existingMin, existingMax) || existingMax.y - existingMin.y > m_slabThickness * 2.0f + 0.01f)
			{
				continue;
			}
			std::vector<Brush::Solid> remaining;
			for (const Brush::Solid& solid : solids)
			{
				std::vector<Brush::Solid> pieces;
				if (Brush::Intersects(solid, existing) && Brush::Subtract(solid, existing, pieces))
				{
					remaining.insert(remaining.end(), pieces.begin(), pieces.end());
				}
				else
				{
					remaining.push_back(solid);
				}
			}
			solids = std::move(remaining);
		}
	}
	if (!solids.empty())
	{
		if (GameObject* created = CreateBrushObject(Brush::GetShapeName(m_shape), solids))
		{
			Editor::GetInstance()->GetObjectSelector()->SetSelectedGameObject(created);
		}
	}
}

std::vector<Brush::Solid> LevelBuilder::BuildShapeSolids(float height) const
{
	if (IsSlabShape())
	{
		const Math::Vector3 footprintMin(std::min(m_drawStart.x, m_drawEnd.x), m_drawStart.y, std::min(m_drawStart.z, m_drawEnd.z));
		const Math::Vector3 footprintMax(std::max(m_drawStart.x, m_drawEnd.x), m_drawStart.y, std::max(m_drawStart.z, m_drawEnd.z));
		if (footprintMax.x - footprintMin.x < 1e-4f || footprintMax.z - footprintMin.z < 1e-4f)
		{
			return {};
		}
		float bottom = 0.0f, top = 0.0f;
		GetSlabRange(footprintMin, footprintMax, m_drawStart.y, bottom, top);
		return Brush::CreateShape(m_shape, Math::Vector3(footprintMin.x, bottom, footprintMin.z), Math::Vector3(footprintMax.x, top, footprintMax.z), m_shapeSettings, GetNewSurface());
	}
	const float baseHeight = m_drawStart.y;
	const Math::Vector3 min(std::min(m_drawStart.x, m_drawEnd.x), baseHeight + std::min(0.0f, height), std::min(m_drawStart.z, m_drawEnd.z));
	const Math::Vector3 max(std::max(m_drawStart.x, m_drawEnd.x), baseHeight + std::max(0.0f, height), std::max(m_drawStart.z, m_drawEnd.z));
	if (max.x - min.x < 1e-4f || max.y - min.y < 1e-4f || max.z - min.z < 1e-4f)
	{
		return {};
	}
	return Brush::CreateShape(m_shape, min, max, m_shapeSettings, GetNewSurface());
}

void LevelBuilder::UpdateShape()
{
	Math::Vector3 origin, direction;
	const bool hasRay = EditorUtils::CursorToWorldDirection(origin, direction);

	switch (m_drawState)
	{
	case DrawPhase::Idle:
	{
		m_cursorValid = hasRay && GetCursorPlacement(origin, direction, m_cursorPoint);
		m_roomFill = false;
		if (!m_cursorValid)
		{
			break;
		}
		m_cornerSnapped = SnapToCorner(m_cursorPoint);
		m_measure = "y " + FormatMeters(m_cursorPoint.y);
		DrawWorkGrid(m_cursorPoint);
		DrawCursor(m_cursorPoint);
		// Floors and ceilings show the room a click fills
		Math::Vector3 probe;
		if (IsSlabShape() && EditorUtils::IsCursorInViewport() && GetRoomProbe(origin, direction, probe) && FindRoom(probe, m_roomPieces))
		{
			m_roomFill = true;
			m_roomHeight = probe.y;
			DrawSolidsWire(BuildSlabSolids(m_roomPieces, m_roomHeight), Math::Vector4(PreviewColor.x, PreviewColor.y, PreviewColor.z, 0.55f));
			Math::Vector3 min(FLT_MAX, 0.0f, FLT_MAX), max(-FLT_MAX, 0.0f, -FLT_MAX);
			for (const auto& piece : m_roomPieces)
			{
				for (const Math::Vector3& point : piece)
				{
					min = Math::Vector3(std::min(min.x, point.x), 0.0f, std::min(min.z, point.z));
					max = Math::Vector3(std::max(max.x, point.x), 0.0f, std::max(max.z, point.z));
				}
			}
			m_measure = FormatMeters(max.x - min.x) + " x " + FormatMeters(max.z - min.z) + " m";
		}
		if (Input::GetKeyPressed(InputId::Mouse1) && CanClickViewport())
		{
			m_drawState = DrawPhase::Footprint;
			m_drawStart = m_cursorPoint;
			m_drawEnd = m_cursorPoint;
			m_pressPosition = ImGui::GetMousePos();
		}
		break;
	}
	case DrawPhase::Footprint:
	{
		Math::Vector3 point;
		if (hasRay && IntersectHorizontalPlane(origin, direction, m_drawStart.y, point))
		{
			m_drawEnd = SnapHorizontal(point);
			m_cornerSnapped = SnapToCorner(m_drawEnd);
		}
		DrawWorkGrid(m_drawEnd);
		DrawCursor(m_drawEnd);
		const bool hasArea = std::abs(m_drawEnd.x - m_drawStart.x) > 1e-4f && std::abs(m_drawEnd.z - m_drawStart.z) > 1e-4f;
		if (hasArea)
		{
			DrawSolidsWire(BuildShapeSolids(m_drawHeight), PreviewColor);
			m_measure = FormatMeters(std::abs(m_drawEnd.x - m_drawStart.x)) + " x " + FormatMeters(std::abs(m_drawEnd.z - m_drawStart.z)) + " m";
		}
		if (!Input::GetKeyHeld(InputId::Mouse1))
		{
			const ImVec2 mouse = ImGui::GetMousePos();
			const float moved = std::abs(mouse.x - m_pressPosition.x) + std::abs(mouse.y - m_pressPosition.y);
			if (!hasArea)
			{
				m_drawState = DrawPhase::Idle;
				if (moved < 5.0f)
				{
					// A click in a room fills it with a floor or ceiling, anything else selects
					if (IsSlabShape() && m_roomFill)
					{
						CreateSlab(m_roomPieces, m_roomHeight);
					}
					else
					{
						ClickSelect();
					}
				}
				break;
			}
			// Slabs need no height, they are done when the footprint is
			if (IsSlabShape())
			{
				m_drawState = DrawPhase::Idle;
				const float y = m_drawStart.y;
				CreateSlab({ { Math::Vector3(m_drawStart.x, y, m_drawStart.z), Math::Vector3(m_drawEnd.x, y, m_drawStart.z), Math::Vector3(m_drawEnd.x, y, m_drawEnd.z), Math::Vector3(m_drawStart.x, y, m_drawEnd.z) } }, y);
				break;
			}
			// The last height is used until the mouse moves, then the top follows the cursor
			m_drawState = DrawPhase::Height;
			m_currentHeight = m_drawHeight;
			m_heightStartMouse = mouse;
			m_heightFollowsMouse = false;
			m_typedHeight.clear();
		}
		break;
	}
	case DrawPhase::Height:
	{
		// Typing a number sets the height exactly, like in Blender or Hammer
		const ImGuiKey digits[] = { ImGuiKey_0, ImGuiKey_1, ImGuiKey_2, ImGuiKey_3, ImGuiKey_4, ImGuiKey_5, ImGuiKey_6, ImGuiKey_7, ImGuiKey_8, ImGuiKey_9 };
		const ImGuiKey keypad[] = { ImGuiKey_Keypad0, ImGuiKey_Keypad1, ImGuiKey_Keypad2, ImGuiKey_Keypad3, ImGuiKey_Keypad4, ImGuiKey_Keypad5, ImGuiKey_Keypad6, ImGuiKey_Keypad7, ImGuiKey_Keypad8, ImGuiKey_Keypad9 };
		if (!ImGui::GetIO().WantTextInput)
		{
			for (int i = 0; i < 10; i++)
			{
				if (IsKeyPressed(digits[i]) || IsKeyPressed(keypad[i]))
				{
					m_typedHeight += static_cast<char>('0' + i);
				}
			}
			if ((IsKeyPressed(ImGuiKey_Period) || IsKeyPressed(ImGuiKey_KeypadDecimal) || IsKeyPressed(ImGuiKey_Comma)) && m_typedHeight.find('.') == std::string::npos)
			{
				m_typedHeight += '.';
			}
			if ((IsKeyPressed(ImGuiKey_Minus) || IsKeyPressed(ImGuiKey_KeypadSubtract)) && m_typedHeight.empty())
			{
				m_typedHeight = "-";
			}
			if (IsKeyPressed(ImGuiKey_Backspace) && !m_typedHeight.empty())
			{
				m_typedHeight.pop_back();
			}
		}

		const ImVec2 mouse = ImGui::GetMousePos();
		if (std::abs(mouse.x - m_heightStartMouse.x) + std::abs(mouse.y - m_heightStartMouse.y) > 6.0f)
		{
			m_heightFollowsMouse = true;
		}
		if (!m_typedHeight.empty())
		{
			m_currentHeight = static_cast<float>(std::atof(m_typedHeight.c_str()));
		}
		else if (m_heightFollowsMouse)
		{
			// The top is where the cursor is on an upright plane through the footprint corner facing the camera
			Math::Vector3 planeNormal = Horizontal(-Render::GetCameraDirection());
			planeNormal = planeNormal.LengthSquared() > 1e-6f ? planeNormal.GetNormal() : Math::Vector3(0.0f, 0.0f, 1.0f);
			const float denominator = planeNormal.Dot(direction);
			if (hasRay && std::abs(denominator) > 1e-5f)
			{
				const float t = planeNormal.Dot(m_drawEnd - origin) / denominator;
				if (t > 0.0f)
				{
					// Shift allows going down, otherwise the mouse sliding across the ground made huge negative heights
					m_currentHeight = Snap((origin + direction * t).y - m_drawStart.y);
					if (!ImGui::GetIO().KeyShift)
					{
						m_currentHeight = std::max(m_currentHeight, GetGridSize());
					}
				}
			}
		}
		const std::vector<Brush::Solid> solids = BuildShapeSolids(m_currentHeight);
		DrawWorkGrid(m_drawEnd);
		DrawSolidsWire(solids, PreviewColor);
		m_measure = FormatMeters(std::abs(m_drawEnd.x - m_drawStart.x)) + " x " + FormatMeters(std::abs(m_drawEnd.z - m_drawStart.z)) + " x " +
			(m_typedHeight.empty() ? FormatMeters(m_currentHeight) : m_typedHeight + "_") + " m";

		const bool enter = !ImGui::GetIO().WantTextInput && (IsKeyPressed(ImGuiKey_Enter) || IsKeyPressed(ImGuiKey_KeypadEnter));
		const bool commit = (Input::GetKeyPressed(InputId::Mouse1) && EditorUtils::IsCursorInViewport()) || enter;
		if (commit && !solids.empty())
		{
			// Only an upward height is remembered for the next shape
			if (m_currentHeight > 0.0f)
			{
				m_drawHeight = m_currentHeight;
			}
			if (GameObject* created = CreateBrushObject(Brush::GetShapeName(m_shape), solids))
			{
				Editor::GetInstance()->GetObjectSelector()->SetSelectedGameObject(created);
			}
			m_drawState = DrawPhase::Idle;
		}
		break;
	}
	}
}

bool LevelBuilder::FindWallJoint(const Math::Vector3& point, float bottom, float top, WallJoint& joint) const
{
	// An end face of a wall: upright, at most 1 m wide, the point on it, with side faces to both sides. The long side
	// of a wall is no end, a wall starting on it makes a T and stays square
	joint = WallJoint();
	for (const auto& object : ObjectManager::GetInstance()->GetGameObjects())
	{
		auto brush = object->GetComponentOfType<BrushComponent>();
		if (!brush || !object->IsActive() || brush->IsHiddenInEditor() || object->GetName().rfind("__", 0) == 0 || Editor::GetInstance()->IsPrefabLocked(object.get()))
		{
			continue;
		}
		for (size_t solid = 0; solid < brush->GetSolids().size(); solid++)
		{
			const Brush::Solid world = brush->GetWorldSolid(solid);
			Math::Vector3 min, max;
			if (!Brush::GetBounds(world, min, max) || std::min(max.y, top) - std::max(min.y, bottom) < 0.5f ||
				point.x < min.x - 0.01f || point.x > max.x + 0.01f || point.z < min.z - 0.01f || point.z > max.z + 0.01f)
			{
				continue;
			}
			const std::vector<Brush::Polygon> polygons = Brush::BuildPolygons(world);
			auto planeOf = [&polygons, &world](int face, Brush::Face& result)
			{
				for (const Brush::Polygon& polygon : polygons)
				{
					if (polygon.FaceIndex == face && !polygon.Vertices.empty())
					{
						result = world.Faces[face];
						result.Normal = Horizontal(result.Normal).GetNormal();
						result.Distance = result.Normal.Dot(Horizontal(polygon.Vertices.front()));
						return true;
					}
				}
				return false;
			};
			for (const Brush::Polygon& polygon : polygons)
			{
				const Brush::Face& face = world.Faces[polygon.FaceIndex];
				if (std::abs(face.Normal.y) > 0.01f || polygon.Vertices.empty())
				{
					continue;
				}
				const Math::Vector3 normal = Horizontal(face.Normal).GetNormal();
				if (std::abs(normal.Dot(Horizontal(point - polygon.Vertices.front()))) > 2e-3f)
				{
					continue;
				}
				const Math::Vector3 side(normal.z, 0.0f, -normal.x);
				float low = FLT_MAX, high = -FLT_MAX;
				for (const Math::Vector3& vertex : polygon.Vertices)
				{
					low = std::min(low, side.Dot(vertex));
					high = std::max(high, side.Dot(vertex));
				}
				const float along = side.Dot(point);
				if (high - low > 1.0f || high - low < 0.01f || along < low - 2e-3f || along > high + 2e-3f)
				{
					continue;
				}
				// The side faces: the upright faces pointing most toward +side and -side
				int plus = -1, minus = -1;
				float plusDot = 0.7f, minusDot = -0.7f;
				for (size_t other = 0; other < world.Faces.size(); other++)
				{
					const Brush::Face& candidate = world.Faces[other];
					if (static_cast<int>(other) == polygon.FaceIndex || std::abs(candidate.Normal.y) > 0.01f)
					{
						continue;
					}
					const float dot = Horizontal(candidate.Normal).GetNormal().Dot(side);
					if (dot > plusDot)
					{
						plusDot = dot;
						plus = static_cast<int>(other);
					}
					if (dot < minusDot)
					{
						minusDot = dot;
						minus = static_cast<int>(other);
					}
				}
				if (plus < 0 || minus < 0 || !planeOf(plus, joint.PlusSide) || !planeOf(minus, joint.MinusSide))
				{
					continue;
				}
				joint.Valid = true;
				joint.Object = object->GetId();
				joint.Solid = solid;
				joint.Face = polygon.FaceIndex;
				joint.EndNormal = normal;
				return true;
			}
		}
	}
	return false;
}

std::vector<Math::Vector3> LevelBuilder::GetWallEndPoints(float y) const
{
	// Centered walls are drawn on their center line, so the middle of an end. Walls on one side of the line are
	// drawn along an edge, so its corners
	std::vector<Math::Vector3> points;
	for (const auto& object : ObjectManager::GetInstance()->GetGameObjects())
	{
		auto brush = object->GetComponentOfType<BrushComponent>();
		if (!brush || !object->IsActive() || brush->IsHiddenInEditor() || object->GetName().rfind("__", 0) == 0)
		{
			continue;
		}
		for (size_t solid = 0; solid < brush->GetSolids().size(); solid++)
		{
			const Brush::Solid world = brush->GetWorldSolid(solid);
			Math::Vector3 min, max;
			if (!Brush::GetBounds(world, min, max) || max.y - min.y < 0.5f || max.y < y + 0.5f || min.y > y + 0.5f)
			{
				continue;
			}
			for (const Brush::Polygon& polygon : Brush::BuildPolygons(world))
			{
				const Brush::Face& face = world.Faces[polygon.FaceIndex];
				if (std::abs(face.Normal.y) > 0.01f || polygon.Vertices.empty())
				{
					continue;
				}
				const Math::Vector3 normal = Horizontal(face.Normal).GetNormal();
				const Math::Vector3 side(normal.z, 0.0f, -normal.x);
				Math::Vector3 low, high;
				float lowAlong = FLT_MAX, highAlong = -FLT_MAX;
				for (const Math::Vector3& vertex : polygon.Vertices)
				{
					const float along = side.Dot(vertex);
					if (along < lowAlong)
					{
						lowAlong = along;
						low = vertex;
					}
					if (along > highAlong)
					{
						highAlong = along;
						high = vertex;
					}
				}
				if (highAlong - lowAlong > 1.0f || highAlong - lowAlong < 0.01f)
				{
					continue;
				}
				if (m_wallAlignment == 0)
				{
					points.push_back((low + high) * 0.5f);
				}
				else
				{
					points.push_back(low);
					points.push_back(high);
				}
			}
		}
	}
	return points;
}

std::vector<Brush::Solid> LevelBuilder::BuildWallSolids(const std::vector<Math::Vector3>& points, bool closed, std::vector<WallJoint>* joints) const
{
	std::vector<Brush::Solid> solids;
	const size_t count = points.size();
	if (count < 2)
	{
		return solids;
	}
	const size_t segmentCount = closed ? count : count - 1;
	float offsets[2] = { -m_wallThickness * 0.5f, m_wallThickness * 0.5f };
	if (m_wallAlignment == 1)
	{
		offsets[0] = 0.0f;
		offsets[1] = m_wallThickness;
	}
	else if (m_wallAlignment == 2)
	{
		offsets[0] = -m_wallThickness;
		offsets[1] = 0.0f;
	}

	auto direction = [&](size_t segment)
	{
		const Math::Vector3 delta = Horizontal(points[(segment + 1) % count] - points[segment]);
		return delta.LengthSquared() > 1e-10f ? delta.GetNormal() : Math::Vector3(1.0f, 0.0f, 0.0f);
	};
	auto side = [&](size_t segment)
	{
		const Math::Vector3 d = direction(segment);
		return Math::Vector3(d.z, 0.0f, -d.x);
	};
	const float bottom = points.front().y;
	const float top = bottom + m_wallHeight;
	// Open ends that meet the end of an existing wall: the start and the end of the points
	WallJoint ends[2];
	if (!closed)
	{
		FindWallJoint(points.front(), std::min(bottom, top), std::max(bottom, top), ends[0]);
		FindWallJoint(points.back(), std::min(bottom, top), std::max(bottom, top), ends[1]);
	}
	// Corner of a wall at a point, mitered with the neighbouring wall so corners close without gaps
	auto corner = [&](size_t point, size_t segment, int sideIndex, bool mitered)
	{
		const float offset = offsets[sideIndex];
		const Math::Vector3 square = Horizontal(points[point]) + side(segment) * offset;
		const bool hasPrevious = closed || point > 0;
		const bool hasNext = closed || point + 1 < count;
		if (mitered && (!hasPrevious || !hasNext))
		{
			// Along an existing wall's side face: the walls run on in the order of the points, so before the first point
			// the existing wall runs into the corner and its +side face is on the +side of this one, after the last point
			// it runs out of the corner and the sides swap
			const bool atStart = !hasPrevious;
			const WallJoint& joint = atStart ? ends[0] : ends[1];
			if (!joint.Valid)
			{
				return square;
			}
			const Brush::Face& face = (sideIndex == 1) == atStart ? joint.PlusSide : joint.MinusSide;
			const float denominator = face.Normal.Dot(direction(segment));
			if (std::abs(denominator) < 0.02f)
			{
				return square;
			}
			const float t = (face.Distance - face.Normal.Dot(square)) / denominator;
			const Math::Vector3 result = square + direction(segment) * t;
			return (result - Horizontal(points[point])).Length() > 4.0f * std::max(m_wallThickness, std::abs(offset)) ? square : result;
		}
		if (!mitered || !hasPrevious || !hasNext)
		{
			return square;
		}
		const size_t previous = (point + segmentCount - 1) % segmentCount;
		const size_t next = point % segmentCount;
		Math::Vector3 result;
		const Math::Vector3 base = Horizontal(points[point]);
		if (!IntersectLines(base + side(previous) * offset, direction(previous), base + side(next) * offset, direction(next), result) ||
			(result - base).Length() > 4.0f * std::max(m_wallThickness, std::abs(offset)))
		{
			return square;
		}
		return result;
	};

	for (size_t segment = 0; segment < segmentCount; segment++)
	{
		const size_t start = segment;
		const size_t end = (segment + 1) % count;
		if (Horizontal(points[end] - points[start]).LengthSquared() < 1e-8f)
		{
			continue;
		}
		std::vector<Math::Vector3> footprint;
		bool mitered = true;
		for (; ; mitered = false)
		{
			footprint = {
				corner(start, segment, 0, mitered),
				corner(end, segment, 0, mitered),
				corner(end, segment, 1, mitered),
				corner(start, segment, 1, mitered),
			};
			// Very short walls at sharp corners can fold over, they get square ends
			if (IsConvex(footprint) || !mitered)
			{
				break;
			}
		}
		// The existing walls' ends are cut along the same line as this wall's, so the corner is closed and smooth
		if (joints && mitered)
		{
			for (int end = 0; end < 2; end++)
			{
				const bool isEnd = end == 0 ? !closed && segment == 0 : !closed && segment + 1 == segmentCount;
				WallJoint joint = ends[end];
				if (!isEnd || !joint.Valid)
				{
					continue;
				}
				const Math::Vector3 a = end == 0 ? footprint[0] : footprint[1];
				const Math::Vector3 b = end == 0 ? footprint[3] : footprint[2];
				const Math::Vector3 along = Horizontal(b - a);
				if (along.LengthSquared() < 1e-8f)
				{
					continue;
				}
				Math::Vector3 normal = Math::Vector3(along.z, 0.0f, -along.x).GetNormal();
				normal = normal.Dot(joint.EndNormal) < 0.0f ? -normal : normal;
				if (normal.Dot(joint.EndNormal) < 0.1f)
				{
					continue;
				}
				joint.HasMiter = true;
				joint.MiterNormal = normal;
				joint.MiterDistance = normal.Dot(a);
				joints->push_back(joint);
			}
		}
		Brush::Solid solid = Brush::CreatePrism(footprint, std::min(bottom, top), std::max(bottom, top), GetNewSurface());
		if (Brush::Clean(solid))
		{
			solids.push_back(std::move(solid));
		}
	}
	return solids;
}

std::vector<Brush::Solid> LevelBuilder::BuildPolyShapeSolids(const std::vector<Math::Vector3>& points) const
{
	std::vector<Brush::Solid> solids;
	if (points.size() < 3)
	{
		return solids;
	}
	const float bottom = points.front().y + std::min(0.0f, m_polyShapeHeight);
	const float top = points.front().y + std::max(0.0f, m_polyShapeHeight);
	// Concave outlines become several convex brushes, the world space textures run on across them
	for (const auto& piece : Brush::DecomposePolygon(points))
	{
		Brush::Solid solid = Brush::CreatePrism(piece, bottom, top, GetNewSurface());
		if (Brush::Clean(solid))
		{
			solids.push_back(std::move(solid));
		}
	}
	return solids;
}

void LevelBuilder::FinishPoly(bool closed)
{
	std::vector<WallJoint> joints;
	const std::vector<Brush::Solid> solids = m_polyWalls ? BuildWallSolids(m_polyPoints, closed, &joints) : BuildPolyShapeSolids(m_polyPoints);
	m_polyPoints.clear();
	if (solids.empty())
	{
		return;
	}
	const char* name = m_polyWalls ? (closed ? "Room Walls" : "Walls") : "Poly Shape";
	GameObject* created = CreateBrushObject(name, solids, false);
	if (!created)
	{
		return;
	}
	std::vector<std::shared_ptr<Undo>> actions = { std::make_shared<UndoCreateGameObject>(created) };
	// Existing walls the new ones join get their ends cut along the joint, in the same undo step
	std::vector<GameObject*> changed;
	for (const WallJoint& joint : joints)
	{
		GameObject* owner = nullptr;
		BrushComponent* brush = FindBrush(joint.Object, &owner);
		if (!brush || !joint.HasMiter || joint.Solid >= brush->GetSolids().size())
		{
			continue;
		}
		Brush::Solid world = brush->GetWorldSolid(joint.Solid);
		if (joint.Face < 0 || joint.Face >= static_cast<int>(world.Faces.size()))
		{
			continue;
		}
		world.Faces[joint.Face].Normal = joint.MiterNormal;
		world.Faces[joint.Face].Distance = joint.MiterDistance;
		if (Brush::GetVolume(world) < 1e-4f)
		{
			continue;
		}
		if (std::find(changed.begin(), changed.end(), owner) == changed.end())
		{
			actions.push_back(MakeBrushUndo({ owner }));
			changed.push_back(owner);
		}
		brush->SetWorldSolid(joint.Solid, world);
	}
	AddUndo(std::move(actions));
	Editor::GetInstance()->GetObjectSelector()->SetSelectedGameObject(created);
}

void LevelBuilder::UpdatePoly()
{
	Math::Vector3 origin, direction;
	const bool hasRay = EditorUtils::CursorToWorldDirection(origin, direction);
	if (m_polyPoints.empty())
	{
		m_cursorValid = hasRay && GetCursorPlacement(origin, direction, m_cursorPoint);
		if (m_cursorValid)
		{
			m_measure = "y " + FormatMeters(m_cursorPoint.y);
		}
	}
	else
	{
		// The rest of the corners are on the height of the first one
		Math::Vector3 point;
		m_cursorValid = hasRay && IntersectHorizontalPlane(origin, direction, m_polyPoints.front().y, point);
		if (m_cursorValid)
		{
			m_cursorPoint = SnapHorizontal(point);
		}
	}
	// Walls are drawn on their center line, a brush corner is on a wall's outside, snapping there put new walls off
	// the old ones by half a thickness. They snap to the ends of other walls instead, and are joined to them
	if (m_cursorValid && !m_polyWalls)
	{
		m_cornerSnapped = SnapToCorner(m_cursorPoint);
	}
	else if (m_cursorValid)
	{
		m_cornerSnapped = m_snapToCorners && SnapOnScreen(m_cursorPoint, GetWallEndPoints(m_cursorPoint.y));
	}

	if (!m_polyPoints.empty())
	{
		std::vector<Math::Vector3> preview = m_polyPoints;
		if (m_cursorValid)
		{
			preview.push_back(m_cursorPoint);
		}
		DrawSolidsWire(m_polyWalls ? BuildWallSolids(preview, false) : BuildPolyShapeSolids(preview), PreviewColor);
		if (m_cursorValid)
		{
			m_measure = FormatMeters(Horizontal(m_cursorPoint - m_polyPoints.back()).Length()) + " m";
		}
		for (size_t i = 0; i + 1 < preview.size(); i++)
		{
			Render::DrawLineOnTop(preview[i], preview[i + 1], SelectedColor);
		}
		if (!m_polyWalls && preview.size() >= 3)
		{
			Render::DrawLineOnTop(preview.back(), preview.front(), Math::Vector4(SelectedColor.x, SelectedColor.y, SelectedColor.z, 0.4f));
		}
		for (const Math::Vector3& point : m_polyPoints)
		{
			DrawMarker(point, SelectedColor, 4.0f);
		}
	}
	if (m_cursorValid)
	{
		DrawWorkGrid(m_cursorPoint);
		DrawCursor(m_cursorPoint);
	}

	if (!ImGui::GetIO().WantTextInput)
	{
		if ((IsKeyPressed(ImGuiKey_Enter) || IsKeyPressed(ImGuiKey_KeypadEnter)) && m_polyPoints.size() >= (m_polyWalls ? 2u : 3u))
		{
			// A poly shape is always closed
			FinishPoly(!m_polyWalls);
			return;
		}
		if (IsKeyPressed(ImGuiKey_Backspace) && !m_polyPoints.empty())
		{
			m_polyPoints.pop_back();
		}
	}

	if (m_cursorValid && Input::GetKeyPressed(InputId::Mouse1) && CanClickViewport())
	{
		auto samePoint = [](const Math::Vector3& a, const Math::Vector3& b) { return Horizontal(a - b).LengthSquared() < 1e-6f; };
		if (m_polyPoints.size() >= 3 && samePoint(m_cursorPoint, m_polyPoints.front()))
		{
			FinishPoly(true);
		}
		else if (!m_polyPoints.empty() && samePoint(m_cursorPoint, m_polyPoints.back()))
		{
			// Second click of a double click, or clicking the last corner again
			if (m_polyPoints.size() >= (m_polyWalls ? 2u : 3u))
			{
				FinishPoly(!m_polyWalls);
			}
		}
		else
		{
			m_polyPoints.push_back(m_cursorPoint);
		}
	}
}

void LevelBuilder::UpdateCut()
{
	m_cutValid = false;
	Math::Vector3 origin, direction;
	BrushHit hit;
	if (!EditorUtils::CursorToWorldDirection(origin, direction) || !EditorUtils::IsCursorInViewport() || !RaycastBrushes(origin, direction, hit))
	{
		return;
	}

	// The cut runs across the edge of the hovered face nearest to the mouse: the plane is perpendicular to that edge
	const std::vector<Math::Vector3> polygon = GetFacePolygon(FaceRef{ hit.Object->GetId(), hit.Solid, hit.Face });
	const ImVec2 mouse = ImGui::GetMousePos();
	float bestDistance = FLT_MAX;
	Math::Vector3 edgeStart, edgeEnd;
	for (size_t i = 0; i < polygon.size(); i++)
	{
		ImVec2 a, b;
		const Math::Vector3& start = polygon[i];
		const Math::Vector3& end = polygon[(i + 1) % polygon.size()];
		if (ToScreen(start, a) && ToScreen(end, b) && (end - start).LengthSquared() > 1e-6f)
		{
			const float distance = DistanceToSegment(mouse, a, b);
			if (distance < bestDistance)
			{
				bestDistance = distance;
				edgeStart = start;
				edgeEnd = end;
			}
		}
	}
	if (bestDistance == FLT_MAX)
	{
		return;
	}
	Math::Vector3 cutDirection = (edgeEnd - edgeStart).GetNormal();
	// Same plane whichever way the edge was walked, so the cut position doesn't jump between edges
	if (cutDirection.x + cutDirection.y * 0.01f + cutDirection.z * 0.0001f < 0.0f)
	{
		cutDirection = -cutDirection;
	}

	const bool wholeObject = ImGui::GetIO().KeyShift;
	std::vector<int> solids;
	if (wholeObject)
	{
		for (size_t i = 0; i < hit.Brush->GetSolids().size(); i++)
		{
			solids.push_back(static_cast<int>(i));
		}
	}
	else
	{
		solids.push_back(hit.Solid);
	}

	// Extent of the hovered solid along the cut direction
	float low = FLT_MAX, high = -FLT_MAX;
	for (const Math::Vector3& vertex : Brush::GetVertices(hit.Brush->GetWorldSolid(hit.Solid)))
	{
		low = std::min(low, vertex.Dot(cutDirection));
		high = std::max(high, vertex.Dot(cutDirection));
	}
	std::vector<float> distances;
	if (m_cutCount > 1)
	{
		for (int i = 1; i <= m_cutCount; i++)
		{
			distances.push_back(low + (high - low) * static_cast<float>(i) / static_cast<float>(m_cutCount + 1));
		}
	}
	else
	{
		// On the grid: world grid lines for axis aligned walls, grid steps from the edge's end for turned ones
		const bool axisAligned = std::max({ std::abs(cutDirection.x), std::abs(cutDirection.y), std::abs(cutDirection.z) }) > 0.999f;
		const float along = hit.Position.Dot(cutDirection);
		distances.push_back(axisAligned ? Snap(along) : low + Snap(along - low));
	}
	distances.erase(std::remove_if(distances.begin(), distances.end(), [low, high](float d) { return d <= low + 1e-3f || d >= high - 1e-3f; }), distances.end());
	if (distances.empty())
	{
		m_measure = "At the end of the brush";
		return;
	}

	// The loop: where the cut planes cross the faces of the solids
	for (int solid : solids)
	{
		for (const Brush::Polygon& face : hit.Brush->GetWorldPolygons(solid))
		{
			for (float distance : distances)
			{
				std::vector<Math::Vector3> crossings;
				for (size_t i = 0; i < face.Vertices.size(); i++)
				{
					const Math::Vector3& a = face.Vertices[i];
					const Math::Vector3& b = face.Vertices[(i + 1) % face.Vertices.size()];
					const float da = a.Dot(cutDirection) - distance;
					const float db = b.Dot(cutDirection) - distance;
					if ((da < 0.0f) != (db < 0.0f))
					{
						crossings.push_back(a + (b - a) * (da / (da - db)));
					}
				}
				if (crossings.size() == 2)
				{
					BrushComponent::DrawEdge(crossings[0], crossings[1], Math::Vector4(1.0f, 0.75f, 0.1f, 1.0f), 2.5f, 0.35f);
				}
			}
		}
	}
	// The edge the cut is measured along
	BrushComponent::DrawEdge(edgeStart, edgeEnd, HoverColor, 2.0f);
	if (distances.size() == 1)
	{
		m_measure = FormatMeters(distances.front() - low) + " | " + FormatMeters(high - distances.front()) + " m";
	}
	else
	{
		m_measure = std::to_string(distances.size() + 1) + " x " + FormatMeters((high - low) / static_cast<float>(distances.size() + 1)) + " m";
	}

	m_cutValid = true;
	m_cutObject = hit.Object->GetId();
	m_cutSolids = solids;
	m_cutDirection = cutDirection;
	m_cutDistances = distances;
	if (Input::GetKeyPressed(InputId::Mouse1) && CanClickViewport())
	{
		ApplyCut(hit.Object, m_cutSolids, m_cutDirection, m_cutDistances, m_cutSeparate);
	}
}

bool LevelBuilder::ApplyCut(GameObject* owner, const std::vector<int>& solids, const Math::Vector3& direction, std::vector<float> distances, bool separate)
{
	BrushComponent* brush = owner ? owner->GetComponentOfType<BrushComponent>().get() : nullptr;
	if (!brush || distances.empty())
	{
		return false;
	}
	if (Editor::GetInstance()->IsPrefabLocked(owner))
	{
		Logger::Error("{} is part of a prefab instance, edit the prefab to cut it", owner->GetName());
		return false;
	}
	std::sort(distances.begin(), distances.end());

	std::shared_ptr<Undo> brushUndo = MakeBrushUndo({ owner });
	std::vector<Brush::Solid> kept;
	std::vector<Brush::Solid> separated;
	bool cutAny = false;
	for (size_t index = 0; index < brush->GetSolids().size(); index++)
	{
		const Brush::Solid solid = brush->GetWorldSolid(index);
		if (std::find(solids.begin(), solids.end(), static_cast<int>(index)) == solids.end())
		{
			kept.push_back(solid);
			continue;
		}
		// The new faces get the texture of the side faces next to them, so a cut brick wall stays brick
		const Brush::Surface& frontCap = Brush::GetClosestSurface(solid, -direction);
		const Brush::Surface& backCap = Brush::GetClosestSurface(solid, direction);
		std::vector<Brush::Solid> pieces;
		Brush::Solid remaining = solid;
		for (float distance : distances)
		{
			Brush::Solid front, back;
			Brush::Split(remaining, direction, distance, frontCap, backCap, front, back);
			if (back.Faces.empty() || front.Faces.empty())
			{
				continue;
			}
			pieces.push_back(back);
			remaining = front;
			cutAny = true;
		}
		pieces.push_back(remaining);
		kept.push_back(pieces.front());
		for (size_t piece = 1; piece < pieces.size(); piece++)
		{
			(separate ? separated : kept).push_back(pieces[piece]);
		}
	}
	if (!cutAny)
	{
		Logger::Warning("The cut missed {}, nothing was cut", owner->GetName());
		return false;
	}

	std::vector<Brush::Solid> local;
	const Math::Matrix toLocal = owner->GetWorldMatrix().GetInverse();
	for (const Brush::Solid& solid : kept)
	{
		local.push_back(Brush::Transform(solid, toLocal));
	}
	brush->SetSolids(std::move(local));

	std::vector<std::shared_ptr<Undo>> actions{ brushUndo };
	for (const Brush::Solid& piece : separated)
	{
		if (GameObject* created = CreateBrushObject(owner->GetName(), { piece }, false))
		{
			// Pieces split off stay beside the brush they came from
			if (created->GetParent() != owner->GetParent())
			{
				created->SetParent(owner->GetParent());
			}
			actions.push_back(std::make_shared<UndoCreateGameObject>(created));
		}
	}
	AddUndo(std::move(actions));
	m_selectedFaces.clear();
	m_selectedVertices.clear();
	m_selectedEdges.clear();
	return true;
}

void LevelBuilder::CutToolSettings()
{
	ImGui::SeparatorText("Loop cut");
	PropertyLabel("Cuts");
	ImGui::SliderInt("##CutCount", &m_cutCount, 1, 16);
	ImGui::SetItemTooltip("1: one cut where the mouse is, on the grid. More: that many even cuts across the brush");
	ImGui::Checkbox("Separate pieces", &m_cutSeparate);
	ImGui::SetItemTooltip("Each piece after the cut becomes its own object, to move it in Object mode.\nOff: the pieces stay in one object and are edited per face, edge or vertex");
	ImGui::TextDisabled("Point near an edge to cut across it. Shift cuts every\npiece of the object (a whole run of walls).");
}

void LevelBuilder::GetOpeningAxes(const Math::Vector3& normal, Math::Vector3& u, Math::Vector3& v)
{
	if (std::abs(normal.y) < 0.9f)
	{
		// Walls: u runs along the wall, v straight up
		u = normal.Cross(Math::Vector3(0.0f, 1.0f, 0.0f)).GetNormal();
		v = (Math::Vector3(0.0f, 1.0f, 0.0f) - normal * normal.y).GetNormal();
	}
	else
	{
		// Floors and roofs, for stairwells and skylights
		u = (Math::Vector3(1.0f, 0.0f, 0.0f) - normal * normal.x).GetNormal();
		v = normal.Cross(u).GetNormal();
	}
}

bool LevelBuilder::CutOpening(const FaceRef& face, float s0, float s1, float t0, float t1)
{
	GameObject* owner = nullptr;
	BrushComponent* brush = FindBrush(face.Object, &owner);
	if (!brush || face.Solid < 0 || face.Solid >= static_cast<int>(brush->GetSolids().size()) || std::abs(s1 - s0) < 1e-3f || std::abs(t1 - t0) < 1e-3f)
	{
		return false;
	}
	if (Editor::GetInstance()->IsPrefabLocked(owner))
	{
		Logger::Error("{} is part of a prefab instance, edit the prefab to cut openings in it", owner->GetName());
		return false;
	}
	const Brush::Solid solid = brush->GetWorldSolid(face.Solid);
	const Math::Vector3 normal = solid.Faces[face.Face].Normal;
	const float plane = solid.Faces[face.Face].Distance;
	Math::Vector3 u, v;
	GetOpeningAxes(normal, u, v);

	// Deep enough to go through the brush that was clicked, but not through the walls behind it
	float depth = 0.0f;
	for (const Math::Vector3& vertex : Brush::GetVertices(solid))
	{
		depth = std::max(depth, plane - vertex.Dot(normal));
	}
	const float margin = 0.02f;
	const float front = plane + margin;
	const float back = plane - depth - margin;
	const Math::Vector3 center = u * ((s0 + s1) * 0.5f) + v * ((t0 + t1) * 0.5f) + normal * ((front + back) * 0.5f);
	const Brush::Solid cutter = Brush::CreateOrientedBox(center, u, v, normal, Math::Vector3(std::abs(s1 - s0) * 0.5f, std::abs(t1 - t0) * 0.5f, (front - back) * 0.5f), Brush::Surface());

	// Only the clicked brush is cut: the cutter reaches a little past its faces and trimmed brushes touching it
	// (the top of stairs under a ceiling)
	std::vector<GameObject*> others;
	for (const auto& object : ObjectManager::GetInstance()->GetGameObjects())
	{
		if (object.get() != owner && object->GetComponentOfType<BrushComponent>())
		{
			others.push_back(object.get());
		}
	}
	std::vector<std::shared_ptr<Undo>> undoActions;
	std::vector<GameObject*> emptied;
	if (CarveWorld({ cutter }, others, undoActions, emptied) == 0)
	{
		return false;
	}
	if (!emptied.empty())
	{
		undoActions.push_back(std::make_shared<UndoDeleteGameObject>(emptied));
		for (GameObject* object : emptied)
		{
			Editor::GetInstance()->GetObjectSelector()->RemoveSelectedGameObject(object);
			ObjectManager::GetInstance()->Destroy(object);
		}
	}
	AddUndo(std::move(undoActions));
	m_selectedFaces.clear();
	return true;
}

void LevelBuilder::UpdateOpening()
{
	Math::Vector3 origin, direction;
	if (!EditorUtils::CursorToWorldDirection(origin, direction))
	{
		return;
	}

	BrushHit hit;
	FaceRef face;
	Math::Vector3 normal;
	float plane = 0.0f;
	Math::Vector3 point;
	if (m_openingDragging)
	{
		// The rectangle stays on the face the drag started on
		face = m_openingFace;
		normal = m_openingNormal;
		plane = m_openingPlane;
		const float denominator = normal.Dot(direction);
		if (std::abs(denominator) < 1e-5f || !FindBrush(face.Object))
		{
			return;
		}
		point = origin + direction * ((plane - normal.Dot(origin)) / denominator);
	}
	else
	{
		if (!EditorUtils::IsCursorInViewport() || !RaycastBrushes(origin, direction, hit))
		{
			return;
		}
		face = FaceRef{ hit.Object->GetId(), hit.Solid, hit.Face };
		const Brush::Solid solid = hit.Brush->GetWorldSolid(hit.Solid);
		normal = solid.Faces[hit.Face].Normal;
		plane = solid.Faces[hit.Face].Distance;
		point = hit.Position;
		// Doors and windows belong in walls, on a floor or roof only a dragged rectangle makes sense
		if (m_openingKind != OpeningKind::Rectangle && std::abs(normal.y) > 0.7f)
		{
			m_measure = m_openingKind == OpeningKind::Door ? "Doors go in walls" : "Windows go in walls";
			return;
		}
	}
	GameObject* owner = nullptr;
	BrushComponent* brush = FindBrush(face.Object, &owner);
	Math::Vector3 u, v;
	GetOpeningAxes(normal, u, v);
	const float s = point.Dot(u);
	const float t = point.Dot(v);

	// Doors stand on the bottom of the wall, over every piece of the object in the same plane, so a wall that was
	// cut before still has its real bottom
	float bottom = FLT_MAX;
	for (size_t solid = 0; solid < brush->GetSolids().size(); solid++)
	{
		const Brush::Solid world = brush->GetWorldSolid(solid);
		for (const Brush::Polygon& polygon : brush->GetWorldPolygons(solid))
		{
			const Brush::Face& other = world.Faces[polygon.FaceIndex];
			if (other.Normal.Dot(normal) > 0.999f && std::abs(other.Distance - plane) < 1e-3f)
			{
				for (const Math::Vector3& vertex : polygon.Vertices)
				{
					bottom = std::min(bottom, vertex.Dot(v));
				}
			}
		}
	}
	if (bottom == FLT_MAX)
	{
		bottom = t;
	}

	float s0, s1, t0, t1;
	switch (m_openingKind)
	{
	case OpeningKind::Door:
		s0 = Snap(s - m_doorWidth * 0.5f);
		s1 = s0 + m_doorWidth;
		t0 = bottom;
		t1 = bottom + m_doorHeight;
		break;
	case OpeningKind::Window:
		s0 = Snap(s - m_windowWidth * 0.5f);
		s1 = s0 + m_windowWidth;
		t0 = bottom + m_windowSill;
		t1 = t0 + m_windowHeight;
		break;
	default:
		if (m_openingDragging)
		{
			s0 = std::min(m_openingStart.x, Snap(s));
			s1 = std::max(m_openingStart.x, Snap(s));
			t0 = std::min(m_openingStart.y, Snap(t));
			t1 = std::max(m_openingStart.y, Snap(t));
		}
		else
		{
			s0 = s1 = Snap(s);
			t0 = t1 = Snap(t);
		}
		break;
	}

	// Outline of the opening on both sides of the wall, drawn on top so it shows also from behind
	float depth = 0.0f;
	if (face.Solid >= 0 && face.Solid < static_cast<int>(brush->GetSolids().size()))
	{
		for (const Math::Vector3& vertex : Brush::GetVertices(brush->GetWorldSolid(face.Solid)))
		{
			depth = std::max(depth, plane - vertex.Dot(normal));
		}
	}
	auto corner = [&](float a, float b, float k) { return u * a + v * b + normal * k; };
	for (float k : { plane + 0.01f, plane - depth - 0.01f })
	{
		Render::DrawLineOnTop(corner(s0, t0, k), corner(s1, t0, k), CutColor);
		Render::DrawLineOnTop(corner(s1, t0, k), corner(s1, t1, k), CutColor);
		Render::DrawLineOnTop(corner(s1, t1, k), corner(s0, t1, k), CutColor);
		Render::DrawLineOnTop(corner(s0, t1, k), corner(s0, t0, k), CutColor);
	}
	for (float a : { s0, s1 })
	{
		for (float b : { t0, t1 })
		{
			Render::DrawLineOnTop(corner(a, b, plane + 0.01f), corner(a, b, plane - depth - 0.01f), Math::Vector4(CutColor.x, CutColor.y, CutColor.z, 0.5f));
		}
	}

	if (m_openingKind == OpeningKind::Rectangle)
	{
		if (!m_openingDragging && Input::GetKeyPressed(InputId::Mouse1) && CanClickViewport())
		{
			m_openingDragging = true;
			m_openingFace = face;
			m_openingNormal = normal;
			m_openingPlane = plane;
			m_openingStart = Math::Vector2(Snap(s), Snap(t));
		}
		else if (m_openingDragging && !Input::GetKeyHeld(InputId::Mouse1))
		{
			m_openingDragging = false;
			CutOpening(face, s0, s1, t0, t1);
		}
	}
	else if (Input::GetKeyPressed(InputId::Mouse1) && CanClickViewport())
	{
		CutOpening(face, s0, s1, t0, t1);
	}
}

Brush::Surface LevelBuilder::GetNewSurface() const
{
	Brush::Surface surface;
	surface.Material = m_surface;
	surface.Scale = Math::Vector2(m_textureSize, m_textureSize);
	return surface;
}

GameObject* LevelBuilder::CreateBrushObject(const std::string& name, const std::vector<Brush::Solid>& worldSolids, bool addUndo)
{
	if (worldSolids.empty())
	{
		return nullptr;
	}
	Math::Vector3 min(FLT_MAX, FLT_MAX, FLT_MAX), max(-FLT_MAX, -FLT_MAX, -FLT_MAX);
	for (const Brush::Solid& solid : worldSolids)
	{
		Math::Vector3 solidMin, solidMax;
		if (Brush::GetBounds(solid, solidMin, solidMax))
		{
			min = Math::Vector3(std::min(min.x, solidMin.x), std::min(min.y, solidMin.y), std::min(min.z, solidMin.z));
			max = Math::Vector3(std::max(max.x, solidMax.x), std::max(max.y, solidMax.y), std::max(max.z, solidMax.z));
		}
	}
	// The pivot is on the grid at the bottom center, so moving the object with snapping keeps it on the grid
	const Math::Vector3 pivot = SnapHorizontal(Math::Vector3((min.x + max.x) * 0.5f, min.y, (min.z + max.z) * 0.5f));

	GameObject* gameObject = ObjectManager::GetInstance()->CreateObject(name);
	// New level geometry goes into the hierarchy's current group, if one is picked
	Editor::GetInstance()->PlaceInCurrentGroup(gameObject);
	gameObject->SetPosition(pivot);
	auto component = ComponentFactory::CreateComponent(gameObject, Component::Type::Brush);
	gameObject->AddComponent(component);

	std::vector<Brush::Solid> localSolids;
	const Math::Matrix toLocal = gameObject->GetWorldMatrix().GetInverse();
	for (const Brush::Solid& solid : worldSolids)
	{
		localSolids.push_back(Brush::Transform(solid, toLocal));
	}
	std::static_pointer_cast<BrushComponent>(component)->SetSolids(std::move(localSolids));
	if (addUndo)
	{
		Editor::GetInstance()->AddUndoAction(std::make_shared<UndoCreateGameObject>(gameObject));
	}
	return gameObject;
}

std::shared_ptr<Undo> LevelBuilder::MakeBrushUndo(const std::vector<GameObject*>& objects)
{
	std::vector<std::shared_ptr<Undo>> actions;
	for (GameObject* object : objects)
	{
		if (auto brush = object->GetComponentOfType<BrushComponent>())
		{
			actions.push_back(UndoComponent::Changed(object, brush.get(), UndoComponent::SaveState(brush.get())));
		}
	}
	if (actions.size() == 1)
	{
		return actions.front();
	}
	return std::make_shared<UndoGroup>(std::move(actions));
}

std::vector<GameObject*> LevelBuilder::GetSelectedBrushObjects() const
{
	std::vector<GameObject*> objects;
	for (GameObject* selected : Editor::GetInstance()->GetObjectSelector()->GetSelectedGameObjects())
	{
		CollectBrushObjects(selected, objects);
	}
	objects.erase(std::remove_if(objects.begin(), objects.end(), [](GameObject* object) { return Editor::GetInstance()->IsPrefabLocked(object); }), objects.end());
	return objects;
}

size_t LevelBuilder::CarveWorld(const std::vector<Brush::Solid>& cutters, const std::vector<GameObject*>& excluded, std::vector<std::shared_ptr<Undo>>& undoActions, std::vector<GameObject*>& emptied)
{
	struct Cutter
	{
		const Brush::Solid* Solid;
		Math::Vector3 Min, Max;
	};
	std::vector<Cutter> bounded;
	for (const Brush::Solid& solid : cutters)
	{
		Cutter cutter{ &solid };
		if (Brush::GetBounds(solid, cutter.Min, cutter.Max))
		{
			bounded.push_back(cutter);
		}
	}

	size_t carvedObjects = 0;
	for (const auto& object : ObjectManager::GetInstance()->GetGameObjects())
	{
		auto brush = object->GetComponentOfType<BrushComponent>();
		if (!brush || !object->IsActive() || std::find(excluded.begin(), excluded.end(), object.get()) != excluded.end() || Editor::GetInstance()->IsPrefabLocked(object.get()))
		{
			continue;
		}
		Math::Vector3 min, max;
		if (!GetWorldBounds(brush.get(), min, max))
		{
			continue;
		}

		bool changed = false;
		std::vector<Brush::Solid> pieces;
		for (size_t i = 0; i < brush->GetSolids().size(); i++)
		{
			std::vector<Brush::Solid> current = { brush->GetWorldSolid(i) };
			for (const Cutter& cutter : bounded)
			{
				if (!BoundsOverlap(min, max, cutter.Min, cutter.Max))
				{
					continue;
				}
				std::vector<Brush::Solid> next;
				for (const Brush::Solid& solid : current)
				{
					std::vector<Brush::Solid> remaining;
					if (Brush::Subtract(solid, *cutter.Solid, remaining))
					{
						changed = true;
						next.insert(next.end(), remaining.begin(), remaining.end());
					}
					else
					{
						next.push_back(solid);
					}
				}
				current = std::move(next);
			}
			pieces.insert(pieces.end(), current.begin(), current.end());
		}
		if (!changed)
		{
			continue;
		}
		carvedObjects++;
		if (pieces.empty())
		{
			emptied.push_back(object.get());
			continue;
		}
		undoActions.push_back(UndoComponent::Changed(object.get(), brush.get(), UndoComponent::SaveState(brush.get())));
		const Math::Matrix toLocal = object->GetWorldMatrix().GetInverse();
		for (Brush::Solid& piece : pieces)
		{
			piece = Brush::Transform(piece, toLocal);
		}
		brush->SetSolids(std::move(pieces));
	}
	return carvedObjects;
}

void LevelBuilder::Carve()
{
	const std::vector<GameObject*> cutters = GetSelectedBrushObjects();
	if (cutters.empty())
	{
		Logger::Warning("Select the brushes to carve with first");
		return;
	}
	std::vector<Brush::Solid> cutterSolids;
	for (GameObject* object : cutters)
	{
		auto brush = object->GetComponentOfType<BrushComponent>();
		for (size_t i = 0; i < brush->GetSolids().size(); i++)
		{
			cutterSolids.push_back(brush->GetWorldSolid(i));
		}
	}

	std::vector<std::shared_ptr<Undo>> undoActions;
	std::vector<GameObject*> emptied;
	const size_t carvedObjects = CarveWorld(cutterSolids, cutters, undoActions, emptied);
	if (carvedObjects == 0)
	{
		Logger::Warning("The selected brushes do not overlap any other brush");
		return;
	}
	// The cutters are used up, like subtracting in TrenchBroom
	std::vector<GameObject*> destroyed = emptied;
	destroyed.insert(destroyed.end(), cutters.begin(), cutters.end());
	undoActions.push_back(std::make_shared<UndoDeleteGameObject>(destroyed));
	Editor::GetInstance()->GetObjectSelector()->SetSelectedGameObject(nullptr);
	for (GameObject* object : destroyed)
	{
		ObjectManager::GetInstance()->Destroy(object);
	}
	AddUndo(std::move(undoActions));
	m_selectedFaces.clear();
	Logger::Info("Carved {} brush objects", carvedObjects);
}

void LevelBuilder::HollowSelection()
{
	const std::vector<GameObject*> objects = GetSelectedBrushObjects();
	if (objects.empty())
	{
		return;
	}
	auto undo = MakeBrushUndo(objects);
	for (GameObject* object : objects)
	{
		auto brush = object->GetComponentOfType<BrushComponent>();
		std::vector<Brush::Solid> pieces;
		for (size_t i = 0; i < brush->GetSolids().size(); i++)
		{
			// In world space so the walls are as thick as asked also on scaled objects
			for (const Brush::Solid& piece : Brush::Hollow(brush->GetWorldSolid(i), m_hollowThickness))
			{
				pieces.push_back(Brush::Transform(piece, object->GetWorldMatrix().GetInverse()));
			}
		}
		brush->SetSolids(std::move(pieces));
	}
	Editor::GetInstance()->AddUndoAction(undo);
	m_selectedFaces.clear();
}

void LevelBuilder::MergeSelection()
{
	const std::vector<GameObject*> objects = GetSelectedBrushObjects();
	if (objects.size() < 2)
	{
		Logger::Warning("Select at least two brush objects to merge");
		return;
	}
	// Everything goes into the last selected object
	GameObject* target = objects.back();
	auto targetBrush = target->GetComponentOfType<BrushComponent>();
	std::vector<GameObject*> others(objects.begin(), objects.end() - 1);
	std::vector<std::shared_ptr<Undo>> undoActions = { MakeBrushUndo({ target }), std::make_shared<UndoDeleteGameObject>(others) };

	std::vector<Brush::Solid> solids = targetBrush->GetSolids();
	const Math::Matrix toLocal = target->GetWorldMatrix().GetInverse();
	for (GameObject* object : others)
	{
		auto brush = object->GetComponentOfType<BrushComponent>();
		for (size_t i = 0; i < brush->GetSolids().size(); i++)
		{
			solids.push_back(Brush::Transform(brush->GetWorldSolid(i), toLocal));
		}
	}
	targetBrush->SetSolids(std::move(solids));
	Editor::GetInstance()->GetObjectSelector()->SetSelectedGameObject(target);
	for (GameObject* object : others)
	{
		ObjectManager::GetInstance()->Destroy(object);
	}
	AddUndo(std::move(undoActions));
	m_selectedFaces.clear();
}

void LevelBuilder::GroupSelection()
{
	std::vector<GameObject*> selected = Editor::GetInstance()->GetObjectSelector()->GetSelectedGameObjects();
	selected.erase(std::remove_if(selected.begin(), selected.end(), [](GameObject* object) { return Editor::GetInstance()->IsTransformLocked(object); }), selected.end());
	if (selected.empty())
	{
		return;
	}
	Math::Vector3 center;
	float bottom = FLT_MAX;
	for (GameObject* object : selected)
	{
		center += object->GetWorldMatrix().GetPosition();
		bottom = std::min(bottom, object->GetWorldMatrix().GetPosition().y);
	}
	center = center / static_cast<float>(selected.size());
	center.y = bottom;

	GameObject* group = ObjectManager::GetInstance()->CreateObject("Building");
	Editor::GetInstance()->PlaceInCurrentGroup(group);
	group->SetPosition(SnapHorizontal(center));
	std::vector<std::shared_ptr<Undo>> undoActions = { std::make_shared<UndoCreateGameObject>(group) };
	for (GameObject* object : selected)
	{
		undoActions.push_back(std::make_shared<UndoSetParent>(object, object->GetParent()));
		object->SetParent(group);
	}
	AddUndo(std::move(undoActions));
	Editor::GetInstance()->GetObjectSelector()->SetSelectedGameObject(group);
}

void LevelBuilder::PaintSelection()
{
	const std::vector<GameObject*> objects = GetSelectedBrushObjects();
	if (objects.empty())
	{
		return;
	}
	auto undo = MakeBrushUndo(objects);
	for (GameObject* object : objects)
	{
		auto brush = object->GetComponentOfType<BrushComponent>();
		for (Brush::Solid& solid : brush->GetSolids())
		{
			for (Brush::Face& face : solid.Faces)
			{
				face.Surface.Material = m_surface;
				face.Surface.Scale = Math::Vector2(m_textureSize, m_textureSize);
			}
		}
		brush->MarkDirty();
	}
	Editor::GetInstance()->AddUndoAction(undo);
}

BrushComponent* LevelBuilder::FindBrush(unsigned long long objectId, GameObject** owner) const
{
	for (const auto& object : ObjectManager::GetInstance()->GetGameObjects())
	{
		if (object->GetId() == objectId)
		{
			if (owner)
			{
				*owner = object.get();
			}
			auto brush = object->GetComponentOfType<BrushComponent>();
			return brush.get();
		}
	}
	return nullptr;
}

Brush::Face* LevelBuilder::GetFace(const FaceRef& ref) const
{
	BrushComponent* brush = FindBrush(ref.Object);
	if (!brush || ref.Solid < 0 || ref.Solid >= static_cast<int>(brush->GetSolids().size()))
	{
		return nullptr;
	}
	auto& faces = brush->GetSolids()[ref.Solid].Faces;
	return ref.Face >= 0 && ref.Face < static_cast<int>(faces.size()) ? &faces[ref.Face] : nullptr;
}

std::vector<Math::Vector3> LevelBuilder::GetFacePolygon(const FaceRef& ref) const
{
	BrushComponent* brush = FindBrush(ref.Object);
	if (!brush || ref.Solid < 0 || ref.Solid >= static_cast<int>(brush->GetSolids().size()))
	{
		return {};
	}
	for (const Brush::Polygon& polygon : brush->GetWorldPolygons(ref.Solid))
	{
		if (polygon.FaceIndex == ref.Face)
		{
			return polygon.Vertices;
		}
	}
	return {};
}

void LevelBuilder::ValidateSelection()
{
	if (m_drag.Active)
	{
		return;
	}
	// Objects can be deleted, undone or rebuilt at any time
	m_selectedFaces.erase(std::remove_if(m_selectedFaces.begin(), m_selectedFaces.end(), [this](const FaceRef& ref) { return GetFace(ref) == nullptr; }), m_selectedFaces.end());
	// Vertices and edges belong to the selected objects
	const std::vector<GameObject*> objects = GetSelectedBrushObjects();
	auto selectedObject = [&objects](unsigned long long id) { return std::any_of(objects.begin(), objects.end(), [id](GameObject* object) { return object->GetId() == id; }); };
	m_selectedVertices.erase(std::remove_if(m_selectedVertices.begin(), m_selectedVertices.end(), [&](const VertexRef& ref) { return !selectedObject(ref.Object); }), m_selectedVertices.end());
	m_selectedEdges.erase(std::remove_if(m_selectedEdges.begin(), m_selectedEdges.end(), [&](const EdgeRef& ref) { return !selectedObject(ref.Object); }), m_selectedEdges.end());
}

bool LevelBuilder::HasElementSelection() const
{
	switch (m_tool)
	{
	case Tool::Vertex: return !m_selectedVertices.empty();
	case Tool::Edge:   return !m_selectedEdges.empty();
	case Tool::Face:   return !m_selectedFaces.empty();
	default:           return false;
	}
}

void LevelBuilder::UpdateElements()
{
	const std::vector<GameObject*> objects = GetSelectedBrushObjects();
	const bool vertexMode = m_tool == Tool::Vertex;
	const ImVec2 mouse = ImGui::GetMousePos();
	const bool hovered = EditorUtils::IsCursorInViewport() && !m_drag.Active;

	// Every element of the selected objects is shown, the closest one to the cursor is highlighted
	struct Candidate
	{
		float Distance;
		int Object;
		Math::Vector3 A, B;
	};
	std::vector<Candidate> candidates;
	const float pickRadius = 10.0f;
	for (size_t i = 0; i < objects.size(); i++)
	{
		auto brush = objects[i]->GetComponentOfType<BrushComponent>();
		if (vertexMode)
		{
			for (const Math::Vector3& vertex : GetWorldVertices(brush.get()))
			{
				const bool selected = std::any_of(m_selectedVertices.begin(), m_selectedVertices.end(), [&](const VertexRef& ref) { return ref.Object == objects[i]->GetId() && SamePosition(ref.Position, vertex); });
				DrawMarker(vertex, selected ? SelectedColor : ElementColor, selected ? 4.0f : 3.0f);
				ImVec2 screen;
				if (hovered && ToScreen(vertex, screen))
				{
					const float distance = std::sqrt((screen.x - mouse.x) * (screen.x - mouse.x) + (screen.y - mouse.y) * (screen.y - mouse.y));
					if (distance < pickRadius)
					{
						candidates.push_back(Candidate{ distance, static_cast<int>(i), vertex, vertex });
					}
				}
			}
		}
		else
		{
			for (const auto& [a, b] : GetWorldEdges(brush.get()))
			{
				const bool selected = std::any_of(m_selectedEdges.begin(), m_selectedEdges.end(), [&](const EdgeRef& ref)
				{
					return ref.Object == objects[i]->GetId() && ((SamePosition(ref.A, a) && SamePosition(ref.B, b)) || (SamePosition(ref.A, b) && SamePosition(ref.B, a)));
				});
				BrushComponent::DrawEdge(a, b, selected ? SelectedColor : ElementColor, selected ? 3.0f : 1.0f, selected ? 0.5f : 0.15f);
				ImVec2 screenA, screenB;
				if (hovered && SegmentToScreen(a, b, screenA, screenB))
				{
					const float distance = DistanceToSegment(mouse, screenA, screenB);
					if (distance < pickRadius)
					{
						candidates.push_back(Candidate{ distance, static_cast<int>(i), a, b });
					}
				}
			}
		}
	}
	// The closest element that isn't behind a brush wins: inside a room the far side's edges and corners are drawn
	// through the walls and were often closer to the cursor than the one it was on. Hidden ones are still picked
	// when nothing visible is near
	int bestObject = -1;
	Math::Vector3 bestA, bestB;
	std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) { return a.Distance < b.Distance; });
	Math::Vector3 rayOrigin, rayDirection;
	const bool hasRay = !candidates.empty() && EditorUtils::CursorToWorldDirection(rayOrigin, rayDirection);
	for (size_t c = 0; c < candidates.size() && c < 8; c++)
	{
		const Candidate& candidate = candidates[c];
		Math::Vector3 point = candidate.A;
		const Math::Vector3 edge = candidate.B - candidate.A;
		const float length = edge.Length();
		float along = 0.0f;
		if (hasRay && length > 1e-4f && ClosestOnLine(candidate.A, edge / length, rayOrigin, rayDirection, along))
		{
			point = candidate.A + edge * (std::clamp(along, 0.0f, length) / length);
		}
		const float pointDistance = (point - rayOrigin).Length();
		BrushHit hit;
		const bool hidden = hasRay && pointDistance > 1e-3f && RaycastBrushes(rayOrigin, (point - rayOrigin) / pointDistance, hit) &&
			hit.Distance < pointDistance - std::max(0.02f, pointDistance * 0.01f);
		if (!hidden)
		{
			bestObject = candidate.Object;
			bestA = candidate.A;
			bestB = candidate.B;
			break;
		}
	}
	if (bestObject < 0 && !candidates.empty())
	{
		bestObject = candidates.front().Object;
		bestA = candidates.front().A;
		bestB = candidates.front().B;
	}
	if (bestObject >= 0)
	{
		if (vertexMode)
		{
			DrawMarker(bestA, HoverColor, 5.0f);
		}
		else
		{
			BrushComponent::DrawEdge(bestA, bestB, HoverColor, 3.0f, 0.5f);
		}
	}

	if (!Input::GetKeyPressed(InputId::Mouse1) || !CanClickViewport() || m_drag.Active)
	{
		return;
	}
	const bool add = ImGui::GetIO().KeyCtrl || ImGui::GetIO().KeyShift;
	if (bestObject >= 0)
	{
		const unsigned long long id = objects[bestObject]->GetId();
		if (vertexMode)
		{
			auto it = std::find_if(m_selectedVertices.begin(), m_selectedVertices.end(), [&](const VertexRef& ref) { return ref.Object == id && SamePosition(ref.Position, bestA); });
			if (!add)
			{
				m_selectedVertices = { VertexRef{ id, bestA } };
			}
			else if (it != m_selectedVertices.end())
			{
				m_selectedVertices.erase(it);
			}
			else
			{
				m_selectedVertices.push_back(VertexRef{ id, bestA });
			}
		}
		else
		{
			auto it = std::find_if(m_selectedEdges.begin(), m_selectedEdges.end(), [&](const EdgeRef& ref)
			{
				return ref.Object == id && ((SamePosition(ref.A, bestA) && SamePosition(ref.B, bestB)) || (SamePosition(ref.A, bestB) && SamePosition(ref.B, bestA)));
			});
			if (!add)
			{
				m_selectedEdges = { EdgeRef{ id, bestA, bestB } };
			}
			else if (it != m_selectedEdges.end())
			{
				m_selectedEdges.erase(it);
			}
			else
			{
				m_selectedEdges.push_back(EdgeRef{ id, bestA, bestB });
			}
		}
		return;
	}
	// Clicking another brush makes it the object being edited, like in ProBuilder
	Math::Vector3 origin, direction;
	BrushHit hit;
	if (EditorUtils::CursorToWorldDirection(origin, direction) && RaycastBrushes(origin, direction, hit) && std::find(objects.begin(), objects.end(), hit.Object) == objects.end())
	{
		if (add)
		{
			Editor::GetInstance()->GetObjectSelector()->GetSelectedGameObjects().push_back(hit.Object);
		}
		else
		{
			Editor::GetInstance()->GetObjectSelector()->SetSelectedGameObject(hit.Object);
			m_selectedVertices.clear();
			m_selectedEdges.clear();
		}
	}
	else if (!add)
	{
		m_selectedVertices.clear();
		m_selectedEdges.clear();
	}
}

void LevelBuilder::UpdateFace()
{
	Math::Vector3 origin, direction;
	BrushHit hit;
	const bool hasRay = EditorUtils::CursorToWorldDirection(origin, direction);
	m_hasHoverFace = !m_drag.Active && !m_facePress.Pending && EditorUtils::IsCursorInViewport() && hasRay && RaycastBrushes(origin, direction, hit);
	if (m_hasHoverFace)
	{
		m_hoverFace = FaceRef{ hit.Object->GetId(), hit.Solid, hit.Face };
		if (std::find(m_selectedFaces.begin(), m_selectedFaces.end(), m_hoverFace) == m_selectedFaces.end())
		{
			DrawFaceOutline(m_hoverFace, HoverColor);
		}
	}
	for (const FaceRef& face : m_selectedFaces)
	{
		DrawFaceOutline(face, SelectedColor);
	}

	// Dragging a face pushes and pulls every selected face along its normal, a click without dragging selects it alone
	if (m_facePress.Pending)
	{
		if (!Input::GetKeyHeld(InputId::Mouse1))
		{
			if (m_facePress.Dragging)
			{
				EndElementDrag();
			}
			else
			{
				m_selectedFaces = { m_facePress.Face };
			}
			m_facePress = FacePress();
			return;
		}
		const ImVec2 mouse = ImGui::GetMousePos();
		if (!m_facePress.Dragging && std::abs(mouse.x - m_facePress.Mouse.x) + std::abs(mouse.y - m_facePress.Mouse.y) > 6.0f)
		{
			BeginElementDrag(false);
			m_elementGizmoStart = m_elementGizmo;
			m_facePress.Dragging = true;
		}
		float along = 0.0f;
		if (m_facePress.Dragging && hasRay && ClosestOnLine(m_facePress.Point, m_facePress.Normal, origin, direction, along))
		{
			const Math::Matrix delta = Math::Matrix::MakeTranslation(m_facePress.Normal * Snap(along));
			ApplyElementDrag(delta);
			m_elementGizmo = m_elementGizmoStart * delta;
			m_measure = FormatMeters(Snap(along)) + " m";
		}
		return;
	}

	if (!Input::GetKeyPressed(InputId::Mouse1) || !CanClickViewport() || m_drag.Active)
	{
		return;
	}
	const ImGuiIO& io = ImGui::GetIO();
	if (!m_hasHoverFace)
	{
		if (!io.KeyCtrl)
		{
			m_selectedFaces.clear();
		}
		return;
	}
	if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
	{
		// Every face of the object
		m_selectedFaces.clear();
		for (size_t solid = 0; solid < hit.Brush->GetSolids().size(); solid++)
		{
			for (const Brush::Polygon& polygon : hit.Brush->GetWorldPolygons(solid))
			{
				m_selectedFaces.push_back(FaceRef{ hit.Object->GetId(), static_cast<int>(solid), polygon.FaceIndex });
			}
		}
	}
	else if (io.KeyAlt)
	{
		std::vector<FaceRef> faces = { m_hoverFace };
		SetSurfaceOnFaces(faces, m_surface);
	}
	else if (io.KeyShift)
	{
		if (Brush::Face* face = GetFace(m_hoverFace))
		{
			m_surface = face->Surface.Material;
		}
	}
	else if (io.KeyCtrl)
	{
		auto it = std::find(m_selectedFaces.begin(), m_selectedFaces.end(), m_hoverFace);
		if (it != m_selectedFaces.end())
		{
			m_selectedFaces.erase(it);
		}
		else
		{
			m_selectedFaces.push_back(m_hoverFace);
		}
	}
	else
	{
		// A press on a face of the selection keeps the selection until the release, so all of it can be dragged
		if (std::find(m_selectedFaces.begin(), m_selectedFaces.end(), m_hoverFace) == m_selectedFaces.end())
		{
			m_selectedFaces = { m_hoverFace };
		}
		m_facePress = FacePress();
		m_facePress.Pending = true;
		m_facePress.Face = m_hoverFace;
		m_facePress.Mouse = ImGui::GetMousePos();
		m_facePress.Point = hit.Position;
		m_facePress.Normal = hit.Normal;
	}
	// The object of a picked face is the selected object, the inspector shows its brush
	if (GameObject* owner = hit.Object; !Editor::GetInstance()->GetObjectSelector()->IsGameObjectSelected(owner))
	{
		Editor::GetInstance()->GetObjectSelector()->SetSelectedGameObject(owner);
	}
}

std::map<unsigned long long, std::vector<Math::Vector3>> LevelBuilder::GetSelectedElementPositions() const
{
	std::map<unsigned long long, std::vector<Math::Vector3>> positions;
	switch (m_tool)
	{
	case Tool::Vertex:
		for (const VertexRef& ref : m_selectedVertices)
		{
			positions[ref.Object].push_back(ref.Position);
		}
		break;
	case Tool::Edge:
		for (const EdgeRef& ref : m_selectedEdges)
		{
			positions[ref.Object].push_back(ref.A);
			positions[ref.Object].push_back(ref.B);
		}
		break;
	case Tool::Face:
		for (const FaceRef& ref : m_selectedFaces)
		{
			for (const Math::Vector3& vertex : GetFacePolygon(ref))
			{
				positions[ref.Object].push_back(vertex);
			}
		}
		break;
	default:
		break;
	}
	return positions;
}

void LevelBuilder::BeginElementDrag(bool extrude)
{
	m_drag = ElementDrag();
	m_drag.Active = true;
	m_drag.Extrude = extrude && m_tool == Tool::Face;
	for (const auto& [id, positions] : GetSelectedElementPositions())
	{
		GameObject* owner = nullptr;
		BrushComponent* brush = FindBrush(id, &owner);
		if (!brush || Editor::GetInstance()->IsPrefabLocked(owner))
		{
			continue;
		}
		ElementDrag::Object object;
		object.Id = id;
		object.State = UndoComponent::SaveState(brush);
		for (size_t solid = 0; solid < brush->GetSolids().size(); solid++)
		{
			object.WorldSolids.push_back(brush->GetWorldSolid(solid));
		}
		// Extruding adds new solids in front of the faces, the brush itself stays as it is
		if (!m_drag.Extrude)
		{
			object.Moving = positions;
		}
		m_drag.Objects.push_back(std::move(object));
	}
	if (m_tool == Tool::Face)
	{
		for (const FaceRef& ref : m_selectedFaces)
		{
			auto it = std::find_if(m_drag.Objects.begin(), m_drag.Objects.end(), [&](const ElementDrag::Object& object) { return object.Id == ref.Object; });
			const Brush::Face* face = GetFace(ref);
			if (it == m_drag.Objects.end() || !face)
			{
				continue;
			}
			ElementDrag::Face dragFace;
			dragFace.Object = static_cast<size_t>(it - m_drag.Objects.begin());
			dragFace.Ref = ref;
			dragFace.Polygon = GetFacePolygon(ref);
			dragFace.Surface = face->Surface;
			m_drag.Faces.push_back(std::move(dragFace));
		}
	}
	m_drag.LastDelta = Math::Matrix::MakeIdentity();
}

void LevelBuilder::ApplyElementDrag(const Math::Matrix& delta)
{
	if (!m_drag.Active)
	{
		return;
	}
	for (size_t objectIndex = 0; objectIndex < m_drag.Objects.size(); objectIndex++)
	{
		const ElementDrag::Object& object = m_drag.Objects[objectIndex];
		GameObject* owner = nullptr;
		BrushComponent* brush = FindBrush(object.Id, &owner);
		if (!brush)
		{
			continue;
		}
		// Every solid with a moved corner is rebuilt around its corners. If any of them would turn flat the frame
		// is skipped and the brush stays as it was in the last good frame
		std::vector<Brush::Solid> world = object.WorldSolids;
		bool valid = true;
		for (size_t solid = 0; solid < world.size() && !object.Moving.empty(); solid++)
		{
			std::vector<Math::Vector3> vertices = Brush::GetVertices(world[solid]);
			bool changed = false;
			for (Math::Vector3& vertex : vertices)
			{
				if (std::any_of(object.Moving.begin(), object.Moving.end(), [&](const Math::Vector3& moving) { return SamePosition(moving, vertex); }))
				{
					vertex = vertex.Transform(delta);
					changed = true;
				}
			}
			Brush::Solid hull;
			if (changed)
			{
				if (!Brush::ConvexHull(vertices, world[solid], hull))
				{
					valid = false;
					break;
				}
				world[solid] = std::move(hull);
			}
		}
		for (ElementDrag::Face& face : m_drag.Faces)
		{
			if (!m_drag.Extrude || face.Object != objectIndex)
			{
				continue;
			}
			// The new solid spans from the face to where the face was dragged
			std::vector<Math::Vector3> points = face.Polygon;
			for (const Math::Vector3& vertex : face.Polygon)
			{
				points.push_back(vertex.Transform(delta));
			}
			Brush::Solid reference;
			reference.Faces.push_back(Brush::Face{ Math::Vector3(0.0f, 1.0f, 0.0f), 0.0f, face.Surface });
			Brush::Solid extruded;
			face.ExtrudedSolid = -1;
			if (Brush::ConvexHull(points, reference, extruded))
			{
				face.ExtrudedSolid = static_cast<int>(world.size());
				world.push_back(std::move(extruded));
			}
		}
		if (!valid)
		{
			continue;
		}
		const Math::Matrix toLocal = owner->GetWorldMatrix().GetInverse();
		for (Brush::Solid& solid : world)
		{
			solid = Brush::Transform(solid, toLocal);
		}
		brush->SetSolids(std::move(world));
	}
	m_drag.LastDelta = delta;

	// Faces change index when a solid is rebuilt, they are found again by where the moved face should be now
	if (m_tool == Tool::Face)
	{
		std::vector<FaceRef> faces;
		for (const ElementDrag::Face& face : m_drag.Faces)
		{
			const int solidIndex = m_drag.Extrude ? face.ExtrudedSolid : face.Ref.Solid;
			BrushComponent* brush = FindBrush(face.Ref.Object);
			if (!brush || solidIndex < 0 || solidIndex >= static_cast<int>(brush->GetSolids().size()))
			{
				faces.push_back(face.Ref);
				continue;
			}
			std::vector<Math::Vector3> moved;
			for (const Math::Vector3& vertex : face.Polygon)
			{
				moved.push_back(vertex.Transform(delta));
			}
			const Math::Vector3 normal = PolygonNormal(moved);
			const Math::Vector3 center = Centroid(moved);
			const Brush::Solid solid = brush->GetWorldSolid(solidIndex);
			int best = -1;
			float bestScore = -FLT_MAX;
			for (size_t i = 0; i < solid.Faces.size(); i++)
			{
				const float score = solid.Faces[i].Normal.Dot(normal) - std::abs(solid.Faces[i].Normal.Dot(center) - solid.Faces[i].Distance);
				if (score > bestScore)
				{
					bestScore = score;
					best = static_cast<int>(i);
				}
			}
			faces.push_back(best >= 0 ? FaceRef{ face.Ref.Object, solidIndex, best } : face.Ref);
		}
		m_selectedFaces = faces;
	}
}

void LevelBuilder::EndElementDrag()
{
	if (!m_drag.Active)
	{
		return;
	}
	std::vector<std::shared_ptr<Undo>> undoActions;
	for (const ElementDrag::Object& object : m_drag.Objects)
	{
		GameObject* owner = nullptr;
		BrushComponent* brush = FindBrush(object.Id, &owner);
		// A drag that ended where it started (less than a grid step) is no undo step
		if (brush && UndoComponent::SaveState(brush) != object.State)
		{
			undoActions.push_back(UndoComponent::Changed(owner, brush, object.State));
		}
	}
	AddUndo(std::move(undoActions));
	for (VertexRef& vertex : m_selectedVertices)
	{
		vertex.Position = vertex.Position.Transform(m_drag.LastDelta);
	}
	for (EdgeRef& edge : m_selectedEdges)
	{
		edge.A = edge.A.Transform(m_drag.LastDelta);
		edge.B = edge.B.Transform(m_drag.LastDelta);
	}
	m_drag = ElementDrag();
}

void LevelBuilder::ExtrudeSelectedFaces(float distance)
{
	// Every face goes out along its own normal
	const std::vector<FaceRef> faces = m_selectedFaces;
	std::vector<FaceRef> extruded;
	for (const FaceRef& face : faces)
	{
		const std::vector<Math::Vector3> polygon = GetFacePolygon(face);
		if (polygon.size() < 3)
		{
			continue;
		}
		m_selectedFaces = { face };
		BeginElementDrag(true);
		ApplyElementDrag(Math::Matrix::MakeTranslation(PolygonNormal(polygon) * distance));
		extruded.insert(extruded.end(), m_selectedFaces.begin(), m_selectedFaces.end());
		EndElementDrag();
	}
	m_selectedFaces = extruded;
}

void LevelBuilder::ViewportGizmos()
{
	if (m_active)
	{
		DrawViewportOverlay();
	}
	const bool elementTool = m_tool == Tool::Vertex || m_tool == Tool::Edge || m_tool == Tool::Face;
	if (!m_active || !elementTool)
	{
		if (m_drag.Active)
		{
			EndElementDrag();
		}
		m_facePress = FacePress();
		return;
	}
	const auto positions = GetSelectedElementPositions();
	if (positions.empty() && !m_drag.Active)
	{
		return;
	}

	if (!m_drag.Active)
	{
		// At the middle of the selection. A single face gets its own axes, so the blue arrow pushes and pulls it
		std::vector<Math::Vector3> all;
		for (const auto& [id, points] : positions)
		{
			all.insert(all.end(), points.begin(), points.end());
		}
		const Math::Vector3 center = Centroid(all);
		m_elementGizmo = Math::Matrix::MakeTranslation(center);
		if (m_tool == Tool::Face && m_selectedFaces.size() == 1)
		{
			const std::vector<Math::Vector3> polygon = GetFacePolygon(m_selectedFaces.front());
			if (polygon.size() >= 3)
			{
				const Math::Vector3 normal = PolygonNormal(polygon);
				Math::Vector3 u, v;
				GetOpeningAxes(normal, u, v);
				m_elementGizmo = BasisMatrix(u, v, normal, center);
			}
		}
	}

	ImGuizmo::SetRect(Render::GetViewportPosition().x, Render::GetViewportPosition().y, Render::GetViewportSizef().x, Render::GetViewportSizef().y);
	const ImGuizmo::OPERATION operations[] = { ImGuizmo::TRANSLATE, ImGuizmo::ROTATE, ImGuizmo::SCALE };
	const float snapValue = m_elementOperation == 0 ? GetGridSize() : m_elementOperation == 1 ? 15.0f : 0.25f;
	const float snap[3] = { snapValue, snapValue, snapValue };
	Math::Matrix matrix = m_elementGizmo;
	ImGuizmo::Manipulate(Render::GetViewMatrix().Data(), Render::GetProjectionMatrix().Data(), operations[m_elementOperation], ImGuizmo::LOCAL, matrix.Data(), nullptr, snap);

	if (ImGuizmo::IsUsing())
	{
		if (!m_drag.Active)
		{
			// Shift+drag extrudes faces, like in ProBuilder
			BeginElementDrag(ImGui::GetIO().KeyShift && m_elementOperation == 0);
			m_elementGizmoStart = m_elementGizmo;
		}
		ApplyElementDrag(m_elementGizmoStart.GetInverse() * matrix);
		m_elementGizmo = matrix;
	}
	else if (m_drag.Active && !m_facePress.Dragging)
	{
		EndElementDrag();
	}
}

void LevelBuilder::EditSelectedFaces(const std::function<void(BrushComponent*, int, int, Brush::Surface&)>& edit, bool continuous)
{
	std::vector<GameObject*> objects;
	std::vector<std::pair<BrushComponent*, FaceRef>> faces;
	for (const FaceRef& ref : m_selectedFaces)
	{
		GameObject* owner = nullptr;
		BrushComponent* brush = FindBrush(ref.Object, &owner);
		if (brush && !Editor::GetInstance()->IsPrefabLocked(owner) && GetFace(ref))
		{
			if (std::find(objects.begin(), objects.end(), owner) == objects.end())
			{
				objects.push_back(owner);
			}
			faces.emplace_back(brush, ref);
		}
	}
	if (faces.empty())
	{
		return;
	}
	if (continuous)
	{
		// The first change of a drag records the state from before it
		Editor::GetInstance()->RecordEdit(&m_selectedFaces, [&objects]() { return MakeBrushUndo(objects); });
	}
	else
	{
		Editor::GetInstance()->AddUndoAction(MakeBrushUndo(objects));
	}
	for (auto& [brush, ref] : faces)
	{
		edit(brush, ref.Solid, ref.Face, brush->GetSolids()[ref.Solid].Faces[ref.Face].Surface);
		brush->MarkDirty();
	}
}

void LevelBuilder::SetSurfaceOnFaces(const std::vector<FaceRef>& faces, const std::string& material)
{
	const std::vector<FaceRef> previousSelection = m_selectedFaces;
	m_selectedFaces = faces;
	EditSelectedFaces([&material](BrushComponent*, int, int, Brush::Surface& surface) { surface.Material = material; }, false);
	m_selectedFaces = previousSelection;
}

bool LevelBuilder::DropSurface(const std::string& surface, bool deliver)
{
	Math::Vector3 origin, direction;
	BrushHit hit;
	if (!EditorUtils::CursorToWorldDirection(origin, direction) || !RaycastBrushes(origin, direction, hit))
	{
		return false;
	}
	const FaceRef ref{ hit.Object->GetId(), hit.Solid, hit.Face };
	// Dropping on one of the selected faces paints all of them
	const bool onSelection = m_active && m_tool == Tool::Face && std::find(m_selectedFaces.begin(), m_selectedFaces.end(), ref) != m_selectedFaces.end();
	const std::vector<FaceRef> faces = onSelection ? m_selectedFaces : std::vector<FaceRef>{ ref };
	if (!deliver)
	{
		for (const FaceRef& face : faces)
		{
			DrawFaceOutline(face, HoverColor);
		}
		return true;
	}
	if (Editor::GetInstance()->IsPrefabLocked(hit.Object))
	{
		Logger::Error("{} is part of a prefab instance, edit the prefab to change its textures", hit.Object->GetName());
		return true;
	}
	SetSurfaceOnFaces(faces, surface);
	m_surface = surface;
	return true;
}

void LevelBuilder::DrawWorkGrid(const Math::Vector3& center) const
{
	const float grid = GetGridSize();
	// At least 12 meters around the cursor, fading out toward the border
	const int halfCells = std::max(16, static_cast<int>(std::ceil(12.0f / grid)));
	const float extent = halfCells * grid;
	const float height = center.y + 0.003f + (Render::GetCameraPosition() - center).Length() * 0.0004f;
	const float x0 = Snap(center.x) - extent;
	const float z0 = Snap(center.z) - extent;
	const int majorEvery = grid < 1.0f ? static_cast<int>(std::round(1.0f / grid)) : 4;
	const int segments = 8;
	for (int i = 0; i <= halfCells * 2; i++)
	{
		const float x = x0 + i * grid;
		const float z = z0 + i * grid;
		const bool majorX = static_cast<long long>(std::round(x / grid)) % majorEvery == 0;
		const bool majorZ = static_cast<long long>(std::round(z / grid)) % majorEvery == 0;
		const bool axisX = std::abs(x) < grid * 0.25f; // the world z axis runs along x = 0
		const bool axisZ = std::abs(z) < grid * 0.25f;
		// Lines are split so they can fade with the distance from the cursor
		for (int s = 0; s < segments; s++)
		{
			const float a = -extent + 2.0f * extent * s / segments;
			const float b = -extent + 2.0f * extent * (s + 1) / segments;
			const float lineFade = 1.0f - std::abs((a + b) * 0.5f) / extent;
			const float fadeX = lineFade * (1.0f - std::abs(x - center.x) / extent);
			const float fadeZ = lineFade * (1.0f - std::abs(z - center.z) / extent);
			const Math::Vector4 colorX = axisX ? Math::Vector4(0.3f, 0.5f, 1.0f, 0.9f * fadeX) : Math::Vector4(1.0f, 1.0f, 1.0f, (majorX ? 0.9f : 0.4f) * m_gridOpacity * fadeX);
			const Math::Vector4 colorZ = axisZ ? Math::Vector4(1.0f, 0.3f, 0.3f, 0.9f * fadeZ) : Math::Vector4(1.0f, 1.0f, 1.0f, (majorZ ? 0.9f : 0.4f) * m_gridOpacity * fadeZ);
			Render::DrawLine(Math::Vector3(x, height, center.z + a), Math::Vector3(x, height, center.z + b), colorX);
			Render::DrawLine(Math::Vector3(center.x + a, height, z), Math::Vector3(center.x + b, height, z), colorZ);
		}
	}
}

void LevelBuilder::DrawCursor(const Math::Vector3& point) const
{
	const float size = std::max(0.25f, GetGridSize());
	const Math::Vector4 color(1.0f, 0.9f, 0.2f, 1.0f);
	Render::DrawLineOnTop(point - Math::Vector3(size, 0, 0), point + Math::Vector3(size, 0, 0), color);
	Render::DrawLineOnTop(point - Math::Vector3(0, 0, size), point + Math::Vector3(0, 0, size), color);
	Render::DrawLineOnTop(point, point + Math::Vector3(0, size, 0), color);
	// A faint line down to the base height shows how high building starts
	if (std::abs(point.y - m_baseHeight) > 1e-3f)
	{
		Render::DrawLineOnTop(point, Math::Vector3(point.x, m_baseHeight, point.z), Math::Vector4(color.x, color.y, color.z, 0.35f));
	}
	// Snapped to a brush corner: a ring around the point
	if (m_cornerSnapped)
	{
		Render::DrawWireCircle(point, Math::Vector3(1.0f, 0.0f, 0.0f), Math::Vector3(0.0f, 0.0f, 1.0f), PixelSize(point) * 9.0f, Math::Vector4(1.0f, 0.6f, 0.1f, 1.0f));
	}
}

bool LevelBuilder::SnapToCorner(Math::Vector3& point) const
{
	if (!m_snapToCorners)
	{
		return false;
	}
	// The brush corner nearest to the mouse on screen, at the drawing height, so a wall's top corner lines up a
	// floor drawn below it. Grid snapping alone missed walls whose faces are off the grid (centered walls)
	std::vector<Math::Vector3> corners;
	for (const auto& object : ObjectManager::GetInstance()->GetGameObjects())
	{
		auto brush = object->GetComponentOfType<BrushComponent>();
		if (!brush || !object->IsActive() || object->GetName().rfind("__", 0) == 0 || brush->IsHiddenInEditor())
		{
			continue;
		}
		for (size_t solid = 0; solid < brush->GetSolids().size(); solid++)
		{
			const std::vector<Math::Vector3> vertices = Brush::GetVertices(brush->GetWorldSolid(solid));
			corners.insert(corners.end(), vertices.begin(), vertices.end());
		}
	}
	return SnapOnScreen(point, corners);
}

void LevelBuilder::DrawSolidsWire(const std::vector<Brush::Solid>& solids, const Math::Vector4& color) const
{
	for (const Brush::Solid& solid : solids)
	{
		BrushComponent::DrawEdges(Brush::BuildPolygons(solid), color, 2.0f, 0.35f);
	}
}

void LevelBuilder::DrawFaceOutline(const FaceRef& ref, const Math::Vector4& color) const
{
	const std::vector<Math::Vector3> polygon = GetFacePolygon(ref);
	if (polygon.size() < 3)
	{
		return;
	}
	// Lifted a couple of pixels off the face: seen at a slant the depth of the face changes so much across a pixel
	// that lines lying on it lost the depth test against it, even with DrawEdge's pull toward the camera
	const Math::Vector3 normal = PolygonNormal(polygon);
	std::vector<Math::Vector3> lifted;
	for (const Math::Vector3& point : polygon)
	{
		lifted.push_back(point + normal * (PixelSize(point) * 2.0f));
	}
	const Math::Vector3 center = Centroid(lifted);
	const size_t count = lifted.size();
	for (size_t i = 0; i < count; i++)
	{
		const Math::Vector3& a = lifted[i];
		const Math::Vector3& b = lifted[(i + 1) % count];
		BrushComponent::DrawEdge(a, b, color, 3.0f, 0.3f);
		// Lines to the middle fill the face a little, so it reads as a selected face and not as edges
		BrushComponent::DrawEdge(a + (center - a) * 0.05f, center, Math::Vector4(color.x, color.y, color.z, 0.35f));
		BrushComponent::DrawEdge((a + b) * 0.5f, center, Math::Vector4(color.x, color.y, color.z, 0.35f));
	}
}

void LevelBuilder::DrawBrushEdges() const
{
	const Math::Vector3 camera = Render::GetCameraPosition();
	const Math::Vector4 color(0.02f, 0.02f, 0.02f, m_edgeOpacity);
	for (const auto& object : ObjectManager::GetInstance()->GetGameObjects())
	{
		if (!object->IsActive())
		{
			continue;
		}
		auto brush = object->GetComponentOfType<BrushComponent>();
		if (!brush || brush->IsHiddenInEditor() || (object->GetWorldMatrix().GetPosition() - camera).Length() > 200.0f)
		{
			continue;
		}
		for (size_t solid = 0; solid < brush->GetSolids().size(); solid++)
		{
			BrushComponent::DrawEdges(brush->GetWorldPolygons(solid), color, 1.0f);
		}
	}
}

std::string LevelBuilder::GetStepHint() const
{
	const bool noBrush = GetSelectedBrushObjects().empty();
	switch (m_tool)
	{
	case Tool::Object:
		return "Click a brush to select it  \xc2\xb7  Ctrl+click adds  \xc2\xb7  W / E / R move, rotate, scale  \xc2\xb7  F frames";
	case Tool::Vertex:
	case Tool::Edge:
		if (noBrush)
		{
			return std::string("Click a brush to edit its ") + (m_tool == Tool::Vertex ? "corners" : "edges");
		}
		return std::string("Click ") + (m_tool == Tool::Vertex ? "corners" : "edges") + ", Ctrl+click adds  \xc2\xb7  drag the gizmo  \xc2\xb7  W / E / R  \xc2\xb7  Esc clears";
	case Tool::Face:
		if (m_selectedFaces.empty())
		{
			return "Click a face  \xc2\xb7  double click selects the whole brush  \xc2\xb7  Alt+click paints the current texture";
		}
		return "Drag a selected face or the gizmo to move  \xc2\xb7  Shift+drag the gizmo extrudes  \xc2\xb7  click a texture in the panel to apply it  \xc2\xb7  Esc clears";
	case Tool::Shape:
	{
		const std::string name = Brush::GetShapeName(m_shape);
		if (m_drawState == DrawPhase::Footprint)
		{
			return IsSlabShape() ? "Release to place the " + name + "  \xc2\xb7  Esc cancels" : "Release to finish the footprint  \xc2\xb7  Esc cancels";
		}
		if (m_drawState == DrawPhase::Height)
		{
			return "Move the mouse for the height or type it (e.g. 0.25), click or Enter to finish  \xc2\xb7  Esc cancels";
		}
		if (IsSlabShape())
		{
			return m_roomFill ? "Click to " + std::string(m_shape == Brush::Shape::Floor ? "floor" : "cover") + " this room, or drag a footprint"
				: "Drag a footprint for the " + name + ", or click inside a room to fill it";
		}
		return "Drag to draw the footprint of the " + name + "  \xc2\xb7  T turns it  \xc2\xb7  PgUp / PgDn change the build height";
	}
	case Tool::Poly:
		if (m_polyPoints.empty())
		{
			return m_polyWalls ? "Click the first corner of the walls" : "Click the first corner of the outline";
		}
		return "Click the next corner  \xc2\xb7  click the first corner to close  \xc2\xb7  Enter finishes  \xc2\xb7  Backspace removes a corner";
	case Tool::Opening:
		switch (m_openingKind)
		{
		case OpeningKind::Door:   return "Click a wall to cut a " + FormatMeters(m_doorWidth) + " x " + FormatMeters(m_doorHeight) + " m door";
		case OpeningKind::Window: return "Click a wall to cut a " + FormatMeters(m_windowWidth) + " x " + FormatMeters(m_windowHeight) + " m window";
		default:                  return "Drag a rectangle on a wall, floor or roof to cut it out";
		}
	case Tool::Cut:
		if (!m_cutValid)
		{
			return "Point at a brush: the cut runs across the edge nearest the mouse";
		}
		return std::string("Click to cut") + (m_cutCount > 1 ? " into " + std::to_string(m_cutCount + 1) + " even pieces" : "") +
			"  \xc2\xb7  move toward another edge to turn the cut  \xc2\xb7  Shift: every piece of the object";
	default:
		return std::string();
	}
}

void LevelBuilder::DrawViewportOverlay()
{
	ImDrawList* drawList = ImGui::GetWindowDrawList();
	const Math::Vector2 position = Render::GetViewportPosition();
	const Math::Vector2 size = Render::GetViewportSizef();
	const ImU32 background = IM_COL32(18, 18, 22, 210);

	// What to do next, at the bottom of the viewport
	const std::string hint = std::string(ToolIcons[static_cast<int>(m_tool)]) + "  " + GetStepHint();
	const float wrap = std::max(200.0f, size.x - 60.0f);
	const ImVec2 textSize = ImGui::CalcTextSize(hint.c_str(), nullptr, false, wrap);
	const ImVec2 min(position.x + (size.x - textSize.x) * 0.5f - 12.0f, position.y + size.y - textSize.y - 26.0f);
	const ImVec2 max(min.x + textSize.x + 24.0f, min.y + textSize.y + 12.0f);
	drawList->AddRectFilled(min, max, background, 6.0f);
	drawList->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(min.x + 12.0f, min.y + 6.0f), IM_COL32(235, 235, 235, 255), hint.c_str(), nullptr, wrap);

	// Selected faces get a translucent fill, outlines alone read as edges. Faces are convex, so is their projection
	if (m_tool == Tool::Face)
	{
		drawList->PushClipRect(ImVec2(position.x, position.y), ImVec2(position.x + size.x, position.y + size.y), true);
		for (const FaceRef& face : m_selectedFaces)
		{
			std::vector<ImVec2> points;
			for (const Math::Vector3& vertex : GetFacePolygon(face))
			{
				ImVec2 screen;
				if (!ToScreen(vertex, screen))
				{
					points.clear();
					break;
				}
				points.push_back(screen);
			}
			if (points.size() >= 3)
			{
				drawList->AddConvexPolyFilled(points.data(), static_cast<int>(points.size()), IM_COL32(255, 150, 30, 70));
			}
		}
		drawList->PopClipRect();
	}

	// Hidden brushes are easy to forget, the badge says so
	if (m_hideAbove)
	{
		char badge[96];
		snprintf(badge, sizeof(badge), "\xef\x81\xb0  Hiding brushes above y %s  (H)", FormatMeters(m_baseHeight + HideAboveMargin).c_str());
		const ImVec2 badgeSize = ImGui::CalcTextSize(badge);
		const ImVec2 badgeMin(position.x + 10.0f, position.y + 10.0f);
		drawList->AddRectFilled(badgeMin, ImVec2(badgeMin.x + badgeSize.x + 16.0f, badgeMin.y + badgeSize.y + 8.0f), background, 4.0f);
		drawList->AddText(ImVec2(badgeMin.x + 8.0f, badgeMin.y + 4.0f), AccentColor, badge);
	}

	// The size of what is being drawn, next to the cursor
	if (!m_measure.empty() && EditorUtils::IsCursorInViewport())
	{
		const ImVec2 mouse = ImGui::GetMousePos();
		const ImVec2 measureSize = ImGui::CalcTextSize(m_measure.c_str());
		const ImVec2 labelMin(mouse.x + 18.0f, mouse.y + 14.0f);
		drawList->AddRectFilled(labelMin, ImVec2(labelMin.x + measureSize.x + 12.0f, labelMin.y + measureSize.y + 6.0f), background, 4.0f);
		drawList->AddText(ImVec2(labelMin.x + 6.0f, labelMin.y + 3.0f), AccentColor, m_measure.c_str());
	}
}

void LevelBuilder::Window()
{
	if (m_focusMode)
	{
		FocusWindows();
		return;
	}
	bool open = true;
	ImGui::SetNextWindowSize(ImVec2(380.0f, 760.0f), ImGuiCond_FirstUseEver);
	// Opaque, a floating panel showed the windows behind it through its text
	ImGui::SetNextWindowBgAlpha(1.0f);
	if (ImGui::Begin("Level Builder", &open))
	{
		ToolBar();
		PlacementSettings();
		ToolSettings();
		Palette();
	}
	ImGui::End();
	if (!open)
	{
		SetActive(false);
	}
}

void LevelBuilder::GetFocusViewportArea(ImVec2& position, ImVec2& size) const
{
	const ImGuiViewport* mainViewport = ImGui::GetMainViewport();
	position = ImVec2(mainViewport->WorkPos.x + FocusSettingsWidth, mainViewport->WorkPos.y + m_toolbarHeight);
	size = ImVec2(std::max(100.0f, mainViewport->WorkSize.x - FocusSettingsWidth - FocusPaletteWidth), std::max(100.0f, mainViewport->WorkSize.y - m_toolbarHeight));
}

void LevelBuilder::FocusWindows()
{
	// Fixed around the viewport, the editor's dock space shrinks to the area between them (GetFocusViewportArea),
	// so the docked viewport fits without changing the saved layout
	const ImGuiViewport* mainViewport = ImGui::GetMainViewport();
	const ImVec2 work = mainViewport->WorkPos;
	const ImVec2 workSize = mainViewport->WorkSize;
	const ImGuiWindowFlags fixed = ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking |
		ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus;
	auto place = [mainViewport](const ImVec2& position, const ImVec2& size)
	{
		ImGui::SetNextWindowPos(position);
		ImGui::SetNextWindowSize(size);
		ImGui::SetNextWindowViewport(mainViewport->ID);
		ImGui::SetNextWindowBgAlpha(1.0f);
	};

	// Height 0 fits the toolbar to its rows, it wraps on narrow windows
	place(work, ImVec2(workSize.x, 0.0f));
	if (ImGui::Begin("##LevelBuilderToolbar", nullptr, fixed | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
	{
		FocusToolBar();
	}
	m_toolbarHeight = ImGui::GetWindowHeight();
	ImGui::End();
	if (!m_active)
	{
		return; // closed from the toolbar
	}

	const float top = work.y + m_toolbarHeight;
	const float height = std::max(100.0f, workSize.y - m_toolbarHeight);
	const int toolIndex = static_cast<int>(m_tool);
	place(ImVec2(work.x, top), ImVec2(FocusSettingsWidth, height));
	const std::string settingsTitle = std::string(ToolNames[toolIndex]) + "###LevelBuilderSettings";
	if (ImGui::Begin(settingsTitle.c_str(), nullptr, fixed))
	{
		ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
		//ImGui::TextWrapped("%s", ToolHelp[toolIndex]);
		ImGui::PopStyleColor();
		ToolSettings();
	}
	ImGui::End();

	place(ImVec2(work.x + workSize.x - FocusPaletteWidth, top), ImVec2(FocusPaletteWidth, height));
	if (ImGui::Begin("Textures###LevelBuilderTextures", nullptr, fixed))
	{
		Palette();
	}
	ImGui::End();

	// A floating viewport is placed directly
	const ImGuiWindow* viewport = ImGui::FindWindowByName("Viewport");
	if (viewport && viewport->DockId == 0)
	{
		ImVec2 position, size;
		GetFocusViewportArea(position, size);
		ImGui::SetWindowPos("Viewport", position);
		ImGui::SetWindowSize("Viewport", size);
	}
}

void LevelBuilder::FocusToolBar()
{
	// Groups go on the same row while they fit
	auto next = [](float width)
	{
		ImGui::SameLine(0.0f, 18.0f);
		if (ImGui::GetContentRegionAvail().x < width)
		{
			ImGui::NewLine();
		}
	};
	const ImVec2 tileSize(66.0f, 46.0f);
	for (int i = 0; i < static_cast<int>(Tool::Num); i++)
	{
		if (i == 4)
		{
			// Edit modes, then creation tools
			next(tileSize.x * 4.0f);
		}
		else if (i > 0)
		{
			ImGui::SameLine();
		}
		ToolTile(static_cast<Tool>(i), tileSize);
	}

	const float labelWidth = 58.0f;
	const float controlWidth = 280.0f;
	next(labelWidth + controlWidth);
	// SameLine positions inside a group start at the group
	ImGui::BeginGroup();
	{
		ImGui::AlignTextToFramePadding();
		ImGui::TextUnformatted("Grid");
		ImGui::SetItemTooltip("Grid size in meters, [ ] or - + change it");
		ImGui::SameLine(labelWidth);
		GridButtons(controlWidth);
		ImGui::AlignTextToFramePadding();
		ImGui::TextUnformatted("Build at");
		ImGui::SetItemTooltip("Build height: where new brushes start when the cursor isn't over a surface.\nPage Up / Page Down move it one grid step");
		ImGui::SameLine(labelWidth);
		BuildHeightControls(controlWidth);
	}
	ImGui::EndGroup();

	next(100.0f);
	ImGui::BeginGroup();
	SnapToggles(false);
	ImGui::EndGroup();

	next(90.0f);
	ImGui::BeginGroup();
	ViewButton();
	if (ImGui::Button("\xef\x80\x8d Close"))
	{
		SetActive(false);
	}
	ImGui::SetItemTooltip("Close the level builder (Ctrl+B)");
	ImGui::EndGroup();
}

void LevelBuilder::ToolTile(Tool tool, const ImVec2& size)
{
	const int index = static_cast<int>(tool);
	if (Tile(ToolNames[index], ToolIcons[index], ToolKeys[index], m_tool == tool, size))
	{
		SetTool(tool);
	}
	ImGui::SetItemTooltip("%s  (%s)\n%s", ToolNames[index], ToolKeys[index], ToolHelp[index]);
}

void LevelBuilder::ToolBar()
{
	const float spacing = ImGui::GetStyle().ItemSpacing.x;
	const float height = 48.0f;
	ImGui::SeparatorText("Edit");
	const float selectWidth = (ImGui::GetContentRegionAvail().x - spacing * 3.0f) / 4.0f;
	for (int i = 0; i < 4; i++)
	{
		if (i > 0)
		{
			ImGui::SameLine();
		}
		ToolTile(static_cast<Tool>(i), ImVec2(selectWidth, height));
	}
	ImGui::SeparatorText("Create");
	const int createCount = static_cast<int>(Tool::Num) - 4;
	const float createWidth = (ImGui::GetContentRegionAvail().x - spacing * (createCount - 1)) / createCount;
	for (int i = 4; i < static_cast<int>(Tool::Num); i++)
	{
		if (i > 4)
		{
			ImGui::SameLine();
		}
		ToolTile(static_cast<Tool>(i), ImVec2(createWidth, height));
	}
}

void LevelBuilder::ToolSettings()
{
	switch (m_tool)
	{
	case Tool::Object:  SelectionSettings(); break;
	case Tool::Vertex:
	case Tool::Edge:    ElementSettings(); break;
	case Tool::Face:    ElementSettings(); FaceToolSettings(); break;
	case Tool::Shape:   ShapeToolSettings(); break;
	case Tool::Poly:    PolyToolSettings(); break;
	case Tool::Opening: OpeningToolSettings(); break;
	case Tool::Cut:     CutToolSettings(); break;
	default: break;
	}
}

void LevelBuilder::PlacementSettings()
{
	ImGui::SeparatorText("Grid and height");
	ImGui::AlignTextToFramePadding();
	ImGui::TextUnformatted("Grid");
	ImGui::SetItemTooltip("Grid size in meters, [ ] or - + change it");
	ImGui::SameLine(72.0f);
	GridButtons(ImGui::GetContentRegionAvail().x);

	// Where building starts when the cursor is not on a surface, so levels don't have to be built at y 0
	ImGui::AlignTextToFramePadding();
	ImGui::TextUnformatted("Build at");
	ImGui::SetItemTooltip("Build height: where new brushes start when the cursor isn't over a surface.\nPage Up / Page Down move it one grid step");
	ImGui::SameLine(72.0f);
	BuildHeightControls(ImGui::GetContentRegionAvail().x);

	SnapToggles(true);
	ImGui::SameLine();
	ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize("\xef\x81\xae View").x - ImGui::GetStyle().FramePadding.x * 2.0f));
	ViewButton();
}

void LevelBuilder::GridButtons(float width)
{
	// The same steps as [ and ]
	static const char* labels[] = { "1/16", "1/8", "1/4", "1/2", "1", "2", "4", "8" };
	const int clicked = Segmented(labels, GridSizeCount, m_gridIndex, width);
	if (clicked >= 0)
	{
		m_gridIndex = clicked;
	}
}

void LevelBuilder::BuildHeightControls(float width)
{
	const float buttonWidth = ImGui::GetFrameHeight();
	ImGui::SetNextItemWidth(width - buttonWidth * 4.0f - ImGui::GetStyle().ItemSpacing.x * 4.0f);
	ImGui::DragFloat("##BaseHeight", &m_baseHeight, GetGridSize() * 0.25f, -10000.0f, 10000.0f, "y %.2f m");
	ImGui::SameLine();
	if (ImGui::Button("\xef\x81\xb8##BaseDown", ImVec2(buttonWidth, 0.0f)))
	{
		m_baseHeight -= GetGridSize();
	}
	ImGui::SetItemTooltip("One grid step down (Page Down)");
	ImGui::SameLine();
	if (ImGui::Button("\xef\x81\xb7##BaseUp", ImVec2(buttonWidth, 0.0f)))
	{
		m_baseHeight += GetGridSize();
	}
	ImGui::SetItemTooltip("One grid step up (Page Up)");
	ImGui::SameLine();
	if (ImGui::Button("\xef\x81\xa2##OnTop", ImVec2(buttonWidth, 0.0f)))
	{
		float top = -FLT_MAX;
		for (GameObject* object : GetSelectedBrushObjects())
		{
			Math::Vector3 min, max;
			if (GetWorldBounds(object->GetComponentOfType<BrushComponent>().get(), min, max))
			{
				top = std::max(top, max.y);
			}
		}
		if (top > -FLT_MAX)
		{
			// Bounds come from transformed planes, 5.000004 would show up in the field
			m_baseHeight = std::round(top * 1000.0f) / 1000.0f;
		}
	}
	ImGui::SetItemTooltip("Build on top of the selection: the height goes to the top of the selected brushes,\ne.g. to start the next story");
	ImGui::SameLine();
	if (ImGui::Button("\xef\x83\xa2##ResetHeight", ImVec2(buttonWidth, 0.0f)))
	{
		m_baseHeight = 0.0f;
	}
	ImGui::SetItemTooltip("Back to 0");
}

void LevelBuilder::SnapToggles(bool sideBySide)
{
	ImGui::Checkbox("Surfaces", &m_buildOnSurfaces);
	ImGui::SetItemTooltip("Snap to surfaces: start drawing on top of the brush, mesh or terrain under the cursor.\nOff: always draw at the height above");
	if (sideBySide)
	{
		ImGui::SameLine();
	}
	ImGui::Checkbox("Corners", &m_snapToCorners);
	ImGui::SetItemTooltip("Snap to corners: points near a brush corner snap onto it (an orange ring shows it),\nso floors and ceilings line up with walls that are off the grid");
}

void LevelBuilder::ViewButton()
{
	if (ImGui::Button("\xef\x81\xae View"))
	{
		ImGui::OpenPopup("LevelBuilderView");
	}
	ImGui::SetItemTooltip("Grid and edge display, focus mode");
	if (ImGui::BeginPopup("LevelBuilderView"))
	{
		ImGui::Checkbox("Focus mode", &m_focusMode);
		ImGui::SetItemTooltip("Only the level builder and the viewport are shown while building, with the tools at the top,\nthe tool settings on the left and the textures on the right. The other editor panels come back\nwhen the level builder closes. Off: the level builder is one panel next to the others");
		ImGui::SetNextItemWidth(140.0f);
		ImGui::SliderFloat("Grid opacity", &m_gridOpacity, 0.05f, 1.0f, "%.2f");
		bool hideAbove = m_hideAbove;
		if (ImGui::Checkbox("Hide above build height (H)", &hideAbove))
		{
			SetHideAbove(hideAbove);
		}
		ImGui::SetItemTooltip("Hides brushes that start more than %.0f m above the build height, such as ceilings and upper stories,\nso you can work inside rooms. Clicks go through them. Lighting bakes wait while anything is hidden", HideAboveMargin);
		ImGui::Checkbox("Show brush edges", &m_showEdges);
		ImGui::BeginDisabled(!m_showEdges);
		ImGui::SetNextItemWidth(140.0f);
		ImGui::SliderFloat("Edge opacity", &m_edgeOpacity, 0.05f, 1.0f, "%.2f");
		ImGui::EndDisabled();
		ImGui::EndPopup();
	}
}

void LevelBuilder::ShapeToolSettings()
{
	ImGui::SeparatorText("Shape");
	const int perRow = 5;
	const float spacing = ImGui::GetStyle().ItemSpacing.x;
	const float width = (ImGui::GetContentRegionAvail().x - spacing * (perRow - 1)) / perRow;
	for (int i = 0; i < static_cast<int>(std::size(ShapeOrder)); i++)
	{
		if (i % perRow != 0)
		{
			ImGui::SameLine();
		}
		const Brush::Shape shape = ShapeOrder[i];
		if (Tile(Brush::GetShapeName(shape), nullptr, nullptr, m_shape == shape, ImVec2(width, 50.0f), static_cast<int>(shape)))
		{
			m_shape = shape;
			m_drawState = DrawPhase::Idle;
		}
		ImGui::SetItemTooltip("%s\n%s", Brush::GetShapeName(shape), GetShapeHelp(shape));
	}

	ImGui::Spacing();
	if (IsSlabShape())
	{
		PropertyLabel("Thickness");
		ImGui::DragFloat("##SlabThickness", &m_slabThickness, 0.01f, 0.01f, 5.0f, "%.2f m");
		if (m_shape == Brush::Shape::Ceiling)
		{
			PropertyLabel("Room height");
			ImGui::DragFloat("##RoomHeight", &m_wallHeight, GetGridSize(), 0.05f, 100.0f, "%.2f m");
			ImGui::SetItemTooltip("Ceilings rest on the walls under them. Without walls they go this high above the floor");
		}
		ImGui::TextDisabled(m_shape == Brush::Shape::Floor ? "Click inside a room to floor it wall to wall." : "Click inside a room to put a ceiling on its walls.");
		return;
	}
	PropertyLabel("Shape height");
	ImGui::DragFloat("##ShapeHeight", m_drawState == DrawPhase::Height ? &m_currentHeight : &m_drawHeight, GetGridSize(), -100.0f, 100.0f, "%.2f m");
	ImGui::SetItemTooltip("Starting height while drawing, the mouse changes it");
	if (m_shape == Brush::Shape::Ramp || m_shape == Brush::Shape::Stairs || m_shape == Brush::Shape::Arch)
	{
		static const char* facings[] = { "+Z", "+X", "-Z", "-X" };
		PropertyLabel("Facing (T)");
		ImGui::Combo("##Facing", &m_shapeSettings.Facing, facings, 4);
		ImGui::SetItemTooltip("Direction ramps and stairs rise toward, arches span across it");
	}
	if (m_shape == Brush::Shape::Stairs)
	{
		PropertyLabel("Step height");
		ImGui::DragFloat("##StepHeight", &m_shapeSettings.StepHeight, 0.01f, 0.05f, 2.0f, "%.2f m");
	}
	if (m_shape == Brush::Shape::Cylinder || m_shape == Brush::Shape::Arch)
	{
		PropertyLabel("Sides");
		ImGui::SliderInt("##Sides", &m_shapeSettings.Sides, m_shape == Brush::Shape::Arch ? 2 : 3, 48);
	}
	if (m_shape == Brush::Shape::Arch || m_shape == Brush::Shape::Room)
	{
		PropertyLabel("Wall thickness");
		ImGui::DragFloat("##Thickness", &m_shapeSettings.Thickness, 0.01f, 0.01f, 10.0f, "%.2f m");
	}
}

void LevelBuilder::PolyToolSettings()
{
	ImGui::SeparatorText("Poly");
	static const char* modes[] = { "\xef\x97\xae  Walls", "\xef\x83\x88  Solid outline" };
	const int clicked = Segmented(modes, 2, m_polyWalls ? 0 : 1);
	if (clicked >= 0)
	{
		m_polyWalls = clicked == 0;
	}
	ImGui::SetItemTooltip("Walls: connected walls along the clicked line.\nSolid outline: a closed outline extruded up, for L-shaped floors and platforms (may be concave)");
	if (m_polyWalls)
	{
		PropertyLabel("Wall height");
		ImGui::DragFloat("##WallHeight", &m_wallHeight, GetGridSize(), 0.05f, 100.0f, "%.2f m");
		PropertyLabel("Thickness");
		ImGui::DragFloat("##WallThickness", &m_wallThickness, 0.01f, 0.01f, 10.0f, "%.2f m");
		static const char* alignments[] = { "Center", "Left", "Right" };
		PropertyLabel("Alignment");
		ImGui::Combo("##Alignment", &m_wallAlignment, alignments, 3);
		ImGui::SetItemTooltip("Which side of the clicked line the wall is on");
	}
	else
	{
		PropertyLabel("Height");
		ImGui::DragFloat("##PolyHeight", &m_polyShapeHeight, GetGridSize(), -100.0f, 100.0f, "%.2f m");
		ImGui::SetItemTooltip("Negative goes down from the clicked height, e.g. a floor whose top is where you click");
	}
	if (!m_polyPoints.empty())
	{
		ImGui::Text("%zu corners", m_polyPoints.size());
		ImGui::SameLine();
		if (ImGui::Button("\xef\x80\x8c Finish") && m_polyPoints.size() >= (m_polyWalls ? 2u : 3u))
		{
			FinishPoly(!m_polyWalls);
		}
		ImGui::SetItemTooltip("Enter");
		if (m_polyWalls)
		{
			ImGui::SameLine();
			if (ImGui::Button("\xef\x97\xae Close") && m_polyPoints.size() >= 3)
			{
				FinishPoly(true);
			}
			ImGui::SetItemTooltip("Connects the last corner to the first one");
		}
		ImGui::SameLine();
		if (ImGui::Button("\xef\x80\x8d Cancel"))
		{
			m_polyPoints.clear();
		}
		ImGui::SetItemTooltip("Esc");
	}
}

void LevelBuilder::OpeningToolSettings()
{
	ImGui::SeparatorText("Opening");
	static const char* kinds[] = { "\xef\x94\xab  Door", "\xef\x8b\x90  Window", "\xef\x97\x8b  Rectangle" };
	const int clicked = Segmented(kinds, 3, static_cast<int>(m_openingKind));
	if (clicked >= 0)
	{
		m_openingKind = static_cast<OpeningKind>(clicked);
	}
	switch (m_openingKind)
	{
	case OpeningKind::Door:
		PropertyLabel("Width");
		ImGui::DragFloat("##DoorWidth", &m_doorWidth, 0.05f, 0.1f, 20.0f, "%.2f m");
		PropertyLabel("Height");
		ImGui::DragFloat("##DoorHeight", &m_doorHeight, 0.05f, 0.1f, 20.0f, "%.2f m");
		ImGui::TextDisabled("Doors start at the bottom of the wall.");
		break;
	case OpeningKind::Window:
		PropertyLabel("Width");
		ImGui::DragFloat("##WindowWidth", &m_windowWidth, 0.05f, 0.1f, 20.0f, "%.2f m");
		PropertyLabel("Height");
		ImGui::DragFloat("##WindowHeight", &m_windowHeight, 0.05f, 0.1f, 20.0f, "%.2f m");
		PropertyLabel("Sill height");
		ImGui::DragFloat("##WindowSill", &m_windowSill, 0.05f, 0.0f, 20.0f, "%.2f m");
		ImGui::SetItemTooltip("Height of the window above the bottom of the wall");
		break;
	default:
		ImGui::TextDisabled("Drag on a face, the corners snap to the grid.");
		break;
	}
}

void LevelBuilder::ElementSettings()
{
	ImGui::SeparatorText(m_tool == Tool::Vertex ? "Vertices" : m_tool == Tool::Edge ? "Edges" : "Faces");
	static const char* operations[] = { "\xef\x82\xb2  Move (W)", "\xef\x8b\xb1  Rotate (E)", "\xef\x90\xa4  Scale (R)" };
	const int clicked = Segmented(operations, 3, m_elementOperation);
	if (clicked >= 0)
	{
		m_elementOperation = clicked;
	}
	if (GetSelectedBrushObjects().empty() && m_tool != Tool::Face)
	{
		ImGui::TextDisabled("Click a brush to edit its %s.", m_tool == Tool::Vertex ? "corners" : "edges");
	}
	if (m_tool == Tool::Face)
	{
		ImGui::BeginDisabled(m_selectedFaces.empty());
		if (ImGui::Button("\xef\x81\xa2  Extrude", ImVec2(-1.0f, 0.0f)))
		{
			ExtrudeSelectedFaces(GetGridSize());
		}
		ImGui::EndDisabled();
		ImGui::SetItemTooltip("Pulls a new piece out of each selected face, one grid step. Shift+drag the gizmo does it too");
	}
}

void LevelBuilder::SelectionSettings()
{
	const std::vector<GameObject*> objects = GetSelectedBrushObjects();
	ImGui::SeparatorText("Selection");
	if (objects.empty())
	{
		ImGui::TextDisabled("Click a brush to select it.");
		return;
	}
	ImGui::Text("%zu brush%s selected", objects.size(), objects.size() == 1 ? "" : "es");
	const float spacing = ImGui::GetStyle().ItemSpacing.x;
	const float width = (ImGui::GetContentRegionAvail().x - spacing * 2.0f) / 3.0f;
	if (ImGui::Button("\xef\x83\x84  Carve", ImVec2(width, 0.0f)))
	{
		Carve();
	}
	ImGui::SetItemTooltip("Cuts the selected brushes out of every brush they overlap (Ctrl+Shift+C).\nThe Opening tool cuts doors and windows directly");
	ImGui::SameLine();
	if (ImGui::Button("\xef\x92\x9e  Hollow", ImVec2(width, 0.0f)))
	{
		HollowSelection();
	}
	ImGui::SetItemTooltip("Turns solid brushes into walls, floor and ceiling of the thickness on the right (Ctrl+H)");
	ImGui::SameLine();
	ImGui::SetNextItemWidth(width);
	ImGui::DragFloat("##HollowThickness", &m_hollowThickness, 0.01f, 0.01f, 10.0f, "wall %.2f m");
	ImGui::SetItemTooltip("Wall thickness for Hollow");
	if (ImGui::Button("\xef\x89\x87  Merge", ImVec2(width, 0.0f)))
	{
		MergeSelection();
	}
	ImGui::SetItemTooltip("Puts the selected brushes into one object");
	ImGui::SameLine();
	if (ImGui::Button("\xef\x97\xbd  Group", ImVec2(width, 0.0f)))
	{
		GroupSelection();
	}
	ImGui::SetItemTooltip("Parents the selection to a new object, it can be made a prefab (Ctrl+G)");
	ImGui::SameLine();
	if (ImGui::Button("\xef\x96\xaa  Paint", ImVec2(width, 0.0f)))
	{
		PaintSelection();
	}
	ImGui::SetItemTooltip("Puts the current texture on every face of the selection");

	// Floors and ceilings for walls that are already there
	const float halfWidth = (ImGui::GetContentRegionAvail().x - spacing) * 0.5f;
	if (Tile("Add floor", nullptr, nullptr, false, ImVec2(halfWidth, 46.0f), static_cast<int>(Brush::Shape::Floor)))
	{
		CapSelection(true, false);
	}
	ImGui::SetItemTooltip("A floor slab under the selection, covering it to the outside of the walls");
	ImGui::SameLine();
	if (Tile("Add ceiling", nullptr, nullptr, false, ImVec2(halfWidth, 46.0f), static_cast<int>(Brush::Shape::Ceiling)))
	{
		CapSelection(false, true);
	}
	ImGui::SetItemTooltip("A ceiling slab on top of the selection, covering it to the outside of the walls");
}

void LevelBuilder::CapSelection(bool floor, bool ceiling)
{
	Math::Vector3 min(FLT_MAX, FLT_MAX, FLT_MAX);
	Math::Vector3 max(-FLT_MAX, -FLT_MAX, -FLT_MAX);
	std::vector<Math::Vector3> corners;
	std::vector<Polygon2> walls;
	for (GameObject* object : GetSelectedBrushObjects())
	{
		BrushComponent* brush = object->GetComponentOfType<BrushComponent>().get();
		Math::Vector3 objectMin, objectMax;
		if (GetWorldBounds(brush, objectMin, objectMax))
		{
			min = Math::Vector3(std::min(min.x, objectMin.x), std::min(min.y, objectMin.y), std::min(min.z, objectMin.z));
			max = Math::Vector3(std::max(max.x, objectMax.x), std::max(max.y, objectMax.y), std::max(max.z, objectMax.z));
			const std::vector<Math::Vector3> vertices = GetWorldVertices(brush);
			corners.insert(corners.end(), vertices.begin(), vertices.end());
			for (size_t solid = 0; solid < brush->GetSolids().size(); solid++)
			{
				Polygon2 footprint = GetFootprint(brush->GetWorldSolid(solid));
				if (!IsSliver(footprint))
				{
					walls.push_back(std::move(footprint));
				}
			}
		}
	}
	if (min.x > max.x || corners.size() < 3)
	{
		Logger::Warning("Select the walls to put a floor or ceiling on first");
		return;
	}
	// The space the walls enclose plus the walls, so concave rooms keep their shape. Walls that enclose nothing (an
	// open U) get the outline around them seen from above
	std::vector<std::vector<Math::Vector3>> pieces;
	std::vector<Polygon2> area = FindEnclosedPieces(walls, { min.x - 0.5, min.z - 0.5 }, { max.x + 0.5, max.z + 0.5 }, nullptr);
	if (!area.empty())
	{
		for (const Polygon2& wall : walls)
		{
			for (const Polygon2& added : SubtractAll({ wall }, area))
			{
				if (!IsSliver(added))
				{
					area.push_back(added);
				}
			}
		}
		pieces = ToSlabPieces(area, 0.0f);
	}
	else
	{
		pieces = { ConvexHull2D(corners) };
	}
	auto build = [&](float bottom, float top)
	{
		std::vector<Brush::Solid> solids;
		for (const auto& piece : pieces)
		{
			Brush::Solid solid = Brush::CreatePrism(piece, bottom, top, GetNewSurface());
			if (Brush::Clean(solid))
			{
				solids.push_back(std::move(solid));
			}
		}
		return solids;
	};
	GameObject* created = nullptr;
	if (floor)
	{
		created = CreateBrushObject("Floor", build(min.y - m_slabThickness, min.y));
	}
	if (ceiling)
	{
		created = CreateBrushObject("Ceiling", build(max.y, max.y + m_slabThickness));
	}
	if (created)
	{
		Editor::GetInstance()->GetObjectSelector()->SetSelectedGameObject(created);
	}
}

void LevelBuilder::FaceToolSettings()
{
	ImGui::SeparatorText("Face texture");
	if (m_selectedFaces.empty())
	{
		ImGui::TextDisabled("Click a face to edit its texture.");
		return;
	}
	Brush::Face* first = GetFace(m_selectedFaces.front());
	if (!first)
	{
		return;
	}
	ImGui::Text("%zu face%s  \xc2\xb7  %s", m_selectedFaces.size(), m_selectedFaces.size() == 1 ? "" : "s", first->Surface.Material.empty() ? "Default grid" : first->Surface.Material.c_str());

	// The first face shows the values, a change sets that value on every selected face
	Brush::Surface surface = first->Surface;
	float scale[2] = { surface.Scale.x, surface.Scale.y };
	PropertyLabel("Repeat size");
	if (ImGui::DragFloat2("##FaceSize", scale, 0.01f, 0.01f, 1000.0f, "%.2f m"))
	{
		EditSelectedFaces([&scale](BrushComponent*, int, int, Brush::Surface& s) { s.Scale = Math::Vector2(scale[0], scale[1]); }, true);
	}
	ImGui::SetItemTooltip("World size of one texture repeat");
	float offset[2] = { surface.Offset.x, surface.Offset.y };
	PropertyLabel("Offset");
	if (ImGui::DragFloat2("##FaceOffset", offset, 0.005f, -100.0f, 100.0f, "%.3f"))
	{
		EditSelectedFaces([&offset](BrushComponent*, int, int, Brush::Surface& s) { s.Offset = Math::Vector2(offset[0], offset[1]); }, true);
	}
	float rotation = surface.Rotation;
	PropertyLabel("Rotation");
	if (ImGui::DragFloat("##FaceRotation", &rotation, 1.0f, -360.0f, 360.0f, "%.1f deg"))
	{
		EditSelectedFaces([rotation](BrushComponent*, int, int, Brush::Surface& s) { s.Rotation = rotation; }, true);
	}

	const float buttonWidth = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x * 3.0f) / 4.0f;
	if (ImGui::Button("\xef\x81\xa5 Fit", ImVec2(buttonWidth, 0.0f)))
	{
		EditSelectedFaces([](BrushComponent* brush, int solid, int face, Brush::Surface&) { brush->FitSurface(solid, face); }, false);
	}
	ImGui::SetItemTooltip("Stretches the texture once over each face, for doors, signs and posters");
	ImGui::SameLine();
	if (ImGui::Button("\xef\x83\xa2 Reset", ImVec2(buttonWidth, 0.0f)))
	{
		const float size = m_textureSize;
		EditSelectedFaces([size](BrushComponent*, int, int, Brush::Surface& s) { s.Scale = Math::Vector2(size, size); s.Offset = Math::Vector2(0.0f, 0.0f); s.Rotation = 0.0f; }, false);
	}
	ImGui::SetItemTooltip("Back to the default repeat size, no offset or rotation");
	ImGui::SameLine();
	if (ImGui::Button("\xef\x8b\xaa 90", ImVec2(buttonWidth, 0.0f)))
	{
		EditSelectedFaces([](BrushComponent*, int, int, Brush::Surface& s) { s.Rotation = std::fmod(s.Rotation - 90.0f, 360.0f); }, false);
	}
	ImGui::SetItemTooltip("Rotate the texture 90 degrees counterclockwise");
	ImGui::SameLine();
	if (ImGui::Button("\xef\x8b\xb9 90", ImVec2(buttonWidth, 0.0f)))
	{
		EditSelectedFaces([](BrushComponent*, int, int, Brush::Surface& s) { s.Rotation = std::fmod(s.Rotation + 90.0f, 360.0f); }, false);
	}
	ImGui::SetItemTooltip("Rotate the texture 90 degrees clockwise");
	if (ImGui::Button("\xef\x96\xaa  Apply current texture", ImVec2(-1.0f, 0.0f)))
	{
		SetSurfaceOnFaces(m_selectedFaces, m_surface);
	}
	ImGui::SetItemTooltip("Clicking a texture below also puts it on the selected faces");
}

void LevelBuilder::RefreshPalette()
{
	m_paletteDirty = false;
	m_paletteFiles.clear();
	BrushComponent::ClearSurfaceCache();
	std::set<std::string> files;
	const auto& textureExtensions = IOManager::GetResourceData<ResourceType::Texture>().SupportedExtensions;
	const std::string materialExtension = IOManager::GetResourceData<ResourceType::Material>().SpectralExtension;
	std::error_code error;
	for (auto it = std::filesystem::recursive_directory_iterator(IOManager::ProjectDirectory, std::filesystem::directory_options::skip_permission_denied, error);
		it != std::filesystem::recursive_directory_iterator(); it.increment(error))
	{
		if (error)
		{
			break;
		}
		if (!it->is_regular_file())
		{
			continue;
		}
		std::string extension = it->path().extension().string();
		std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		if (extension == materialExtension)
		{
			files.insert(it->path().filename().string());
		}
	}
	m_paletteFiles.push_back(std::string()); // the default grid
	m_paletteFiles.insert(m_paletteFiles.end(), files.begin(), files.end());
}

void LevelBuilder::Palette()
{
	ImGui::SeparatorText("Textures");
	if (m_paletteDirty)
	{
		RefreshPalette();
	}
	const float buttonWidth = ImGui::GetFrameHeight();
	ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 130.0f - buttonWidth - ImGui::GetStyle().ItemSpacing.x * 2.0f);
	if (ImGui::InputTextWithHint("##Filter", "\xef\x80\x82  Search textures", m_paletteFilter.InputBuf, IM_ARRAYSIZE(m_paletteFilter.InputBuf)))
	{
		m_paletteFilter.Build();
	}
	ImGui::SameLine();
	ImGui::SetNextItemWidth(130.0f);
	ImGui::DragFloat("##TextureSize", &m_textureSize, 0.05f, 0.05f, 100.0f, "repeat %.2f m");
	ImGui::SetItemTooltip("Repeat size on new brushes: world size of one texture repeat");
	ImGui::SameLine();
	if (ImGui::Button("\xef\x80\xa1##RefreshPalette", ImVec2(buttonWidth, 0.0f)))
	{
		m_paletteDirty = true;
	}
	ImGui::SetItemTooltip("Look for new textures and materials in the project");
	ImGui::TextDisabled("Current: %s  (click to use, drag onto a face)", m_surface.empty() ? "Default grid" : m_surface.c_str());

	if (ImGui::BeginChild("PaletteItems", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders))
	{
		const float spacing = ImGui::GetStyle().ItemSpacing.x;
		const int columns = std::max(1, static_cast<int>((ImGui::GetContentRegionAvail().x + spacing) / (m_thumbnailSize + spacing + 2.0f * ImGui::GetStyle().FramePadding.x)));
		int column = 0;
		const std::string materialExtension = IOManager::GetResourceData<ResourceType::Material>().SpectralExtension;
		for (size_t i = 0; i < m_paletteFiles.size(); i++)
		{
			const std::string& file = m_paletteFiles[i];
			const std::string label = file.empty() ? std::string("Default grid") : file;
			if (!m_paletteFilter.PassFilter(label.c_str()))
			{
				continue;
			}
			if (column > 0)
			{
				ImGui::SameLine();
			}
			column = (column + 1) % columns;

			ImGui::PushID(static_cast<int>(i));
			const ImVec2 size(m_thumbnailSize, m_thumbnailSize);
			// Textures are only loaded once they scroll into view
			ID3D11ShaderResourceView* view = nullptr;
			if (ImGui::IsRectVisible(ImVec2(size.x + 8.0f, size.y + 8.0f)))
			{
				if (file.empty() || std::filesystem::path(file).extension().string() == materialExtension)
				{
					auto material = file.empty() ? BrushComponent::GetSurfaceMaterial(file) : ResourceManager::GetInstance()->GetResource<DefaultMaterial>(file, true);
					if (material)
					{
						if (auto thumbnail = ThumbnailManager::GetThumbnail(material.get()))
						{
							view = thumbnail->GetSRV();
						}
					}
				}
				else if (auto texture = ResourceManager::GetInstance()->GetResource<Texture>(file, true))
				{
					view = texture->GetResourceView().Get();
				}
			}
			const bool clicked = view ? ImGui::ImageButton("##Thumbnail", (ImTextureID)view, size) : ImGui::Button(label.substr(0, 8).c_str(), ImVec2(size.x + 2.0f * ImGui::GetStyle().FramePadding.x, size.y + 2.0f * ImGui::GetStyle().FramePadding.y));
			{
				// The name on a dark band at the bottom, spheres of similar colors are hard to tell apart
				ImDrawList* drawList = ImGui::GetWindowDrawList();
				const ImVec2 itemMin = ImGui::GetItemRectMin();
				const ImVec2 itemMax = ImGui::GetItemRectMax();
				std::string name = std::filesystem::path(label).stem().string();
				// Shortened with ".." to fit, the tooltip has the whole name
				const float room = itemMax.x - itemMin.x - 6.0f;
				if (ImGui::CalcTextSize(name.c_str()).x > room)
				{
					while (name.size() > 1 && ImGui::CalcTextSize((name + "..").c_str()).x > room)
					{
						name.pop_back();
					}
					name += "..";
				}
				const float lineHeight = ImGui::GetTextLineHeight();
				drawList->AddRectFilled(ImVec2(itemMin.x, itemMax.y - lineHeight - 2.0f), itemMax, IM_COL32(0, 0, 0, 170));
				drawList->PushClipRect(itemMin, itemMax, true);
				drawList->AddText(ImVec2(itemMin.x + 3.0f, itemMax.y - lineHeight - 1.0f), IM_COL32(230, 230, 230, 255), name.c_str());
				drawList->PopClipRect();
			}
			if (file == m_surface)
			{
				ImGui::GetWindowDrawList()->AddRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), IM_COL32(255, 170, 40, 255), 0.0f, 0, 3.0f);
			}
			ImGui::SetItemTooltip("%s", label.c_str());
			if (clicked)
			{
				m_surface = file;
				// Picking a texture with faces selected puts it on them, like in Hammer
				if (m_tool == Tool::Face && !m_selectedFaces.empty())
				{
					SetSurfaceOnFaces(m_selectedFaces, m_surface);
				}
			}
			// Palette entries can be dragged on faces in the viewport like assets
			if (ImGui::BeginDragDropSource())
			{
				ImGui::SetDragDropPayload("BRUSH_SURFACE", file.c_str(), file.size() + 1);
				ImGui::Text("%s", label.c_str());
				ImGui::EndDragDropSource();
			}
			ImGui::PopID();
		}
	}
	ImGui::EndChild();
}

void LevelBuilder::SetHideAbove(bool hide)
{
	m_hideAbove = hide;
	if (!hide)
	{
		return;
	}
	// A hidden brush that stays selected keeps its gizmo, which then takes clicks meant for what is below it
	ObjectSelector* selector = Editor::GetInstance()->GetObjectSelector();
	for (GameObject* object : GetSelectedBrushObjects())
	{
		Math::Vector3 min, max;
		if (GetWorldBounds(object->GetComponentOfType<BrushComponent>().get(), min, max) && min.y >= m_baseHeight + HideAboveMargin)
		{
			selector->RemoveSelectedGameObject(object);
		}
	}
}

void LevelBuilder::LogState() const
{
	Logger::Warning("STATE tool {} grid {} base height {} build on surfaces {} surface '{}' selected faces {} vertices {} edges {}",
		ToolNames[static_cast<int>(m_tool)], GetGridSize(), m_baseHeight, m_buildOnSurfaces, m_surface, m_selectedFaces.size(), m_selectedVertices.size(), m_selectedEdges.size());
	for (GameObject* object : GetSelectedBrushObjects())
	{
		Logger::Warning("STATE selected {}", object->GetName());
	}
	for (const auto& object : ObjectManager::GetInstance()->GetGameObjects())
	{
		auto brush = object->GetComponentOfType<BrushComponent>();
		Math::Vector3 min, max;
		if (brush && GetWorldBounds(brush.get(), min, max))
		{
			Logger::Warning("STATE brush '{}' solids {} min ({:.3f} {:.3f} {:.3f}) max ({:.3f} {:.3f} {:.3f}){}", object->GetName(), brush->GetSolids().size(),
				min.x, min.y, min.z, max.x, max.y, max.z, object->GetParent() ? " parent '" + object->GetParent()->GetName() + "'" : std::string());
			// Every solid of small brushes, to check cuts and edits
			for (size_t solid = 0; solid < brush->GetSolids().size() && brush->GetSolids().size() <= 16; solid++)
			{
				Math::Vector3 solidMin, solidMax;
				if (Brush::GetBounds(brush->GetWorldSolid(solid), solidMin, solidMax))
				{
					Logger::Warning("STATE   solid {} min ({:.3f} {:.3f} {:.3f}) max ({:.3f} {:.3f} {:.3f})", solid, solidMin.x, solidMin.y, solidMin.z, solidMax.x, solidMax.y, solidMax.z);
				}
			}
		}
	}
}

void LevelBuilder::UpdateSelfTest()
{
	static const bool enabled = std::find(IOManager::LaunchArguments.begin(), IOManager::LaunchArguments.end(), "-levelbuildertest") != IOManager::LaunchArguments.end();
	if (!enabled)
	{
		return;
	}
	static int frame = 0;
	static int failures = 0;
	frame++;

	auto check = [](bool condition, const std::string& description)
	{
		if (condition) Logger::Info("LEVELBUILDERTEST PASS: {}", description);
		else { failures++; Logger::Error("LEVELBUILDERTEST FAIL: {}", description); }
	};
	auto isNear = [](float a, float b) { return std::abs(a - b) < 1e-2f * std::max(1.0f, std::abs(b)); };
	auto brushOf = [](const std::string& name) -> BrushComponent*
	{
		GameObject* object = ObjectManager::GetInstance()->FindGameObject(name);
		return object ? object->GetComponentOfType<BrushComponent>().get() : nullptr;
	};
	auto worldVolume = [](BrushComponent* brush)
	{
		float volume = 0.0f;
		for (size_t i = 0; i < brush->GetSolids().size(); i++) volume += Brush::GetVolume(brush->GetWorldSolid(i));
		return volume;
	};
	auto findFace = [](BrushComponent* brush, unsigned long long id, const Math::Vector3& normal, float distance) -> FaceRef
	{
		for (size_t s = 0; s < brush->GetSolids().size(); s++)
		{
			const Brush::Solid world = brush->GetWorldSolid(s);
			for (const Brush::Polygon& polygon : brush->GetWorldPolygons(s))
			{
				const Brush::Face& face = world.Faces[polygon.FaceIndex];
				if (face.Normal.Dot(normal) > 0.999f && std::abs(face.Distance - distance) < 1e-3f)
				{
					return FaceRef{ id, static_cast<int>(s), polygon.FaceIndex };
				}
			}
		}
		return FaceRef();
	};
	ObjectSelector* selector = Editor::GetInstance()->GetObjectSelector();
	if (frame > 40)
	{
		// The viewport can be small or behind other windows in a test layout, the showcase is for looking at it
		ImGui::SetWindowPos("Viewport", ImVec2(420.0f, 60.0f));
		ImGui::SetWindowSize("Viewport", ImVec2(1480.0f, 960.0f));
		ImGui::SetWindowFocus("Viewport");
		DrawWorkGrid(Math::Vector3(1006.0f, 0.0f, 0.0f));
	}

	// Far from the scene so nothing in it is carved
	if (frame == 30)
	{
		SetActive(true);
		check(IsActive(), "level builder opened");

		m_shape = Brush::Shape::Block;
		m_drawStart = Math::Vector3(1000, 0, 0);
		m_drawEnd = Math::Vector3(1004, 0, 2);
		GameObject* block = CreateBrushObject("LevelTestBlock", BuildShapeSolids(3.0f));
		check(block && brushOf("LevelTestBlock") && brushOf("LevelTestBlock")->GetSolids().size() == 1, "block drawn");
		Math::Vector3 min, max;
		check(block && GetWorldBounds(brushOf("LevelTestBlock"), min, max) && isNear(min.x, 1000) && isNear(max.x, 1004) && isNear(max.y, 3) && isNear(max.z, 2), "block is where it was drawn");

		for (int i = 0; i < static_cast<int>(Brush::Shape::Num); i++)
		{
			m_shape = static_cast<Brush::Shape>(i);
			check(!BuildShapeSolids(3.0f).empty(), std::string("shape builds: ") + Brush::GetShapeName(m_shape));
		}

		// Loop cut: a 4 m wall cut at x 1002 becomes two solids with the same volume, a separated cut makes an object
		{
			GameObject* wall = CreateBrushObject("LevelTestCut", { Brush::CreateBox(Math::Vector3(1000, 0, 30), Math::Vector3(1004, 3, 30.25f), Brush::Surface()) });
			const bool cut = wall && ApplyCut(wall, { 0 }, Math::Vector3(1, 0, 0), { 1002.0f }, false);
			BrushComponent* cutBrush = brushOf("LevelTestCut");
			check(cut && cutBrush && cutBrush->GetSolids().size() == 2 && isNear(worldVolume(cutBrush), 3.0f), "loop cut splits a wall in two");
			const bool separated = wall && ApplyCut(wall, { 1 }, Math::Vector3(1, 0, 0), { 1003.0f }, true);
			const auto pieces = ObjectManager::GetInstance()->FindGameObjectsWithPrefix("LevelTestCut");
			check(separated && pieces.size() == 2 && cutBrush->GetSolids().size() == 2, "loop cut can separate the piece into its own object");
			check(!ApplyCut(wall, { 0 }, Math::Vector3(1, 0, 0), { 900.0f }, false), "a cut outside the brush does nothing");
			for (GameObject* piece : pieces)
			{
				ObjectManager::GetInstance()->Destroy(piece);
			}
		}

		// Base height: with nothing under the cursor building starts at the base height
		m_baseHeight = 5.0f;
		m_buildOnSurfaces = false;
		Math::Vector3 placed;
		check(GetCursorPlacement(Math::Vector3(1000.3f, 50, 0.2f), Math::Vector3(0, -1, 0), placed) && isNear(placed.y, 5.0f) && isNear(placed.x, 1000.5f), "building starts at the base height");
		m_buildOnSurfaces = true;
		check(GetCursorPlacement(Math::Vector3(1001, 50, 1), Math::Vector3(0, -1, 0), placed) && isNear(placed.y, 3.0f), "building on surfaces starts on the brush top");
		m_baseHeight = 0.0f;

		m_wallThickness = 0.25f;
		m_wallHeight = 3.0f;
		m_wallAlignment = 0;
		m_polyWalls = true;
		m_polyPoints = { Math::Vector3(1010, 0, 0), Math::Vector3(1016, 0, 0), Math::Vector3(1016, 0, 6), Math::Vector3(1010, 0, 6) };
		const auto walls = BuildWallSolids(m_polyPoints, true);
		float volume = 0.0f;
		for (const auto& solid : walls) volume += Brush::GetVolume(solid);
		// Mitered corners leave no gaps and no overlaps: 6.25^2 - 5.75^2 times the height
		check(walls.size() == 4 && isNear(volume, 18.0f), "closed wall loop with mitered corners, volume " + std::to_string(volume));
		FinishPoly(true);
		check(brushOf("Room Walls") != nullptr, "walls created");

		m_shape = Brush::Shape::Block;
		m_drawStart = Math::Vector3(1012, 0, -1);
		m_drawEnd = Math::Vector3(1013, 0, 1);
		GameObject* door = CreateBrushObject("LevelTestDoor", BuildShapeSolids(2.0f));
		selector->SetSelectedGameObject(door);
		Carve();
		BrushComponent* carved = brushOf("Room Walls");
		check(ObjectManager::GetInstance()->FindGameObject("LevelTestDoor") == nullptr, "cutter is used up");
		check(carved && carved->GetSolids().size() == 6, "door split one wall into three pieces (" + std::to_string(carved ? carved->GetSolids().size() : 0) + " solids)");
		check(carved && isNear(worldVolume(carved), 17.5f), "door removed 1 x 2 x 0.25");
	}
	else if (frame == 32)
	{
		Editor::GetInstance()->UndoLast();
		BrushComponent* walls = brushOf("Room Walls");
		check(walls && walls->GetSolids().size() == 4, "undo restores the walls");
		check(ObjectManager::GetInstance()->FindGameObject("LevelTestDoor") != nullptr, "undo restores the cutter");
		if (GameObject* door = ObjectManager::GetInstance()->FindGameObject("LevelTestDoor")) ObjectManager::GetInstance()->Destroy(door);

		// Opening tool: a window cut into the back wall (z = 6, facing +z) and a door into the side wall (x = 1016)
		GameObject* wallsObject = ObjectManager::GetInstance()->FindGameObject("Room Walls");
		if (walls)
		{
			const FaceRef back = findFace(walls, wallsObject->GetId(), Math::Vector3(0, 0, 1), 6.125f);
			check(back.Solid >= 0, "back wall face found");
			Math::Vector3 u, v;
			GetOpeningAxes(Math::Vector3(0, 0, 1), u, v);
			const float s = Math::Vector3(1013, 0, 6).Dot(u);
			check(CutOpening(back, s - 0.75f, s + 0.75f, 1.0f, 2.0f), "window cut");
			walls = brushOf("Room Walls");
			check(isNear(worldVolume(walls), 18.0f - 1.5f * 1.0f * 0.25f), "window removed 1.5 x 1 x 0.25, volume " + std::to_string(worldVolume(walls)));

			const FaceRef side = findFace(walls, wallsObject->GetId(), Math::Vector3(1, 0, 0), 1016.125f);
			check(side.Solid >= 0, "side wall face found");
			GetOpeningAxes(Math::Vector3(1, 0, 0), u, v);
			const float sideS = Math::Vector3(1016, 0, 3).Dot(u);
			check(CutOpening(side, sideS - 0.5f, sideS + 0.5f, 0.0f, 2.25f), "door cut");
			walls = brushOf("Room Walls");
			check(isNear(worldVolume(walls), 18.0f - 0.375f - 2.25f * 0.25f), "door removed 1 x 2.25 x 0.25");
			// The opening only goes through the clicked wall, the wall on the far side is untouched
			const FaceRef farSide = findFace(walls, wallsObject->GetId(), Math::Vector3(-1, 0, 0), -1009.875f);
			check(farSide.Solid >= 0 && GetFacePolygon(farSide).size() == 4, "far wall is not cut");
		}
	}
	else if (frame == 34)
	{
		GameObject* wallsObject = ObjectManager::GetInstance()->FindGameObject("Room Walls");
		BrushComponent* walls = brushOf("Room Walls");
		if (walls)
		{
			// Save and load round trip
			const std::string json = Json(walls->SaveComponent()).ToString();
			rapidjson::Document document;
			document.Parse(json.c_str());
			BrushComponent loaded(wallsObject);
			loaded.LoadComponent(document);
			bool same = loaded.GetSolids().size() == walls->GetSolids().size();
			for (size_t s = 0; same && s < walls->GetSolids().size(); s++)
			{
				const auto& a = walls->GetSolids()[s].Faces;
				const auto& b = loaded.GetSolids()[s].Faces;
				same = a.size() == b.size();
				for (size_t f = 0; same && f < a.size(); f++)
				{
					same = a[f].Normal.Dot(b[f].Normal) > 0.9999f && std::abs(a[f].Distance - b[f].Distance) < 1e-4f && a[f].Surface == b[f].Surface;
				}
			}
			check(same, "brush saves and loads the same solids and surfaces");

			GameObject* duplicate = ObjectManager::GetInstance()->CreateObject("LevelTestDuplicate");
			EditorUtils::DuplicateGameObject(duplicate, wallsObject);
			auto duplicateBrush = duplicate->GetComponentOfType<BrushComponent>();
			check(duplicateBrush && duplicateBrush->GetSolids().size() == walls->GetSolids().size(), "duplicating copies the brush");
			ObjectManager::GetInstance()->Destroy(duplicate);
		}

		BrushComponent* block = brushOf("LevelTestBlock");
		GameObject* blockObject = ObjectManager::GetInstance()->FindGameObject("LevelTestBlock");
		if (block)
		{
			selector->SetSelectedGameObject(blockObject);

			// Edge mode: raising the +x top edge by a meter makes a sloped top
			m_tool = Tool::Edge;
			m_selectedEdges = { EdgeRef{ blockObject->GetId(), Math::Vector3(1004, 3, 0), Math::Vector3(1004, 3, 2) } };
			BeginElementDrag(false);
			ApplyElementDrag(Math::Matrix::MakeTranslation(Math::Vector3(0, 1, 0)));
			EndElementDrag();
			block = brushOf("LevelTestBlock");
			check(isNear(worldVolume(block), 24.0f + 4.0f), "moving an edge reshapes the brush, volume " + std::to_string(worldVolume(block)));
			check(m_selectedEdges.size() == 1 && isNear(m_selectedEdges[0].A.y, 4.0f), "the selected edge follows the move");
			Editor::GetInstance()->UndoLast();
			block = brushOf("LevelTestBlock");
			check(isNear(worldVolume(block), 24.0f), "undo restores the brush");

			// Vertex mode: moving one corner out keeps a valid convex brush
			m_tool = Tool::Vertex;
			m_selectedVertices = { VertexRef{ blockObject->GetId(), Math::Vector3(1000, 3, 0) } };
			BeginElementDrag(false);
			ApplyElementDrag(Math::Matrix::MakeTranslation(Math::Vector3(0, 1, 0)));
			EndElementDrag();
			block = brushOf("LevelTestBlock");
			check(block->GetSolids().size() == 1 && worldVolume(block) > 24.0f, "moving a vertex reshapes the brush");
			Editor::GetInstance()->UndoLast();

			// Face mode: extruding the top face by a meter adds a solid on top
			m_tool = Tool::Face;
			block = brushOf("LevelTestBlock");
			m_selectedFaces = { findFace(block, blockObject->GetId(), Math::Vector3(0, 1, 0), 3.0f) };
			ExtrudeSelectedFaces(1.0f);
			block = brushOf("LevelTestBlock");
			check(block->GetSolids().size() == 2 && isNear(worldVolume(block), 32.0f), "extrude adds a piece, volume " + std::to_string(worldVolume(block)));
			const Brush::Face* extrudedTop = m_selectedFaces.size() == 1 ? GetFace(m_selectedFaces[0]) : nullptr;
			check(extrudedTop && m_selectedFaces[0].Solid == 1 && block->GetWorldSolid(1).Faces[m_selectedFaces[0].Face].Normal.y > 0.99f, "the extruded face is selected");
			// Moving the face pushes it along like the gizmo does
			BeginElementDrag(false);
			ApplyElementDrag(Math::Matrix::MakeTranslation(Math::Vector3(0, 1, 0)));
			EndElementDrag();
			block = brushOf("LevelTestBlock");
			check(isNear(worldVolume(block), 40.0f), "moving a face pushes it");
			Editor::GetInstance()->UndoLast();
			Editor::GetInstance()->UndoLast();
			block = brushOf("LevelTestBlock");
			check(block->GetSolids().size() == 1 && isNear(worldVolume(block), 24.0f), "undo removes the extrusion");
			m_tool = Tool::Object;
			m_selectedFaces.clear();

			// Poly shape: an L shaped platform
			m_polyWalls = false;
			m_polyShapeHeight = 0.5f;
			const auto platform = BuildPolyShapeSolids({ Math::Vector3(1030, 0, 0), Math::Vector3(1034, 0, 0), Math::Vector3(1034, 0, 1), Math::Vector3(1031, 0, 1), Math::Vector3(1031, 0, 3), Math::Vector3(1030, 0, 3) });
			float platformVolume = 0.0f;
			for (const auto& solid : platform) platformVolume += Brush::GetVolume(solid);
			check(platform.size() == 2 && isNear(platformVolume, 3.0f), "concave poly shape becomes convex pieces");

			// Round room: 16 wall pieces on a circle of radius 5. The floor reaches the outside of every piece and
			// nothing beyond it
			{
				std::vector<Math::Vector3> circle;
				for (int i = 0; i < 16; i++)
				{
					const float angle = 6.28318531f * i / 16.0f;
					circle.emplace_back(1060.0f + 5.0f * std::cos(angle), 0.0f, 5.0f * std::sin(angle));
				}
				m_wallThickness = 0.25f;
				m_wallHeight = 3.0f;
				m_wallAlignment = 0;
				GameObject* round = CreateBrushObject("LevelTestRound", BuildWallSolids(circle, true));
				std::vector<Math::Vector3> outline;
				const bool found = round && FindRoomOutline(Math::Vector3(1061.0f, 0.0f, 0.5f), outline);
				check(found && outline.size() == 16, "a round room has an outline with a corner per wall piece (" + std::to_string(outline.size()) + ")");
				m_shape = Brush::Shape::Floor;
				const std::vector<Brush::Solid> floor = BuildSlabSolids(Brush::DecomposePolygon(outline), 0.0f);
				auto covered = [&floor](const Math::Vector3& point)
				{
					return std::any_of(floor.begin(), floor.end(), [&point](const Brush::Solid& solid)
					{
						return std::all_of(solid.Faces.begin(), solid.Faces.end(), [&point](const Brush::Face& face) { return face.Normal.Dot(point) - face.Distance < 1e-3f; });
					});
				};
				bool inside = true, beyond = false;
				for (int i = 0; i < 64; i++)
				{
					const float angle = 6.28318531f * i / 64.0f;
					const Math::Vector3 direction(std::cos(angle), 0.0f, std::sin(angle));
					for (float radius : { 0.5f, 3.0f, 4.75f, 5.0f })
					{
						inside &= covered(Math::Vector3(1060.0f, -0.1f, 0.0f) + direction * radius);
					}
					beyond |= covered(Math::Vector3(1060.0f, -0.1f, 0.0f) + direction * 5.2f);
				}
				check(found && inside && !beyond, "the round floor covers the room and the walls, nothing outside");
				const float outer = 5.0f + 0.125f / std::cos(3.14159265f / 16.0f);
				float floorVolume = 0.0f;
				for (const auto& solid : floor) floorVolume += Brush::GetVolume(solid);
				check(isNear(floorVolume, 8.0f * outer * outer * std::sin(6.28318531f / 16.0f) * m_slabThickness), "the round floor has the area of the walls' outside (" + std::to_string(floorVolume) + ")");
				const std::vector<GameObject*> previousSelection = selector->GetSelectedGameObjects();
				selector->SetSelectedGameObject(round);
				CapSelection(true, false);
				BrushComponent* cap = brushOf("Floor");
				check(cap && cap->GetSolids().size() == 1 && isNear(worldVolume(cap), floorVolume), "Add floor on round walls follows their outline (" + std::to_string(cap ? cap->GetSolids().size() : 0) + " solids, " + std::to_string(cap ? worldVolume(cap) : 0.0f) + ")");
				if (GameObject* capObject = ObjectManager::GetInstance()->FindGameObject("Floor"))
				{
					ObjectManager::GetInstance()->Destroy(capObject);
				}
				GameObject* square = CreateBrushObject("LevelTestSquare", BuildWallSolids({ Math::Vector3(1080, 0, 0), Math::Vector3(1086, 0, 0), Math::Vector3(1086, 0, 4), Math::Vector3(1080, 0, 4) }, true));
				m_roomCacheFrame = -1000;
				std::vector<std::vector<Math::Vector3>> roomPieces;
				auto piecesMinMax = [&roomPieces](Math::Vector3& min, Math::Vector3& max)
				{
					min = Math::Vector3(FLT_MAX, 0.0f, FLT_MAX);
					max = Math::Vector3(-FLT_MAX, 0.0f, -FLT_MAX);
					for (const auto& piece : roomPieces)
					{
						for (const Math::Vector3& point : piece)
						{
							min = Math::Vector3(std::min(min.x, point.x), 0.0f, std::min(min.z, point.z));
							max = Math::Vector3(std::max(max.x, point.x), 0.0f, std::max(max.z, point.z));
						}
					}
				};
				Math::Vector3 roomMin, roomMax;
				const bool squareFound = square && !FindRoomOutline(Math::Vector3(1082, 0, 2), outline) && FindRoom(Math::Vector3(1082, 0, 2), roomPieces);
				piecesMinMax(roomMin, roomMax);
				check(squareFound && roomPieces.size() == 1 && roomPieces[0].size() == 4 && isNear(roomMin.x, 1079.875f) && isNear(roomMax.x, 1086.125f) &&
					isNear(roomMin.z, -0.125f) && isNear(roomMax.z, 4.125f), "boxy rooms keep the rectangle (" + std::to_string(roomPieces.size()) + " pieces, " + std::to_string(roomPieces.empty() ? 0 : roomPieces[0].size()) + " corners)");

				// L-shaped room: the floor fills both wings and the walls, not the empty corner
				GameObject* lRoom = CreateBrushObject("LevelTestL", BuildWallSolids({ Math::Vector3(1100, 0, 0), Math::Vector3(1108, 0, 0), Math::Vector3(1108, 0, 3),
					Math::Vector3(1103, 0, 3), Math::Vector3(1103, 0, 8), Math::Vector3(1100, 0, 8) }, true));
				m_roomCacheFrame = -1000;
				const bool lFound = lRoom && FindRoom(Math::Vector3(1101, 0, 6), roomPieces);
				const std::vector<Brush::Solid> lFloor = BuildSlabSolids(roomPieces, 0.0f);
				float lVolume = 0.0f;
				for (const auto& solid : lFloor) lVolume += Brush::GetVolume(solid);
				auto lCovered = [&lFloor](const Math::Vector3& point)
				{
					return std::any_of(lFloor.begin(), lFloor.end(), [&point](const Brush::Solid& solid)
					{
						return std::all_of(solid.Faces.begin(), solid.Faces.end(), [&point](const Brush::Face& face) { return face.Normal.Dot(point) - face.Distance < 1e-3f; });
					});
				};
				// Outside of the walls: 8.25 x 3.25 plus 3.25 x 5
				const float lArea = 8.25f * 3.25f + 3.25f * 5.0f;
				check(lFound && isNear(lVolume, lArea * m_slabThickness) && lCovered(Math::Vector3(1107, -0.1f, 1)) && lCovered(Math::Vector3(1101, -0.1f, 7.5f)) &&
					!lCovered(Math::Vector3(1105, -0.1f, 5)) && !lCovered(Math::Vector3(1103.3f, -0.1f, 3.3f)), "an L-shaped room gets an L-shaped floor (" + std::to_string(lVolume) + ")");
				selector->SetSelectedGameObject(lRoom);
				CapSelection(false, true);
				BrushComponent* lCap = brushOf("Ceiling");
				check(lCap && isNear(worldVolume(lCap), lArea * m_slabThickness), "Add ceiling on L-shaped walls keeps the L (" + std::to_string(lCap ? worldVolume(lCap) : 0.0f) + ")");
				if (GameObject* capObject = ObjectManager::GetInstance()->FindGameObject("Ceiling"))
				{
					ObjectManager::GetInstance()->Destroy(capObject);
				}

				// Three walls, then a fourth closing the square as its own object: the corners are mitered like a closed
				// room's, both the new wall's ends and the old walls' ends
				m_polyWalls = true;
				m_polyPoints = { Math::Vector3(1120, 0, 0), Math::Vector3(1126, 0, 0), Math::Vector3(1126, 0, 4), Math::Vector3(1120, 0, 4) };
				FinishPoly(false);
				GameObject* threeWalls = selector->GetSelectedGameObjects().empty() ? nullptr : selector->GetSelectedGameObjects().back();
				m_polyPoints = { Math::Vector3(1120, 0, 4), Math::Vector3(1120, 0, 0) };
				FinishPoly(false);
				GameObject* fourthWall = selector->GetSelectedGameObjects().empty() ? nullptr : selector->GetSelectedGameObjects().back();
				const float closedVolume = (6.25f * 4.25f - 5.75f * 3.75f) * m_wallHeight;
				const float joinedVolume = (threeWalls ? worldVolume(threeWalls->GetComponentOfType<BrushComponent>().get()) : 0.0f) +
					(fourthWall && fourthWall != threeWalls ? worldVolume(fourthWall->GetComponentOfType<BrushComponent>().get()) : 0.0f);
				std::vector<Math::Vector3> fourthCorners = fourthWall && fourthWall != threeWalls ? GetWorldVertices(fourthWall->GetComponentOfType<BrushComponent>().get()) : std::vector<Math::Vector3>();
				const bool outerCorner = std::any_of(fourthCorners.begin(), fourthCorners.end(), [](const Math::Vector3& p) { return std::abs(p.x - 1119.875f) < 1e-3f && std::abs(p.z + 0.125f) < 1e-3f; });
				check(isNear(joinedVolume, closedVolume) && outerCorner, "a wall closing a square is mitered into the walls it meets (" + std::to_string(joinedVolume) + ")");
				m_roomCacheFrame = -1000;
				const bool joinedFound = FindRoom(Math::Vector3(1123, 0, 2), roomPieces);
				check(joinedFound && roomPieces.size() == 1 && roomPieces[0].size() == 4, "the joined square is one room (" + std::to_string(roomPieces.size()) + " pieces, " + std::to_string(roomPieces.empty() ? 0 : roomPieces[0].size()) + " corners)");

				selector->GetSelectedGameObjects() = previousSelection;
				for (GameObject* object : { round, square, lRoom, threeWalls, fourthWall })
				{
					if (object)
					{
						ObjectManager::GetInstance()->Destroy(object);
					}
				}
				m_shape = Brush::Shape::Block;
			}

			m_hollowThickness = 0.25f;
			HollowSelection();
			block = brushOf("LevelTestBlock");
			check(block->GetSolids().size() == 6 && isNear(worldVolume(block), 24.0f - 3.5f * 2.5f * 1.5f), "hollow makes six walls");

			BrushHit hit;
			check(RaycastBrushes(Math::Vector3(1001, 10, 1), Math::Vector3(0, -1, 0), hit) && hit.Object == blockObject && isNear(hit.Position.y, 3.0f) && hit.Normal.y > 0.99f, "picking hits the top face");

			check(BrushComponent::GetSurfaceMaterial("") != nullptr, "default surface material");
			auto textureMaterial = BrushComponent::GetSurfaceMaterial("TemplateGrid_albedo.bmp");
			check(textureMaterial && textureMaterial->GetTexture(DefaultMaterial::BaseColor), "a texture becomes a material");
			check(BrushComponent::GetSurfaceMaterial("LevelTestMissing.png") != nullptr, "missing textures fall back to the default");

			m_surface = "TemplateGrid_albedo.bmp";
			PaintSelection();
			block = brushOf("LevelTestBlock");
			bool painted = true;
			for (const auto& solid : block->GetSolids()) for (const auto& face : solid.Faces) painted &= face.Surface.Material == m_surface;
			check(painted, "paint puts the texture on every face");

			block->Start();
			const auto physicsHit = Physics::Raycast(Math::Vector3(1001, 10, 1), Math::Vector3(0, -1, 0), 100.0f);
			check(physicsHit.hasHit && physicsHit.gameObject == blockObject, "brushes collide (physics raycast)");
			block->Reset();
		}
	}
	else if (frame == 40)
	{
		for (const char* name : { "LevelTestBlock", "Room Walls", "LevelTestDoor" })
		{
			if (GameObject* object = ObjectManager::GetInstance()->FindGameObject(name)) ObjectManager::GetInstance()->Destroy(object);
		}
		selector->SetSelectedGameObject(nullptr);

		// A small level to look at: floor, a room with a door and a window, stairs, a ramp, an arch and pillars
		m_surface = "TemplateGrid_albedo.bmp";
		m_textureSize = 1.0f;
		auto draw = [this](Brush::Shape shape, const Math::Vector3& start, const Math::Vector3& end, float height, int facing = 0)
		{
			m_shape = shape;
			m_shapeSettings.Facing = facing;
			m_drawStart = start;
			m_drawEnd = end;
			return CreateBrushObject(std::string("LevelShowcase ") + Brush::GetShapeName(shape), BuildShapeSolids(height));
		};
		draw(Brush::Shape::Block, Math::Vector3(1000, -0.5f, -4), Math::Vector3(1024, -0.5f, 16), 0.5f);
		m_polyWalls = true;
		m_polyPoints = { Math::Vector3(1004, 0, 4), Math::Vector3(1014, 0, 4), Math::Vector3(1014, 0, 12), Math::Vector3(1004, 0, 12) };
		FinishPoly(true);
		if (GameObject* room = ObjectManager::GetInstance()->FindGameObject("Room Walls"))
		{
			BrushComponent* walls = brushOf("Room Walls");
			Math::Vector3 u, v;
			GetOpeningAxes(Math::Vector3(0, 0, -1), u, v);
			const float doorS = Math::Vector3(1007, 0, 4).Dot(u);
			CutOpening(findFace(walls, room->GetId(), Math::Vector3(0, 0, -1), -3.875f), doorS - 0.5f, doorS + 0.5f, 0.0f, 2.25f);
			walls = brushOf("Room Walls");
			for (float x : { 1010.0f, 1012.5f })
			{
				const float windowS = Math::Vector3(x, 0, 4).Dot(u);
				CutOpening(findFace(walls, room->GetId(), Math::Vector3(0, 0, -1), -3.875f), windowS - 0.6f, windowS + 0.6f, 1.0f, 2.0f);
				walls = brushOf("Room Walls");
			}
		}
		m_shapeSettings.StepHeight = 0.25f;
		draw(Brush::Shape::Stairs, Math::Vector3(1016, 0, 4), Math::Vector3(1018, 0, 10), 3.0f);
		draw(Brush::Shape::Block, Math::Vector3(1016, 0, 10), Math::Vector3(1022, 0, 14), 3.0f);
		draw(Brush::Shape::Ramp, Math::Vector3(1000, 0, 4), Math::Vector3(1003, 0, 10), 1.5f, 2);
		m_shapeSettings.Sides = 12;
		m_shapeSettings.Thickness = 0.5f;
		draw(Brush::Shape::Arch, Math::Vector3(1006, 0, -2), Math::Vector3(1012, 0, -1), 4.0f);
		draw(Brush::Shape::Cylinder, Math::Vector3(1018, 0, -2), Math::Vector3(1019, 0, -1), 4.0f);
		draw(Brush::Shape::Cylinder, Math::Vector3(1021, 0, -2), Math::Vector3(1022, 0, -1), 4.0f);
		draw(Brush::Shape::Pyramid, Math::Vector3(1019, 3, 10), Math::Vector3(1021, 3, 12), 2.0f);
		selector->SetSelectedGameObject(ObjectManager::GetInstance()->FindGameObject("Room Walls"));

		const Math::Vector3 eye(1001.5f, 4.5f, -3.0f), target(1009.5f, 1.0f, 4.0f);
		Editor::GetInstance()->GetEditorCameraController()->LookAt(eye, target);
		const float alignment = Render::GetCameraDirection().Dot((target - eye).GetNormal());
		check(alignment > 0.999f, "camera looks at its target (" + std::to_string(alignment) + ")");
		m_tool = Tool::Opening;
		Logger::Info("LEVELBUILDERTEST SHOWCASE READY");
		// A script waits for this line to take a screenshot
		std::fflush(stdout);
	}
	else if (frame == 300 && std::find(IOManager::LaunchArguments.begin(), IOManager::LaunchArguments.end(), "-levelbuildershowcase") != IOManager::LaunchArguments.end())
	{
		// The viewport image is written next to the executable, it is read back from the render target so the
		// editor window does not have to be visible
		DeviceResources* deviceResources = RenderManager::GetInstance()->GetDeviceResources();
		Microsoft::WRL::ComPtr<ID3D11Resource> resource;
		deviceResources->GetPostSRV()->GetResource(resource.GetAddressOf());
		Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
		const std::filesystem::path path = IOManager::ExecutableDirectory / "levelbuilder_showcase.bmp";
		if (SUCCEEDED(resource.As(&texture)) && EditorUtils::SaveTextureToBitmap(texture.Get(), path))
		{
			Logger::Info("LEVELBUILDERTEST SHOWCASE SAVED {}", path.string());
		}
	}
	else if (frame == (std::find(IOManager::LaunchArguments.begin(), IOManager::LaunchArguments.end(), "-levelbuildershowcase") != IOManager::LaunchArguments.end() ? 320 : 42))
	{
		for (GameObject* object : ObjectManager::GetInstance()->FindGameObjectsWithPrefix("LevelShowcase"))
		{
			if (ObjectManager::GetInstance()->IsAlive(object)) ObjectManager::GetInstance()->Destroy(object);
		}
		if (GameObject* walls = ObjectManager::GetInstance()->FindGameObject("Room Walls")) ObjectManager::GetInstance()->Destroy(walls);
		selector->SetSelectedGameObject(nullptr);
		SetActive(false);
		Logger::Info(failures == 0 ? "LEVELBUILDERTEST RESULT: ALL PASSED" : "LEVELBUILDERTEST RESULT: FAILED");
		PostMessage(Render::GetWindowHandle(), WM_CLOSE, 0, 0);
	}
}
