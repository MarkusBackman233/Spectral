#pragma once
#include "pch.h"
#include "BrushGeometry.h"
#include "Matrix.h"
#include "Vector4.h"
#include "src/IMGUI/imgui.h"

class GameObject;
class BrushComponent;
class Undo;

// Level builder mode of the editor, works like ProBuilder: shapes are drawn on a grid, then edited per object, vertex,
// edge or face (move, rotate, scale, Shift+drag extrudes faces). Doors and windows are cut straight into walls and
// every face gets its own seamless texture
class LevelBuilder
{
public:
	enum class Tool
	{
		// Selection modes
		Object,
		Vertex,
		Edge,
		Face,
		// Creation tools
		Shape,
		Poly,
		Opening,
		// Cuts a brush in two across an edge, like a loop cut in Blender
		Cut,

		Num,
	};

	bool IsActive() const { return m_active; }
	void SetActive(bool active);
	// While building, the editor shows only the level builder panel and the viewport (toggled in the panel)
	bool IsFocusMode() const { return m_active && m_focusMode; }
	// Where the viewport goes in focus mode: between the panels the level builder puts around it
	void GetFocusViewportArea(ImVec2& position, ImVec2& size) const;

	// Runs every editor frame before the viewport while active, handles the viewport mouse for the tool
	void Update();
	// Runs inside the viewport window, the element gizmo needs its draw list
	void ViewportGizmos();
	// The object gizmo, delete and duplicate work in object mode and while creating
	// Only in Object mode: in the create tools the gizmo of the last created brush took drags meant for drawing
	bool UsesObjectGizmo() const { return m_tool == Tool::Object; }
	float GetGridSize() const;

	// A texture or material dragged over the viewport goes on the brush face under the cursor, or on every selected
	// face when it is one of them. False when there is no brush face under the cursor
	bool DropSurface(const std::string& surface, bool deliver);

	// Tool state, selection and every brush (name, world bounds, solids) to the log, for scripted tests
	void LogState() const;

	// "-levelbuildertest" builds, carves, saves and loads brushes in the running editor and closes it
	void UpdateSelfTest();
	// "-gitest" bakes the GI volume in rooms that are hard for it and saves a screenshot of each (GISelfTest.cpp)
	void UpdateGISelfTest();

private:
	struct FaceRef
	{
		unsigned long long Object = 0;
		int Solid = -1;
		int Face = -1;

		bool operator==(const FaceRef& other) const { return Object == other.Object && Solid == other.Solid && Face == other.Face; }
	};

	// Vertices and edges are found by position, a corner shared by several solids of an object moves for all of them
	struct VertexRef
	{
		unsigned long long Object = 0;
		Math::Vector3 Position;
	};

	struct EdgeRef
	{
		unsigned long long Object = 0;
		Math::Vector3 A;
		Math::Vector3 B;
	};

	struct BrushHit
	{
		GameObject* Object = nullptr;
		BrushComponent* Brush = nullptr;
		int Solid = -1;
		int Face = -1;
		float Distance = 0.0f;
		Math::Vector3 Position;
		Math::Vector3 Normal;
	};

	enum class DrawPhase
	{
		Idle,
		Footprint,
		Height,
	};

	enum class OpeningKind
	{
		Door,
		Window,
		Rectangle,
	};

	// Snapshot of the brushes an element drag changes, every frame is applied to it from the start
	struct ElementDrag
	{
		struct Object
		{
			unsigned long long Id = 0;
			std::string State;
			std::vector<Brush::Solid> WorldSolids;
			std::vector<Math::Vector3> Moving;
		};
		struct Face
		{
			size_t Object = 0;
			FaceRef Ref;
			std::vector<Math::Vector3> Polygon;
			Brush::Surface Surface;
			int ExtrudedSolid = -1;
		};
		bool Active = false;
		bool Extrude = false;
		std::vector<Object> Objects;
		std::vector<Face> Faces;
		Math::Matrix LastDelta;
	};

