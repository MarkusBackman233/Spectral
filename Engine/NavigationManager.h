#pragma once
#include "Recast.h"
#include "DetourNavMesh.h"
#include "DetourNavMeshQuery.h"

#include "DetourCrowd.h"
#include "Vector3.h"
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

class GameObject;

// Bake settings, edited on the scene's Navigation Bounds component (defaults are used without one)
struct NavMeshSettings
{
	float CellSize = 0.2f;
	float CellHeight = 0.2f;
	float AgentHeight = 1.8f;
	float AgentRadius = 0.2f;
	float AgentMaxClimb = 0.9f;
	float AgentMaxSlope = 45.0f;
	float RegionMinSize = 8.0f;
	float RegionMergeSize = 20.0f;
};

// One navmesh for the main scene. It is only baked by hand (Bake button on the Navigation Bounds component) and cached in
// Scenes/<scene>.navmesh, which is loaded with the scene. A scene without a bounds component has no navmesh.
class NavigationManager : public rcContext
{
public:
	static NavigationManager* GetInstance() {
		static NavigationManager instance;
		return &instance;
	}
	NavigationManager() {};
	~NavigationManager();

	void Update(float deltaTime);
	// Bakes the main scene's static geometry inside the bounds and writes the cache file
	bool Bake();
	// Called when the game starts, before the components' Start (agents are added there). Never bakes
	void PrepareForPlay();
	// A scene is being loaded or created, its cache file is read on the next update
	void SceneChanged() { m_sceneName.clear(); m_sceneLoaded = false; }
	static std::filesystem::path GetCachePath();

	bool HasNavMesh() const { return m_navMesh != nullptr && m_crowd != nullptr; }
	int GetPolygonCount() const;
	// False when the loaded navmesh was baked from other geometry or settings than the scene has now (checked at play start and by CheckUpToDate)
	bool IsUpToDate() const { return m_upToDate; }
	void CheckUpToDate();

	int CreateAgent(GameObject* gameObject, const dtCrowdAgentParams& params);
	void RemoveAgent(int agentId);
	const dtCrowdAgent* GetAgentData(int agentId);
	// snappedTarget receives the point on the navmesh the agent actually walks to
	bool RequestTarget(const Math::Vector3& target, int agentId, Math::Vector3* snappedTarget = nullptr);
	void ResetTarget(int agentId);
	void UpdateAgentParameters(int agentId, const dtCrowdAgentParams& params);

	Math::Vector3 GetRandomPointInRadius(const Math::Vector3& center, float radius);
	// Returns the closest point on the navmesh, or the input point if none is found
	Math::Vector3 GetClosestPoint(const Math::Vector3& point);
	bool IsPointOnNavMesh(const Math::Vector3& point, float tolerance);
	// Walking distance along the navmesh between two points, -1 when there is no complete path
	float GetPathLength(const Math::Vector3& from, const Math::Vector3& to);

	void EnableDebugRender(bool enable);
	bool IsDebugRendering() const;
	void DrawNavMesh();

protected:
	virtual void doLog(const rcLogCategory category, const char* msg, const int len) override;

private:
	struct BuildInput
	{
		std::vector<Math::Vector3> Vertexes;
		std::vector<int> Triangles; // counter clockwise for recast
		Math::Vector3 Min;
		Math::Vector3 Max;
		NavMeshSettings Settings;
		bool HasBounds = false;
		uint64_t Hash = 0;
	};
	BuildInput GatherInput();
	// Refuses grids above maxCells: a Debug build needs minutes for 80M cells, and a single tile navmesh can't hold the result anyway
	bool Build(const BuildInput& input, long long maxCells);
	// Takes ownership of data (allocated with dtAlloc)
	bool InitFromData(unsigned char* data, int size);
	bool LoadCache(const std::filesystem::path& path);
	bool SaveCache(const std::filesystem::path& path) const;
	void LoadSceneCache();

	bool m_debugRender = false;

	void InitCrowd();
	void ReleaseNavMesh();

	dtNavMesh* m_navMesh = nullptr;
	dtNavMeshQuery* m_navQuery = nullptr;
	dtCrowd* m_crowd = nullptr;

	// Copy of the Detour data for writing the cache
	std::vector<unsigned char> m_navData;
	// Hash of the geometry and settings the navmesh was baked from
	uint64_t m_hash = 0;
	bool m_upToDate = true;
	std::string m_sceneName;
	bool m_sceneLoaded = false;
};
