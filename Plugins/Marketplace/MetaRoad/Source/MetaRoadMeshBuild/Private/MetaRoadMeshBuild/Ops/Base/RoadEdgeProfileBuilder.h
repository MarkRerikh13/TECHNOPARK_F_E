/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"

namespace MetaRoad
{
	struct FRoadTriangulationData;

	namespace EdgeProfile
	{
		/**
		 * Fill FArrangementVertex3d::ProfileDrop for every vertex -- the gutter that lowers the driving surface
		 * towards its lateral edges. The caller subtracts it from Vertex.Z later (after the OverlapRadius kernel,
		 * before FinalizeVertexGeometry), so this function only computes, never moves geometry.
		 *
		 * The shape of the algorithm, and why each step is where it is:
		 *
		 *  1. MERGED REGION. Take the driveable area of the WHOLE scope -- the same polygons FDriveSurfaceOp
		 *     selects (RegionUtils, one shared rule) plus the island triangles that fill a junction's gaps.
		 *     Every seam between lanes and between splines then lies INSIDE the region, so an interchange's
		 *     internal splines contribute no edges at all. That is what stops the per-spline approach's mess of
		 *     mismatched drops on a junction.
		 *
		 *  2. CONTOUR. FMeshRegionBoundaryLoops over a flattened copy of the base mesh -- outer loop AND hole
		 *     loops, because a non-driveable island inside an interchange has a real kerb around it too.
		 *     (OpUtils::FindBoundaries cannot serve here: its GID filter is per-VERTEX and GIDs are OR-combined,
		 *     and it deletes holes by construction.)
		 *
		 *  3. END CAPS ARE NOT EDGES. A road that simply runs out of the actor is a JOINT, not a kerb; measuring
		 *     distance to it would sink the whole cross-section there and dig a pit where the neighbouring road
		 *     continues. Cap edges are therefore excluded from the distance measurement -- but kept as carriers
		 *     of the connected external road's settings (see 4).
		 *
		 *  4. ATTRIBUTION. Each contour segment is traced back to the polygon that owns its inner triangle, hence
		 *     to a spline and an exact S, hence to the Cross Section attribute evaluated at that S. So a segment
		 *     knows which road it belongs to and which metre of it -- exactly, not "the nearest spline".
		 *
		 *  5. BLEND. A vertex takes the distance to the nearest LATERAL segment, and the settings as a
		 *     distance-weighted mix of every segment within the blend radius, cap segments included. Splitting
		 *     the two roles is the whole trick: distance comes only from real kerbs (so no pit at a joint), while
		 *     settings can still hand over to the road on the other side of the joint (so no step there either).
		 *     Weights (1 - d/R)^2 have compact support, so a segment fades out instead of switching off.
		 *
		 * The blend radius comes from Data.Params -- `bOverrideEdgeProfileBlendRadius` decides whether the
		 * authored number is used at all, rather than a zero standing in for "auto" inside the number itself.
		 *
		 * @param OutWarning   set when the profile could not be built; the caller reports it and leaves the mesh flat.
		 * @return false when nothing was written (no driving surface, degenerate region, no active profile).
		 */
		bool Build(FRoadTriangulationData& Data, FText& OutWarning);
	}
}