	// Picking
	bool RaycastBrushes(const Math::Vector3& origin, const Math::Vector3& direction, BrushHit& hit) const;
	bool IntersectHorizontalPlane(const Math::Vector3& origin, const Math::Vector3& direction, float height, Math::Vector3& point) const;
	// Snapped point where building starts under the cursor: on a surface or on the base height
	bool GetCursorPlacement(const Math::Vector3& origin, const Math::Vector3& direction, Math::Vector3& point) const;
	float Snap(float value) const;
	// Moves point (x, z) onto the brush corner closest to the mouse on screen, within a few pixels
	bool SnapToCorner(Math::Vector3& point) const;
	// Floor and ceiling slabs over the outside of the selected brushes
	void CapSelection(bool floor, bool ceiling);
	void SetHideAbove(bool hide);
	Math::Vector3 SnapHorizontal(const Math::Vector3& point) const;
	bool CanClickViewport() const;

	// Tools
	void UpdateObject();
	void UpdateShape();
	void UpdatePoly();
	void UpdateOpening();
	void UpdateCut();
	void UpdateElements();
	void UpdateFace();
	void ClickSelect();
	void SetTool(Tool tool);
	void CancelTool();
	void HandleShortcuts();

	// Brush creation
	std::vector<Brush::Solid> BuildShapeSolids(float height) const;
	// Floor and ceiling shapes are slabs: drawn as a footprint, their height comes from the surroundings
	bool IsSlabShape() const { return m_shape == Brush::Shape::Floor || m_shape == Brush::Shape::Ceiling; }
	// Bottom and top of a slab over the footprint: a floor's top is at startY, a ceiling rests on the walls
	void GetSlabRange(const Math::Vector3& min, const Math::Vector3& max, float startY, float& bottom, float& top) const;
	// The walls around a point (rays along +-X and +-Z), as a box from the outside of one wall to the outside of the
	// opposite one. False when the point isn't enclosed on all four sides
	bool FindRoomRect(const Math::Vector3& point, Math::Vector3& min, Math::Vector3& max) const;
	// Outside face of the first wall from a point along one of +X, -X, +Z, -Z (0..3)
	bool HasLevelTop(BrushComponent* brush) const;
	bool CastToWall(const Math::Vector3& from, int direction, float floorY, float& outside) const;
	// Outline of a room with walls that are not along the axes (round or angled rooms), from rays all around the
	// point to the outside of the walls. False for boxy rooms, FindRoomRect handles those
	bool FindRoomOutline(const Math::Vector3& point, std::vector<Math::Vector3>& outline) const;
	// Exact area of the room around the point: the free space enclosed by walls, out to the walls' outside. Concave
	// rooms keep their shape. False when the space around the point is open (a missing wall)
	bool FindRoomArea(const Math::Vector3& point, std::vector<std::vector<Math::Vector3>>& pieces) const;
	// Convex pieces a click at the point fills: FindRoomArea, else FindRoomOutline, else the rectangle of
	// FindRoomRect. Cached while the point stays put
	bool FindRoom(const Math::Vector3& point, std::vector<std::vector<Math::Vector3>>& pieces);
	// Where in a room the cursor ray points: on the floor, in front of a wall it hits, under a ceiling, or under the
	// camera when it points at the sky. Lets a floor or ceiling be placed from eye level
	bool GetRoomProbe(const Math::Vector3& origin, const Math::Vector3& direction, Math::Vector3& probe) const;
	// Floor or ceiling slab over convex pieces (x and z are used)
	std::vector<Brush::Solid> BuildSlabSolids(const std::vector<std::vector<Math::Vector3>>& pieces, float startY) const;
	void CreateSlab(const std::vector<std::vector<Math::Vector3>>& pieces, float startY);
	// The open end of an existing wall at a point, a new wall starting or ending there is mitered with it
	struct WallJoint
	{
		bool Valid = false;
		unsigned long long Object = 0;
		size_t Solid = 0;
		int Face = -1;
		// Out of the existing wall's end, horizontal
		Math::Vector3 EndNormal;
		// The existing wall's side faces toward +side and -side, side = (EndNormal.z, 0, -EndNormal.x)
		Brush::Face PlusSide;
		Brush::Face MinusSide;
		// Plane the existing wall's end gets so it meets the new wall without a gap, world space
		bool HasMiter = false;
		Math::Vector3 MiterNormal;
		float MiterDistance = 0.0f;
	};
	bool FindWallJoint(const Math::Vector3& point, float bottom, float top, WallJoint& joint) const;
	// Points on the open ends of walls a new wall can start or end at, at height y
	std::vector<Math::Vector3> GetWallEndPoints(float y) const;
	// Walls along the points. Open ends at the end of an existing wall are mitered with it, joints gets those walls'
	// new end planes
	std::vector<Brush::Solid> BuildWallSolids(const std::vector<Math::Vector3>& points, bool closed, std::vector<WallJoint>* joints = nullptr) const;
	std::vector<Brush::Solid> BuildPolyShapeSolids(const std::vector<Math::Vector3>& points) const;
	void FinishPoly(bool closed);
	GameObject* CreateBrushObject(const std::string& name, const std::vector<Brush::Solid>& worldSolids, bool addUndo = true);
	Brush::Surface GetNewSurface() const;

