/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "MetaRoadMeshBuild/Spatial/RoadPolygonIndex.h"
#include "MetaRoadMeshBuild/Spatial/RoadSegmentIndex.h"

namespace MetaRoad
{
	struct FRoadTriangulationData;

/**
 * How close a generated point may come to things that already exist. POLICY, so it is passed PER CALL rather
 * than baked into the sink: the two producers genuinely need different numbers, and the previous scheme's bug
 * was exactly that one radius served two purposes it could not serve at once.
 */
struct FRoadPointAdmission
{
	/** Minimum distance to ANY existing vertex. Also the guard against a coincident vertex, which FDelaunay2
	 *  would DROP (it runs with bAutomaticallyFixEdgesToDuplicateVertices = false), taking every constraint
	 *  that referenced it -- so this must stay far above FArrangement2d::VertexSnapTol. */
	double RPack = 0.0;

	/** Minimum distance to ANY constrained edge. */
	double DSeg = 0.0;
};

/**
 * FRoadSurfacePointSink -- the one guarded way to add a generated vertex to the arrangement.
 *
 * It does not decide WHERE points go; it decides whether a proposed point may exist. Every producer
 * (aligned rows, Delaunay refinement, whatever comes next) proposes through it, which is what keeps the
 * invariants in one place instead of once per strategy:
 *
 *   * ONLY isolated vertices are added -- no edge is ever touched, so everything derived from edges stays
 *     valid (the recovered boundary VID chains, FeatureLineWeldedPaths, the cap-edge adjacency the edge
 *     profile keys on). Anything that must change an EDGE belongs in BoundaryConditioner instead.
 *   * every accepted point is attributed to a polygon and recorded in its InteriorSampleVIDs, which is what
 *     lets the claim stage guarantee ">=1 FRoadVertexInfo per vertex" -- the invariant whose violation
 *     hard-fails the build with "Mesh is broken";
 *   * one shared budget, so two producers cannot each spend the whole runaway backstop.
 *
 * THE REAL SAVING IS THE SHARED CONSTRUCTION, not TryInsert: the segment index covers every arrangement edge
 * and the polygon index every filling polygon, and building those twice would cost more than either producer.
 *
 * NOT the sink's job: growing Vertices3d. That happens ONCE, in the orchestrator, after every producer has
 * run -- doing it per producer is how a half-grown array reaches the claim stage.
 */
class FRoadSurfacePointSink
{
public:
	/** @param IndexCellSize bucket size for both indices; the grid pitch is the sensible value.
	 *  @param Budget        total points ALL producers may add. */
	FRoadSurfacePointSink(FRoadTriangulationData& InData, double IndexCellSize, int32 Budget);

	/** Closes the phase if a producer bailed out before doing so. Close() is idempotent. */
	~FRoadSurfacePointSink();

	/**
	 * END THE DENSITY PHASE: re-size Vertices3d from the graph -- the SECOND SyncToGraph, moved here verbatim
	 * from SurfaceDensify::Run. FRoadArrangementBuilder::Close() is not the last sizing in the build, so this
	 * phase needs a Close() of its own, for the same reason: the table is sized when the phase ends, without
	 * exception. That it used to sit after the refiner's early-out is exactly how a build where the rows
	 * inserted and the refiner returned early left the array short.
	 *
	 * It also asserts this phase's real invariant -- vertices may be APPENDED, edges may NOT. SegmentIndex is a
	 * one-shot snapshot taken in the constructor, and every boundary chain recovered at CompleteArrangement
	 * predates this phase; an edge appearing here invalidates both, silently.
	 */
	void Close();

	/**
	 * Admit P, or refuse it. Three tests, cheapest first: packing against existing vertices, clearance from
	 * constrained edges, then ownership.
	 *
	 * @param OwnerFallback used ONLY when no polygon contains P -- a junction "eye" is inside the surface but
	 *        claimed by nobody. Pass INDEX_NONE to require real containment.
	 * @return the new VID, or INDEX_NONE if refused.
	 */
	int32 TryInsert(const FVector2d& P, const FRoadPointAdmission& Rule, int32 OwnerFallback = INDEX_NONE);

	/** Owner of a point THIS pass inserted. Vertices3d[VID].Infos is only populated for vertices that existed
	 *  at CompleteArrangement time, so a producer inspecting its own output has to ask here instead. */
	const int32* FindInsertedOwner(int32 VID) const;

	const FRoadPolygonIndex& Polygons() const { return PolygonIndex; }

	int32 NumInserted() const { return Inserted; }
	int32 Remaining() const { return FMath::Max(0, Budget - Inserted); }
	bool  IsFull() const { return Remaining() <= 0; }

private:
	FRoadTriangulationData& Data;
	FRoadSegmentIndex SegmentIndex;
	FRoadPolygonIndex PolygonIndex;

	/** VID -> owning polygon, for the points this pass inserted. See FindInsertedOwner. */
	TMap<int32, int32> InsertedOwner;

	TArray<int32> QueryScratch;
	int32 Budget = 0;
	int32 Inserted = 0;

	/** Edge count when the phase opened -- Close() asserts it has not moved. */
	int32 EdgesAtOpen = 0;
	bool  bClosed = false;
};

} // namespace MetaRoad
