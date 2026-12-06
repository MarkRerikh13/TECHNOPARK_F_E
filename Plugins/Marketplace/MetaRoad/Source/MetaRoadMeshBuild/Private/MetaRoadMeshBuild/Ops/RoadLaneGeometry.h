/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "Containers/ArrayView.h"

namespace MetaRoad
{
	struct FRoadTriangulationData;
	struct FProceduralPolygon;
	struct FProceduralPolygon_RoadLane;

/**
 * The geometry every decal rule asks for, spelled once.
 *
 * Lane direction at a station, the angle between two lanes, triangle adjacency across shared edges, connected
 * regions over that adjacency, a triangle's centroid and area, the distance to a segment. Functions only, over
 * the triangulation data and a lane; nothing here knows what a cut or a share is. One spelling each, because
 * copies drift in exactly the details that decide a fade. [D16]
 */
namespace LaneGeom
{
	/** The polygon as a lane, or null: fills and islands have no direction, no frame, no rings. */
	const FProceduralPolygon_RoadLane* AsLane(const FProceduralPolygon* Poly);

	/** A lane's cap ring at one end -- the vertices where the lane stops -- or EMPTY when that "cap" is a closed
	 *  road's loop seam: a ring road does not end there, so the seam is no end for kinship, tails, the split average
	 *  or the probes. RegionUtils::IsLoopSeamCap decides, the same predicate as the surface's cap edges. [D24] */
	const TArray<int32>& CapRing(const FProceduralPolygon_RoadLane& Lane, bool bBegin);

	/**
	 * Unit direction of the lane's spline at a station S of the lane's window (already resolved past the ring
	 * seam), in the spline's own space -- the space every lane of one build shares, so two lanes' directions
	 * compare directly. Zero only where the curve is degenerate over a whole neighbourhood of S; a duplicated
	 * control point, where the analytic derivative vanishes, falls back to a central difference.
	 */
	FVector LaneDirectionAtS(const FProceduralPolygon_RoadLane& Lane, double WindowS);

	/** The same at the lane's own station of a vertex. False when the vertex carries no frame of this polygon,
	 *  or the polygon is not a lane, or the direction is degenerate. */
	bool LaneDirectionAtVertex(const FRoadTriangulationData& Data, const FProceduralPolygon* Poly, int32 VID, FVector& OutDirection);

	/** The angle between two lines, 0..90 degrees: direction-agnostic, since a lane drawn the other way carries
	 *  the same rut. Clamped, so two nearly parallel unit vectors never read as NaN. */
	double AngleBetweenLinesDeg(const FVector& A, const FVector& B);

	/** Distance from P to the segment [A, B]. */
	double DistanceToSegment(const FVector& P, const FVector& A, const FVector& B);

	FVector TriangleCentroid(const FRoadTriangulationData& Data, int32 TID);
	double TriangleArea(const FRoadTriangulationData& Data, int32 TID);

	/**
	 * Triangle neighbourhood across shared edges, over a given set of triangles only.
	 *
	 * Edges rather than vertices: two triangles meeting at a single point are not one piece of rut in any sense
	 * a viewer would recognise, and joining them would let a run count as continuous across a junction's pinch
	 * points -- exactly the places a rut visibly is not.
	 */
	struct FTriAdjacency
	{
		TMap<int32, TArray<int32, TInlineAllocator<3>>> Neighbours;

		const TArray<int32, TInlineAllocator<3>>* Find(int32 TID) const { return Neighbours.Find(TID); }
	};
	FTriAdjacency BuildTriAdjacency(const FRoadTriangulationData& Data, TConstArrayView<int32> TIDs);

	/**
	 * The connected regions of a triangle pool, grown from Seeds in their given order over the adjacency.
	 *
	 * A region is every pool triangle reachable from a seed; a seed already reached by an earlier region starts
	 * none. Regions come out in seed order and a region's triangles in visiting order, so two builds of one road
	 * agree. Pass the pool itself as the seeds to split it into its components.
	 */
	void ConnectedRegions(
		const FTriAdjacency& Adjacency,
		TConstArrayView<int32> Seeds,
		TFunctionRef<bool(int32)> InPool,
		TArray<TArray<int32>>& OutRegions);

	/** The diagonal of a triangle set's bounding box [cm] -- the size a threshold can compare on every road,
	 *  where a triangle count would mean something different at every mesh density. */
	double BoundsDiagonalCm(const FRoadTriangulationData& Data, TConstArrayView<int32> TIDs);
}

} // namespace MetaRoad
