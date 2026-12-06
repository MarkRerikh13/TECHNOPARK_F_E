/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "VectorTypes.h"

namespace MetaRoad
{
	struct FArrangement2d;

/**
 * BoundaryConditioner -- split every constrained edge longer than the target spacing.
 *
 * THE ONLY THING IN THE WHOLE REFINEMENT THAT TOUCHES EDGES. Everything else adds isolated vertices, which is
 * why this lives in its own file under its own name: the dangerous operation should be visible, not buried in
 * a large pass.
 *
 * WHY IT IS IN Refine/ ANYWAY, despite running in a different phase from every sibling there. The folder groups
 * by the DENSITY DIAL, not by build phase: everything under it answers to TargetEdgeLength and the sizing field
 * (CLAUDE.md, "Density across R (TargetEdgeLength)" and the sections after it). This pass is the boundary's
 * half of that same dial, so it belongs with them even though "WHERE IT MUST RUN" below puts it earlier than
 * all of them. Do not read that section as a filing error.
 *
 * WHY IT IS NEEDED. Interior points cannot repair a long boundary. A lane 3.5 m wide sampled every 375 cm
 * along S yields a boundary quad of 375 x 350, and the two triangles it splits into are thin whatever is
 * placed inside them -- an interior vertex is forbidden from landing on a constrained edge, so the long edge
 * survives every amount of interior refinement. Conditioning the boundary first is what makes the interior
 * guarantee reachable. It also subsumes the old DensifyPolyline2D: a lane END CAP is one edge between the two
 * lane corners however wide the lane is, and it gets split here like any other.
 *
 * WHERE IT MUST RUN. Between the last arrangement insert and the polygon completion loop -- i.e. before
 * BuildStages::CompleteArrangement. Splitting an edge inserts a vertex INTO it, and every consumer of that
 * fact is rebuilt afterwards: FDynamicGraph::SplitEdge copies both the edge group (GID) and the polyline id
 * (PID) onto the two halves, and FindPolyline is a Dijkstra over PID-tagged edges, so the recovered boundary
 * VID chains, Poly2d, Holes and FeatureLineWeldedPaths all pick the new vertices up on their own. Run it one
 * stage later, after those chains exist, and it would silently invalidate all of them -- the ordered chains
 * Curbs and Marks walk, and the cap-edge adjacency map the edge profile keys on.
 *
 * IT CONDITIONS EVERY EDGE, including one that is purely the reference line. Skipping the bare construction
 * line looks like an easy saving -- FindBoundaries excludes it, and no surface hangs off it -- but it is still
 * a CONSTRAINED edge in the triangulation, and SurfaceRefine keeps every generated point clear of every
 * constrained edge. Leave it long and that clearance becomes an empty corridor of about H/2 running down the
 * middle of the road, bridged by exactly the long thin triangles this whole pass exists to remove. The few
 * vertices it costs are the cheaper half of that trade.
 *
 * @return the number of vertices inserted.
 */
namespace BoundaryConditioner
{
	/** The longest edge allowed AT a point. Constant for an ungraded build; see FRoadSizingField otherwise. */
	using FMaxEdgeLengthAt = TFunctionRef<double(const UE::Math::TVector2<double>&)>;

	/**
	 * The longest edge allowed ON one specific edge, overriding the field outright. <= 0 means "no override,
	 * use the field" and is what every edge answers on a build with no cross-scope joint.
	 *
	 * WHY BY EDGE ID AND NOT BY POINT. The caller's question is "is this edge the end cap two scopes share",
	 * and a cap has an exact answer already: FProceduralPolygon_RoadLane publishes its cap POLYLINE ids, and
	 * FDynamicGraph::SplitEdge copies the PID onto both halves, so membership survives every split this pass
	 * performs. Asking the same question positionally would mean a point-on-segment test with a tolerance,
	 * against a cap that can be curved and tens of metres wide -- a worse answer to a question that has an
	 * exact one.
	 *
	 * THE OVERRIDE REPLACES THE FIELD, it does not clamp it. The value is agreed between the two scopes and
	 * has to be honoured on both sides bit-for-bit; taking Min with our own field would let the finer local
	 * value win on one side only, which is the disagreement the override exists to remove. That also means it
	 * may be COARSER than what we would have chosen -- deliberately, and only ever on a cap.
	 *
	 * The conditioner itself knows nothing about scopes, joints or polylines: it asks this and applies it.
	 */
	using FSeamLimitAt = TFunctionRef<double(int32 EID)>;

	/**
	 * Takes the ARRANGEMENT, not the whole build: `Data` was used at exactly two lines, both pure proxies for
	 * this one field. Membership of the OPEN PHASE is now structural rather than conventional -- calling this
	 * needs a mutable FArrangement2d&, and only FRoadArrangementBuilder can produce one.
	 *
	 * The limit is evaluated at BOTH ends of each edge and the SMALLER one wins. Conservative on purpose: an
	 * edge that crosses from a fine region into a coarse one is split at the fine rate along its whole length,
	 * because the alternative -- splitting at the average, or per sub-interval -- leaves the fine end with sub
	 * intervals longer than the local target, which is exactly the long-boundary-edge failure this pass exists
	 * to prevent. Over-splitting the coarse end costs vertices on a LINE; under-splitting the fine end costs
	 * thin triangles over an AREA.
	 *
	 * @param MaxEdgeLengthAt cm at a point; <= 0 at both ends skips that edge.
	 */
	//~ All EXPORTED, though the header stays private -- see FRoadDensityParams::FromSettings. The ENewBN
	//~ regression test has to drive the real conditioner over a real arrangement; a reimplementation would
	//~ assert against itself.
	METAROADMESHBUILD_API int32 Run(FArrangement2d& Arrangement, FMaxEdgeLengthAt MaxEdgeLengthAt,
	                                FSeamLimitAt SeamLimitAt, int32 MaxNewVertices);

	/** No cross-scope override -- every edge takes the field. */
	METAROADMESHBUILD_API int32 Run(FArrangement2d& Arrangement, FMaxEdgeLengthAt MaxEdgeLengthAt, int32 MaxNewVertices);

	/** Uniform overload -- the whole feature before grading, and still the path Aligned and every ungraded
	 *  build take. <= 0 is a no-op. */
	METAROADMESHBUILD_API int32 Run(FArrangement2d& Arrangement, double MaxEdgeLength, int32 MaxNewVertices);
}

} // namespace MetaRoad
