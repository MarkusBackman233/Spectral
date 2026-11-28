# Level Builder

Build levels and buildings from brushes on a grid, the way Unity's ProBuilder works: draw shapes, then edit them per
object, vertex, edge or face. Open it with **Ctrl+B** or **Tools > Level Builder**. While it is open, **focus mode** hides the other editor panels
and spreads the level builder around the viewport: tools, grid, build height and snapping across the top, the
current tool's settings on the left, the textures on the right. The other panels come back when it closes (or turn
focus mode off under **View**, then the level builder is one panel next to the others).

The panel has the tools at the top (icons with their shortcut key in the corner, hover for help), the settings of the
current tool under them, then grid and height, then the texture palette. A bar at the bottom of the viewport always
says what to do next, and the size of what you draw is shown next to the cursor.

Every brush is a normal GameObject with a **Brush Component**, so it can be moved, duplicated (Ctrl+D), deleted,
undone, parented, grouped and turned into a prefab. Brushes have static collision and are part of navmesh generation.

## Select modes

| Key | Mode | Use |
| --- | --- | --- |
| 1 | Object | Click brushes (also inside groups), Ctrl+click adds. W/E/R move, rotate, scale with grid snapping. |
| 2 | Vertex | Click / Ctrl+click corners of the selected brushes, then W/E/R. |
| 3 | Edge | Click / Ctrl+click edges, then W/E/R, e.g. raise one top edge for a slanted roof. |
| 4 | Face | Click faces, Ctrl+click adds, double click selects the whole object. **Drag a selected face** to push or pull all selected faces along its normal. W/E/R, **Shift+drag on the gizmo extrudes**. Alt+click paints the current texture, Shift+click picks a face's texture. |

In vertex and edge mode, clicking another brush makes it the one you edit. Brushes stay convex: a corner moved
inward is absorbed into the shape. For concave shapes, use several brushes (Poly shapes do that for you).

## Create tools

| Key | Tool | Use |
| --- | --- | --- |
| B | Shape | Drag a footprint, release, then set the height: the top follows the mouse, or **type a number** (e.g. `0.25`), click or Enter. Block, Floor, Ceiling, Room, Stairs, Ramp, Cylinder, Arch, Pyramid. **Tab** / Shift+Tab steps through the shapes, T turns ramps, stairs and arches. |
| P | Poly | Click corners. **Walls**: connected walls with mitered corners, click the first corner to close a room. **Solid shape**: a closed outline (may be concave) extruded up, for floors and platforms. Backspace removes a corner, Enter finishes. |
| O | Opening | Point at a wall and click to cut a **door** (from the bottom of the wall) or a **window** (at the sill height), or **drag a rectangle**. The opening goes through the clicked brush only, and its sides get the wall's texture. Works on floors and roofs too. |
| C | Cut | Loop cut, like Blender: point at a brush and the cut runs across the face's edge nearest the mouse (a vertical cut near a top edge, a horizontal one near a side edge), on the grid. Click to split it. **Shift** cuts every piece of the object at once (a run of walls), **Cuts** above 1 makes that many even cuts. The pieces stay in the object and can be moved, textured and edited on their own; **Separate pieces** puts them in their own objects instead. |

## Floors and ceilings

Pick **Floor** or **Ceiling** in the Shape tool (B, then Tab).

- **Click inside a room** to fill it: the slab covers the space the walls enclose and reaches the outside of the
  walls around it, and never goes past them. Rooms of any shape work: L-shaped, U-shaped, round, angled or other
  concave outlines are filled as one slab. The room it will fill is outlined while you hover. This works from above
  or at eye level (point at a wall, the floor or the ceiling area). Stairs and furniture inside the room are
  ignored, the lintels over doorways keep the slab out of the next room, and a slab never overlaps one that is
  already there. A room with a wall missing has no enclosed space, it falls back to the rectangle between the walls
  that are there.
- Or **drag a footprint**: the slab is created when you release, there is no height step.
- A floor's top is where you click. A ceiling rests on the tops of the walls under it (without walls it goes
  **Room height** above the floor). The thickness is in the panel.
- With walls selected in Object mode, **Add floor** / **Add ceiling** cover the space the selected walls enclose plus
  the walls, so concave rooms keep their shape. Walls that enclose nothing (an open U) get their outline seen from
  above.
- To work inside a room that has a ceiling, press **H** (hide above): brushes starting more than 2 m above the build
  height disappear and clicks go through them. Raise the height (Page Up) to work on the next story.

## Grid, height and snapping

- **Build at**: the height building starts at when the cursor isn't over a surface, so nothing has to start at y 0.
  Page Up / Page Down, the arrow buttons, or **build on top of the selection** (arrow-up button) for the next story.
- **Surfaces**: drawing starts on top of the brush, mesh or terrain under the cursor. Pointing at the side of a wall
  builds on what the wall stands on. Off: always use the height above. The cursor height shows next to the cursor.
- **Corners**: points near a brush corner snap onto it (orange ring) when the corner is nearer to the mouse than the
  grid point, so new pieces line up with walls whose faces are off the grid. Poly walls don't snap to corners, they
  are drawn on their center line: they snap to the ends of existing walls instead (the middle of the end, or its
  corners with Left/Right alignment). A new wall that starts or ends at the open end of an existing wall is mitered
  with it, and the existing wall's end is cut along the same line (one undo step), so closing a square with a
  separate fourth wall gives clean corners like a closed loop.
- While setting a shape's height the top follows the mouse but stays at least one grid step; hold **Shift** to go
  down.
- Grid from 1/16 m to 8 m, `[ ]` or `- +`. The grid follows the cursor, with stronger meter lines and the world
  axes in red (X) and blue (Z). Grid opacity, edges and hiding are in **View**.

## Other keys

| Key | Action |
| --- | --- |
| F | Frame the selection |
| H | Hide brushes above the build height (ceilings, upper stories) |
| Delete / Ctrl+D | Delete / duplicate the selection, also in the create tools |
| Esc | Cancel drawing, then clear the element selection, then back to Object mode |
| Ctrl+Shift+C | Carve: cut the selected brushes out of everything they overlap (tunnels, odd shaped holes) |
| Ctrl+H | Hollow the selected brushes into walls, floor and ceiling |
| Ctrl+G | Group the selection under a new object (make it a prefab to reuse a building) |

The single-key shortcuts work while the mouse is over the viewport.

## Textures

Every face has its own texture. UVs are projected from world space with a size in meters per texture repeat, so a
seamless texture tiles without seams across faces and brushes of any shape and size.
- To texture, drag a texture from the asset browser or the palette onto a face, click a palette entry with faces
  selected, Alt+click faces in Face mode, use **Paint** for whole brushes, or drop a texture on the Brush Component.
- Face mode has per-face repeat size, offset and rotation, **Fit** (stretch once over the face), **Reset** and 90 degree
  turns.