	// Cuts the world space solids out of every brush they overlap, except the excluded objects. Objects that are cut
	// away completely are destroyed. Returns how many objects were cut
	size_t CarveWorld(const std::vector<Brush::Solid>& cutters, const std::vector<GameObject*>& excluded, std::vector<std::shared_ptr<Undo>>& undoActions, std::vector<GameObject*>& emptied);
	// Opening through the brush face, from s0 to s1 along the face's horizontal axis and t0 to t1 along its up axis
	bool CutOpening(const FaceRef& face, float s0, float s1, float t0, float t1);
	// Axes of an opening on a face, s along u and t along v, both measured from the world origin so they snap to the grid
	static void GetOpeningAxes(const Math::Vector3& normal, Math::Vector3& u, Math::Vector3& v);

	// Operations on the selected objects
	std::vector<GameObject*> GetSelectedBrushObjects() const;
	void Carve();
	void HollowSelection();
	void MergeSelection();
	void GroupSelection();
	void PaintSelection();

	// Elements
	BrushComponent* FindBrush(unsigned long long objectId, GameObject** owner = nullptr) const;
	Brush::Face* GetFace(const FaceRef& ref) const;
	std::vector<Math::Vector3> GetFacePolygon(const FaceRef& ref) const;
	void ValidateSelection();
	bool HasElementSelection() const;
	// World positions the selected elements move, per object
	std::map<unsigned long long, std::vector<Math::Vector3>> GetSelectedElementPositions() const;
	void BeginElementDrag(bool extrude);
	void ApplyElementDrag(const Math::Matrix& delta);
	void EndElementDrag();
	void ExtrudeSelectedFaces(float distance);
	// Applies edit to every selected face. Continuous edits (sliders) become one undo action per drag
	void EditSelectedFaces(const std::function<void(BrushComponent*, int, int, Brush::Surface&)>& edit, bool continuous);
	void SetSurfaceOnFaces(const std::vector<FaceRef>& faces, const std::string& material);

	// Cuts the solids (indices) of the object with planes perpendicular to direction, at the distances along it.
	// Separate moves every piece after the first into its own object. False when nothing was cut
	bool ApplyCut(GameObject* owner, const std::vector<int>& solids, const Math::Vector3& direction, std::vector<float> distances, bool separate);

	// Undo action that restores the brushes of objects to how they are now, call it before changing them
	static std::shared_ptr<Undo> MakeBrushUndo(const std::vector<GameObject*>& objects);

	// Drawing
	// What to do next with the current tool, shown at the bottom of the viewport
	std::string GetStepHint() const;
	void DrawViewportOverlay();
	void Window();
	// Focus mode: tools and placement across the top, the tool's settings on the left, textures on the right
	void FocusWindows();
	void FocusToolBar();
	void ToolBar();
	void ToolTile(Tool tool, const ImVec2& size);
	// Settings of the current tool
	void ToolSettings();
	void PlacementSettings();
	void GridButtons(float width);
	void BuildHeightControls(float width);
	void SnapToggles(bool sideBySide);
	void ViewButton();
	void ShapeToolSettings();
	void PolyToolSettings();
	void OpeningToolSettings();
	void CutToolSettings();
	void ElementSettings();
	void FaceToolSettings();
	void SelectionSettings();
	void Palette();
	void RefreshPalette();
	void DrawWorkGrid(const Math::Vector3& center) const;
	void DrawCursor(const Math::Vector3& point) const;
	void DrawSolidsWire(const std::vector<Brush::Solid>& solids, const Math::Vector4& color) const;
	void DrawFaceOutline(const FaceRef& ref, const Math::Vector4& color) const;
	void DrawBrushEdges() const;

