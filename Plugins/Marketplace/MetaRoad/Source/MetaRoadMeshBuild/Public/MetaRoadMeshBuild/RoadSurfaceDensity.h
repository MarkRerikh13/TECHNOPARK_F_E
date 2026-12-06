/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "RoadSurfaceDensity.generated.h"

/**
 * How the road surface is filled with vertices once refinement is switched on.
 *
 * PUBLIC on purpose. The UPROPERTY that authors it lives in the private ToolPropertySets.h, but
 * FRoadTriangulationParams (public) has to name the type too -- a private enum would make the public header
 * un-includable. ERoadOverlapStrategy got away with living in the private header only because nothing public
 * mentions it; do not copy that as a precedent here.
 */
UENUM()
enum class ESurfaceDensityMode : uint8
{
	/**
	 * No generated vertices at all: each lane is a strip of edge-to-edge triangles, exactly as the plugin
	 * behaved before the feature existed, and the mesh is bit-identical to then.
	 *
	 * This is the OFF switch, and it is a mode rather than a separate bool on purpose. A bool beside the mode
	 * would be a second source of truth that could contradict it ("switch on, mode Aligned, length 0" -- what
	 * then?), and it hid the fact that modes exist at all behind an EditCondition. TargetEdgeLength survives
	 * being set to None, so switching off and back on does not cost the tuned value.
	 */
	None = 0,

	/**
	 * Delaunay refinement: a world-anchored triangular seed plus circumcentre repair rounds. Direction-blind
	 * and robust -- a junction, a roundabout island and a crosswalk are all just regions to it. Guarantees no
	 * angle under 30 degrees except where the input geometry itself forces one.
	 */
	Refined = 1 UMETA(DisplayName = "Refined (Delaunay)"),

	/**
	 * S-R aligned rows on road LANES: one cross-section per station of the lane's own boundary, points placed
	 * across it. The result is a tidy quad grid running with the road and with its UVs, which reads better on a
	 * simple road than a direction-blind triangulation does.
	 *
	 * Everything WITHOUT an S-R frame -- loop islands, crosswalks, spline fills -- is still refined, and so is
	 * anywhere the rows could not deliver, so the mode degrades to Refined locally instead of leaving holes.
	 *
	 * KNOWN LIMIT: at a junction two lanes propose conflicting rows and whichever arrives second is culled, so
	 * the crossing degenerates into a sliver fan. Pick this for single-spline / simple layouts; pick Refined
	 * for anything with crossings.
	 */
	Aligned = 2 UMETA(DisplayName = "Aligned rows (S-R)"),
};
