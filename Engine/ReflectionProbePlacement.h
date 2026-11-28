#pragma once
#include "ReflectionProbeManager.h"
#include <vector>

// Places reflection probes the way a Source 2 mapper places cubemaps: one per room, corridor and open area, at head
// height, with a box that matches the walls around it. Works on the static scene the GI volume traces
// (ProbeRayScene), inside the GI volume's box or around all static geometry when there is none.
//  1. A grid of points fills the area. A point is usable when it is in open space (not inside geometry, the rays out
//     of it hit front faces) and has a floor below it, so the air around floating geometry and under the ground
//     doesn't get probes
//  2. Each usable point's box reaches to the first surface along +-x, y, z
//  3. Greedy cover: the point whose box holds the most usable points no probe covers yet becomes a probe (lazily
//     re-scored), its capture point is lifted to head height and its box fitted again with several rays per side.
//     The points it sees inside its box are covered. Stops when the largest uncovered space is small or the probes
//     run out
// Probes under an open sky get no parallax correction, there are no walls for the box to match
namespace ReflectionProbePlacement
{
	struct PlacedProbe
	{
		Math::Vector3 Position;		// capture point
		ReflectionProbe Probe;		// shape, box and settings, Position unused
	};

	// Builds the ray tracing scene from what is drawn now. Empty if there is no static geometry
	std::vector<PlacedProbe> Place(int maxProbes);
}