	bool m_active = false;
	bool m_focusMode = true;
	// Of the focus mode toolbar, measured every frame
	float m_toolbarHeight = 64.0f;
	static constexpr float FocusSettingsWidth = 320.0f;
	static constexpr float FocusPaletteWidth = 320.0f;
	Tool m_tool = Tool::Shape;
	int m_gridIndex = 3;
	// Height building starts at when the cursor is not over a surface (or always with m_buildOnSurfaces off)
	float m_baseHeight = 0.0f;
	bool m_buildOnSurfaces = true;
	bool m_showEdges = true;
	float m_edgeOpacity = 0.75f;
	float m_gridOpacity = 0.85f;
	bool m_cursorValid = false;
	Math::Vector3 m_cursorPoint;

	// Shape tool
	Brush::Shape m_shape = Brush::Shape::Block;
	Brush::ShapeSettings m_shapeSettings;
	DrawPhase m_drawState = DrawPhase::Idle;
	Math::Vector3 m_drawStart;
	Math::Vector3 m_drawEnd;
	ImVec2 m_pressPosition;
	float m_drawHeight = 3.0f;
	float m_currentHeight = 3.0f;
	float m_heightReference = 0.0f;
	float m_slabThickness = 0.25f;
	// Typed height while setting the height of a shape, empty while the mouse sets it
	std::string m_typedHeight;
	ImVec2 m_heightStartMouse;
	bool m_heightFollowsMouse = false;
	// Corners snap to the corners of brushes near the mouse, not only to the grid
	bool m_snapToCorners = true;
	// Hides ceilings and upper stories: brushes starting more than HideAboveMargin above the build height (H)
	bool m_hideAbove = false;
	static constexpr float HideAboveMargin = 2.0f;
	bool m_cornerSnapped = false;
	// The room a click would fill with the floor or ceiling shape
	bool m_roomFill = false;
	std::vector<std::vector<Math::Vector3>> m_roomPieces;
	float m_roomHeight = 0.0f;
	bool m_roomCacheFound = false;
	int m_roomCacheFrame = -1000;
	Math::Vector3 m_roomCachePoint;
	std::vector<std::vector<Math::Vector3>> m_roomCachePieces;
	// Size of what is being drawn, shown next to the cursor. Set by the tools every frame
	std::string m_measure;

	// Poly tool
	bool m_polyWalls = true;
	std::vector<Math::Vector3> m_polyPoints;
	float m_wallHeight = 3.0f;
	float m_wallThickness = 0.25f;
	int m_wallAlignment = 0;
	float m_polyShapeHeight = 0.5f;

	// Opening tool
	OpeningKind m_openingKind = OpeningKind::Door;
	float m_doorWidth = 1.0f;
	float m_doorHeight = 2.25f;
	float m_windowWidth = 1.5f;
	float m_windowHeight = 1.0f;
	float m_windowSill = 1.0f;
	bool m_openingDragging = false;
	FaceRef m_openingFace;
	Math::Vector3 m_openingNormal;
	float m_openingPlane = 0.0f;
	Math::Vector2 m_openingStart;

	// Cut tool: the cut under the cursor, applied on click
	int m_cutCount = 1;
	bool m_cutSeparate = false;
	bool m_cutValid = false;
	unsigned long long m_cutObject = 0;
	std::vector<int> m_cutSolids;
	Math::Vector3 m_cutDirection;
	std::vector<float> m_cutDistances;

	// Surface new brushes get, and the palette selection
	std::string m_surface;
	float m_textureSize = 2.0f;
	std::vector<std::string> m_paletteFiles;
	bool m_paletteDirty = true;
	ImGuiTextFilter m_paletteFilter;
	float m_thumbnailSize = 56.0f;

	// Elements
	std::vector<VertexRef> m_selectedVertices;
	std::vector<EdgeRef> m_selectedEdges;
	std::vector<FaceRef> m_selectedFaces;
	bool m_hasHoverFace = false;
	FaceRef m_hoverFace;
	int m_elementOperation = 0; // 0 move, 1 rotate, 2 scale
	ElementDrag m_drag;
	// A press on a selected face: dragging pushes and pulls the selected faces along its normal, a click without
	// dragging selects only that face
	struct FacePress
	{
		bool Pending = false;
		bool Dragging = false;
		FaceRef Face;
		ImVec2 Mouse;
		Math::Vector3 Point;
		Math::Vector3 Normal;
	};
	FacePress m_facePress;
	Math::Matrix m_elementGizmo;
	Math::Matrix m_elementGizmoStart;

	float m_hollowThickness = 0.25f;
};
