/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "MetaRoadMeshBuild/RoadArrangementBuilder.h"

#include "MetaRoadMeshBuild/RoadTriangulationData.h"
#include "MetaRoadMeshBuild/RoadBuildFingerprint.h"
#include "MetaRoadMeshBuild/Refine/RoadBoundaryConditioner.h"

using namespace MetaRoad;

FRoadArrangementBuilder::FRoadArrangementBuilder(FRoadTriangulationData& InData, double VertexSnapTol)
	: Data(InData)
{
	// Created here and nowhere else, which is what makes the phase's lifetime total: BuildStages::Initialize used
	// to do this, before there was a type whose existence could mean "the arrangement is open".
	check(!Data.Arrangement.IsValid());
	Data.Arrangement = MakeUnique<MetaRoad::FArrangement2d>(
		FAxisAlignedBox2d{ FVector2d{Data.Bounds.Min}, FVector2d{Data.Bounds.Max} });
	Data.Arrangement->VertexSnapTol = VertexSnapTol;
}

FRoadArrangementBuilder::~FRoadArrangementBuilder()
{
	// A stage that bailed out never reached the explicit Close(). Syncing anyway costs a SetNum on a build that
	// has already failed, and keeps "the table is sized when the phase ends" true without exception.
	Close();
}

FLineInfo FRoadArrangementBuilder::InsertPolyline(const TArray<FVector2D>& Points, int GID)
{
	check(!bClosed);

	if (Points.Num() <= 1)
	{
		return FLineInfo{};
	}

	FLineInfo Info;
	Info.PID = Data.Arrangement->Graph.AllocateEdgePolylines();
	for (int i = 0; i < Points.Num() - 1; ++i)
	{
		BuildFingerprint::FeedArrangementSample(Data, Points[i]);
		Data.Arrangement->Insert(Points[i], Points[i + 1], GID, Info.PID);
	}
	BuildFingerprint::FeedArrangementSample(Data, Points.Last());

	Info.VID_A = Data.Arrangement->FindExistingVertex(Points[0]);
	Info.VID_B = Data.Arrangement->FindExistingVertex(Points.Last());

	if (Info.VID_A == Info.VID_B && Points.Num() <= 2)
	{
		Info.VID_B = -1;
	}

	return Info;
}

FLineInfo FRoadArrangementBuilder::InsertClosedRing(const TArray<FVector2D>& Points, int GID, const TBitArray<>* SkipSeg)
{
	check(!bClosed);

	FLineInfo Info;
	const int32 NumPts = Points.Num();
	Info.PID = Data.Arrangement->Graph.AllocateEdgePolylines();
	for (int32 i = 0; i < NumPts; ++i)
	{
		BuildFingerprint::FeedArrangementSample(Data, Points[i]);
		if (!SkipSeg || !(*SkipSeg)[i])
		{
			Data.Arrangement->Insert(Points[i], Points[(i + 1) % NumPts], GID, Info.PID);
		}
	}
	Info.VID_A = Info.VID_B = Data.Arrangement->FindExistingVertex(Points[0]);
	return Info;
}

void FRoadArrangementBuilder::AddConstraintEdge(const FVector2D& A, const FVector2D& B)
{
	check(!bClosed);

	// GID = Other, PID = -1: untracked on purpose. See IRoadConstraintSink for why a hook must not be able to
	// insert a TRACKED polyline instead.
	Data.Arrangement->Insert(A, B, MetaRoad::GUIFlags::Other, -1);
}

void FRoadArrangementBuilder::RecordLaneCurbCut(const FRoadLaneCurbCutRecord& Record)
{
	// No check(!bClosed): this writes nothing to the arrangement, so it is not part of the open phase's
	// invariant. It is a report, and the only reason it arrives through this interface at all is that the
	// hook that produces it already holds one.
	Data.LaneCurbCuts.Add(Record);
}

FLineInfo FRoadArrangementBuilder::InsertRingAsPolyline(const TArray<FVector2D>& Points, int GID)
{
	check(!bClosed);

	// See the header for why this is neither InsertPolyline nor InsertClosedRing, and why it feeds no sample.
	FLineInfo Info;
	Info.PID = Data.Arrangement->Graph.AllocateEdgePolylines();
	for (int i = 0; i < Points.Num() - 1; ++i)
	{
		Data.Arrangement->Insert(Points[i], Points[i + 1], GID, Info.PID);
	}
	Info.VID_A = Info.VID_B = Data.Arrangement->FindExistingVertex(Points[0]);
	return Info;
}

int32 FRoadArrangementBuilder::AllocatePolylineIdForExistingEdges()
{
	check(!bClosed);
	return Data.Arrangement->Graph.AllocateEdgePolylines();
}

void FRoadArrangementBuilder::AddSurfacePolygons(TArray<FRoadPolygonData>&& Fills)
{
	check(!bClosed);
	Data.SurfacePolygons.Append(MoveTemp(Fills));
}

