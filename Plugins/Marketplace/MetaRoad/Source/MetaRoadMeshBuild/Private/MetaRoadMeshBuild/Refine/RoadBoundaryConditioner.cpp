/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "RoadBoundaryConditioner.h"
#include "MetaRoadModule.h"
#include "MetaRoadMeshBuild/Geometry/Arrangement2d.h"

using namespace MetaRoad;
using namespace UE::Geometry;

int32 MetaRoad::BoundaryConditioner::Run(FArrangement2d& Arrangement, double MaxEdgeLength, int32 MaxNewVertices)
{
	if (MaxEdgeLength <= 0.0)
	{
		return 0;
	}
	return Run(Arrangement, [MaxEdgeLength](const FVector2d&) { return MaxEdgeLength; }, MaxNewVertices);
}

int32 MetaRoad::BoundaryConditioner::Run(FArrangement2d& Arrangement, FMaxEdgeLengthAt MaxEdgeLengthAt,
                                         int32 MaxNewVertices)
{
	// A build with no cross-scope joint answers "no override" for every edge, which is byte-for-byte the
	// behaviour this overload had before the seam limit existed.
	auto NoSeamLimit = [](int32) { return 0.0; };
	return Run(Arrangement, MaxEdgeLengthAt, NoSeamLimit, MaxNewVertices);
}

int32 MetaRoad::BoundaryConditioner::Run(FArrangement2d& Arrangement, FMaxEdgeLengthAt MaxEdgeLengthAt,
                                         FSeamLimitAt SeamLimitAt, int32 MaxNewVertices)
{
	if (MaxNewVertices <= 0)
	{
		return 0;
	}

	FDynamicGraph2d& Graph = Arrangement.Graph;

	// Snapshot the edge ids first: splitting appends edges, and every edge a split produces is already at the
	// target length -- with one exception, a MergeTol skip, which leaves one interval at double length and is
	// counted below rather than re-visited. (Iterating a container being appended to is not something to rely
	// on either.)
	TArray<int32> EdgesToVisit;
	EdgesToVisit.Reserve(Graph.MaxEdgeID());
	for (int32 EID : Graph.EdgeIndices())
	{
		EdgesToVisit.Add(EID);
	}

	int32 NumInserted = 0;
	int32 NumSkippedByMerge = 0;

	for (int32 EID : EdgesToVisit)
	{
		if (NumInserted >= MaxNewVertices)
		{
			break;
		}
		if (!Graph.IsEdge(EID))
		{
			continue; // paranoia: nothing here removes edges, but a split could in principle retire one
		}

		const FIndex2i EV = Graph.GetEdgeV(EID);
		const FVector2d A = Graph.GetVertex(EV.A);
		const FVector2d B = Graph.GetVertex(EV.B);

		// A cross-scope agreement REPLACES the field on this edge; see FSeamLimitAt for why it replaces rather
		// than clamps. Everywhere else the SMALLER of the two ends wins -- the header says why the conservative
		// choice is right when an edge spans a size transition.
		const double SeamOverride = SeamLimitAt(EID);
		const double MaxEdgeLength = SeamOverride > 0.0
			? SeamOverride
			: FMath::Min(MaxEdgeLengthAt(A), MaxEdgeLengthAt(B));
		if (MaxEdgeLength <= 0.0)
		{
			continue;
		}

		const double Length = (B - A).Length();
		const int32 NumIntervals = FMath::CeilToInt32(Length / MaxEdgeLength);
		if (NumIntervals < 2)
		{
			continue;
		}

		// Never place a split point on top of a vertex that already exists. SplitEdgeAtPoint writes the position
		// blindly, and a coincident pair is not a cosmetic problem: FDelaunay2 runs with
		// bAutomaticallyFixEdgesToDuplicateVertices = false, so it DROPS one of them, every constrained edge
		// referencing the dropped vertex then fails to insert, and the winding-number fill leaks through the gap
		// -- whole regions come out with the wrong winding and simply vanish from the surface.
		//
		// A skipped k leaves that one sub-interval at double length, which is a far better outcome than a lost
		// constraint. The remaining points are unaffected: they are still interpolated on the ORIGINAL segment,
		// and CurrentEID still spans from the last real split to B.
		const double MergeTol = FMath::Max(Arrangement.VertexSnapTol * 10.0, MaxEdgeLength * 0.02);

		// Walk the ORIGINAL segment, not the shrinking remainder, so the parts come out exactly equal;
		// interpolating on the remainder would bunch the points towards B.
		//
		// THE HALF TO CARRY ON WITH IS LOOKED UP, NEVER INFERRED.
		//
		// FDynamicGraph stores every edge as (min VID, max VID) -- add_edge sorts, replace_edge_vertex re-sorts,
		// CheckValidity asserts it (DynamicGraph.h:319, :635, :716). SplitEdge therefore retains the half at the
		// SMALLER-id endpoint and returns FEdgeSplitInfo::ENewBN for the larger one. And a split vertex always
		// gets the largest id going (nothing in this pipeline ever frees a vertex, so the free list stays empty),
		// which means ENewBN is the caller's B-side half on the FIRST split of a virgin edge and points
		// BACKWARDS on every one after it.
		//
		// Carrying ENewBN forward is what broke this the first time: from the second split on it subdivided the
		// NEAR part over and over while the points were still interpolated on the ORIGINAL segment, so the far
		// part survived at (N-2) steps with every later point sitting exactly ON it. FDelaunay2 refuses such an
		// edge as a constraint -- silently -- the winding-number fill leaks through the gap, and whole regions
		// vanish from the surface.
		//
		// FindEdge(VNew, EV.B) answers it directly: VNew is brand new and touches exactly the two halves, and
		// EV.B touches exactly one of them. It costs a walk of one vertex's edge list, and unlike "split from
		// the far end backwards" (also correct today) it does not quietly depend on the id-allocation order.
		int32 CurrentEID = EID;
		for (int32 k = 1; k < NumIntervals && NumInserted < MaxNewVertices; ++k)
		{
			const FVector2d P = A + (B - A) * (double(k) / double(NumIntervals));
			if (Arrangement.FindNearestVertex(P, MergeTol) >= 0)
			{
				++NumSkippedByMerge;
				continue;
			}
			const FIndex2i Split = Arrangement.SplitEdgeAtPoint(CurrentEID, P);
			const int32 NextEID = Graph.FindEdge(Split.A, EV.B);
			if (NextEID < 0)
			{
				break; // cannot happen by construction; stop rather than corrupt the arrangement
			}
			checkSlow(Graph.GetEdgeV(NextEID).Contains(EV.B));
			CurrentEID = NextEID;
			++NumInserted;
		}
	}

	// A skip is a quality loss, not a correctness one -- the surviving interval is double length but still has
	// no vertex on it, so the triangulation stays sound. Reported because it can only happen where a FOREIGN
	// vertex (a crossing road, a welded mark line) sits within MergeTol of a computed split point, i.e. exactly
	// at a junction, which is where a coarse interval is least welcome.
	if (NumSkippedByMerge > 0)
	{
		UE_LOG(LogMetaRoad, Verbose, TEXT("MetaRoad conditioner: %d split points skipped (a vertex was already there)"),
			NumSkippedByMerge);
	}

	return NumInserted;
}
