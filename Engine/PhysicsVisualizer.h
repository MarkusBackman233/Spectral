#pragma once
#include <cstddef>

// Wireframes of the collision shapes, for finding where the physics differs from what is drawn. While the game plays
// it shows the PhysX scene (every actor and shape: meshes, brushes, terrain, rigidbodies, character controllers,
// ragdoll hitboxes), otherwise what the mesh components will collide with when it starts.
// Kept cheap for big levels: edges of every cooked mesh are built once (edges between coplanar triangles left out,
// a flat wall is its outline), shapes outside the view or past MaxDistance are skipped, the closest ones are drawn
// first and the rest is dropped when MaxLines is reached.
// Colors: static green, dynamic orange (blue while asleep), kinematic purple, triggers yellow, query only shapes
// (hitboxes) cyan, edit mode previews light green
namespace PhysicsVisualizer
{
	struct Settings
	{
		bool Enabled = false;
		float MaxDistance = 60.0f;  // Meters from the camera
		size_t MaxLines = 200000;    // Per frame
		bool Statics = true;         // The level is static, turning it off shows what moves
		bool HideCoplanarEdges = true;
	};
	Settings& GetSettings();

	// Called every frame by ObjectManager::Render for the scene's world
	void Draw();
	// Lines drawn last frame and shapes skipped by the budget, for the menu
	size_t GetLastLineCount();
	size_t GetLastSkippedCount();
}