bool FRoadArrangementBuilder::SplitConstraintNear(const FVector2D& Near, double Radius, FVector2D& OutPoint)
{
	check(!bClosed);

	FArrangement2d& Arrangement = *Data.Arrangement;
	const FDynamicGraph2d& Graph = Arrangement.Graph;

	const FVector2d Q(Near.X, Near.Y);
	const double RadiusSq = Radius * Radius;

	int32 BestEID = INDEX_NONE;
	double BestDistSq = RadiusSq;
	FVector2d BestPoint = Q;

	// A linear scan over the edges. The graph at this point in the phase is thousands of edges at most and a cut
	// asks this a couple of dozen times, so the cost is nothing next to the cost of getting the seam wrong; the
	// arrangement has a point hash but no edge index, and building one for this would be the larger change.
	for (int32 EID : Graph.EdgeIndices())
	{
		const FIndex2i EV = Graph.GetEdgeV(EID);
		const FVector2d A = Graph.GetVertex(EV.A);
		const FVector2d B = Graph.GetVertex(EV.B);

		const FVector2d AB = B - A;
		const double L2 = AB.SquaredLength();
		double T = (L2 > 1e-8) ? ((Q - A).Dot(AB) / L2) : 0.0;
		T = FMath::Clamp(T, 0.0, 1.0);

		const FVector2d P = A + AB * T;
		const double DistSq = (Q - P).SquaredLength();
		if (DistSq < BestDistSq)
		{
			BestDistSq = DistSq;
			BestEID = EID;
			BestPoint = P;
		}
	}

	if (BestEID == INDEX_NONE)
	{
		return false;
	}

	// Landing on a vertex that already exists: take it. Splitting there would write a coincident pair, and
	// FDelaunay2 drops one of them -- taking every constrained edge that referenced it out of the triangulation.
	const double MergeTol = FMath::Max(Arrangement.VertexSnapTol * 10.0, 1.0);
	const int32 Existing = Arrangement.FindNearestVertex(BestPoint, MergeTol);
	if (Existing >= 0)
	{
		const FVector2d V = Graph.GetVertex(Existing);
		OutPoint = FVector2D(V.X, V.Y);
		return true;
	}

	Arrangement.SplitEdgeAtPoint(BestEID, BestPoint);
	OutPoint = FVector2D(BestPoint.X, BestPoint.Y);
	return true;
}

void FRoadArrangementBuilder::AddCurbCutSite(FRoadCurbCutSite&& Site)
{
	check(!bClosed);
	if (!Site.IsValid())
	{
		return;
	}

	// The reject box the consumer tests against: the reachable stretch of ring, widened by how far the ramp
	// travels away from it. Built here so ApplyCurbCuts never has to look at the chain to know it can skip.
	Site.Influence = FBox2D(ForceInit);
	for (const FVector2D& P : Site.Chain)
	{
		Site.Influence += P;
	}
	Site.Influence = Site.Influence.ExpandBy(Site.Cut.Depth);

	Data.CurbCutSites.Add(MoveTemp(Site));
}

int32 FRoadArrangementBuilder::ConditionBoundaries(double MaxEdgeLength, int32 MaxNewVertices)
{
	check(!bClosed);
	return BoundaryConditioner::Run(*Data.Arrangement, MaxEdgeLength, MaxNewVertices);
}

int32 FRoadArrangementBuilder::ConditionBoundaries(
	TFunctionRef<double(const UE::Math::TVector2<double>&)> MaxEdgeLengthAt, int32 MaxNewVertices)
{
	check(!bClosed);
	return BoundaryConditioner::Run(*Data.Arrangement, MaxEdgeLengthAt, MaxNewVertices);
}

int32 FRoadArrangementBuilder::ConditionBoundaries(
	TFunctionRef<double(const UE::Math::TVector2<double>&)> MaxEdgeLengthAt,
	TFunctionRef<double(int32)> SeamLimitAt, int32 MaxNewVertices)
{
	check(!bClosed);
	return BoundaryConditioner::Run(*Data.Arrangement, MaxEdgeLengthAt, SeamLimitAt, MaxNewVertices);
}

void FRoadArrangementBuilder::Close()
{
	if (bClosed)
	{
		return;
	}
	bClosed = true;

	// THE HUG CONTRACT. Vertices3d is a PARALLEL 3D array keyed 1:1 by arrangement vertex-ID (VID): index i is the
	// 3D lift of graph vertex i. Every downstream reader relies on this identity -- MakeDelaunay2's
	// check(MaxVertexID == VertexCount), every Info/VID lookup, FSpatialQuery::Build, and every Pattern-A op's
	// check(NewVID == VID). Sizing it is what ENDS the open phase, which is why it lives here and not in a stage.
	Data.Vertices3d.SyncToGraph(Data.Arrangement->Graph);
}

// ---------------------------------------------------------------------------------------------------------

FRoadCompletionSink::FRoadCompletionSink(FRoadTriangulationData& InData)
	: Vertices(InData.Vertices3d)
	, FeatureLinePaths(InData.FeatureLineWeldedPaths)
	, Data(InData)
{
}

bool FRoadCompletionSink::TagMatchedPath(TArrayView<const FVector2d> Approx, const ArrangementMatch::FParams& Params,
                                         TArray<int>& InOutPath, int32 PID)
{
	FArrangement2d& Arrangement = *Data.Arrangement;

	// The postcondition is the whole reason this is a named operation rather than a handle. Vertices3d was sized
	// by Close() one phase ago and every boundary chain in this loop was recovered against THIS graph; a vertex or
	// an edge appearing here would invalidate both, and would do it silently.
	const int32 VertsBefore = Arrangement.Graph.MaxVertexID();
	const int32 EdgesBefore = Arrangement.Graph.EdgeCount();

	const bool bTagged = ArrangementMatch::RevalidateAndTagPath(Arrangement, Approx, Params, InOutPath, PID);

	checkf(Arrangement.Graph.MaxVertexID() == VertsBefore && Arrangement.Graph.EdgeCount() == EdgesBefore,
		TEXT("TagMatchedPath changed the graph (%d verts / %d edges -> %d / %d). Tagging must only stamp edges "
		     "that already exist -- Vertices3d was sized by Close() and every recovered VID chain predates this."),
		VertsBefore, EdgesBefore, Arrangement.Graph.MaxVertexID(), Arrangement.Graph.EdgeCount());

	return bTagged;
}
