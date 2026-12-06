/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "RoadSurfacePointSink.h"
#include "MetaRoadMeshBuild/RoadTriangulationData.h"

using namespace MetaRoad;
using namespace UE::Geometry;

FRoadSurfacePointSink::FRoadSurfacePointSink(FRoadTriangulationData& InData, double IndexCellSize, int32 InBudget)
	: Data(InData), Budget(InBudget)
{
	const FDynamicGraph2d& Graph = Data.Arrangement->Graph;
	EdgesAtOpen = Graph.EdgeCount();

	// The segment index covers EVERY arrangement edge, because every one of them is a constraint for the final
	// triangulation. Built once and never rebuilt: nothing downstream of here adds an edge.
	TArray<int32> EdgeIds;
	EdgeIds.Reserve(Graph.MaxEdgeID());
	for (int32 EID : Graph.EdgeIndices())
	{
		EdgeIds.Add(EID);
	}
	SegmentIndex.Build(EdgeIds.Num(), [&Graph, &EdgeIds](int32 Slot, FVector2d& A, FVector2d& B)
	{
		const FIndex2i EV = Graph.GetEdgeV(EdgeIds[Slot]);
		A = Graph.GetVertex(EV.A);
		B = Graph.GetVertex(EV.B);
	}, IndexCellSize);

	// COARSER CELLS THAN THE SEGMENT INDEX, because the two answer differently shaped questions. A segment
	// query is "is anything within DSeg of me", a disc of well under one pitch, so its cells want to be about
	// that size. An ownership query is "which polygon contains this point" -- a polygon spans many pitches, so
	// cells at the segment scale would hold the same polygon over and over and cost memory for nothing.
	constexpr double PolygonCellsPerSegmentCell = 8.0;
	PolygonIndex.Build(Data, IndexCellSize * PolygonCellsPerSegmentCell);
}

FRoadSurfacePointSink::~FRoadSurfacePointSink()
{
	Close();
}

void FRoadSurfacePointSink::Close()
{
	if (bClosed)
	{
		return;
	}
	bClosed = true;

	// The phase's invariant, asserted rather than trusted: this pass may APPEND vertices, never edges.
	// SegmentIndex above is a snapshot taken when the phase opened, and every boundary VID chain was recovered
	// at CompleteArrangement -- an edge appearing here would invalidate both without any symptom until the
	// winding fill leaks.
	checkf(Data.Arrangement->Graph.EdgeCount() == EdgesAtOpen,
		TEXT("Densification changed an EDGE (%d -> %d). The segment index is a one-shot snapshot and every "
		     "recovered boundary chain predates this phase."),
		EdgesAtOpen, Data.Arrangement->Graph.EdgeCount());

	// The SECOND sizing of the table, and the reason this phase needs an end at all. It used to sit inside the
	// orchestrator after the refiner's early-out, which is how a build whose rows inserted but whose refiner
	// returned early left the array short of the graph.
	Data.Vertices3d.SyncToGraph(Data.Arrangement->Graph);
}

int32 FRoadSurfacePointSink::TryInsert(const FVector2d& P, const FRoadPointAdmission& Rule, int32 OwnerFallback)
{
	if (IsFull())
	{
		return INDEX_NONE;
	}

	// (a) PACKING. Hits the arrangement's own PointHash, which InsertNewIsolatedPointUnsafe updates
	// immediately -- so a candidate always sees every point accepted before it, including ones from the OTHER
	// producer. That is what makes batch insertion exact rather than approximate; no reservation grid needed.
	if (Data.Arrangement->FindNearestVertex(P, Rule.RPack) >= 0)
	{
		return INDEX_NONE;
	}

	// (b) CLEARANCE from constrained edges.
	if (SegmentIndex.HasSegmentWithin(P, Rule.DSeg, [](int32) { return true; }))
	{
		return INDEX_NONE;
	}

	// (c) OWNERSHIP. No separate boundary margin: (b) already keeps the point clear of every ring, because a
	// ring is made of constrained edges.
	int32 OwnerIndex = PolygonIndex.FindOwner(P);
	if (OwnerIndex == INDEX_NONE)
	{
		// The fallback exists for the junction "eye" -- a point inside the surface that no polygon claims. A point
		// inside a FILL'S HOLE is the opposite case: a polygon deliberately does not claim it, and the caller's
		// fallback (FindCornerOwner) would hand it the very fill that cut it out, because the corners it inspects
		// around a hole ARE that fill's own hole-ring vertices. Densifying a hole wastes vertices and then feeds
		// them to the island flood-fill, which paints the hole back in.
		if (PolygonIndex.IsInSimpleFillHole(P))
		{
			return INDEX_NONE;
		}
		OwnerIndex = OwnerFallback;
	}
	if (OwnerIndex == INDEX_NONE)
	{
		return INDEX_NONE;
	}

	const int32 VID = Data.Arrangement->InsertNewIsolatedPointUnsafe(P);
	Data.Polygons[OwnerIndex]->InteriorSampleVIDs.Add(VID);
	InsertedOwner.Add(VID, OwnerIndex);
	++Inserted;
	return VID;
}

const int32* FRoadSurfacePointSink::FindInsertedOwner(int32 VID) const
{
	return InsertedOwner.Find(VID);
}
