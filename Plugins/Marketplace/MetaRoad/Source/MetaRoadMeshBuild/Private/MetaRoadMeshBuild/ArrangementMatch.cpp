/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "MetaRoadMeshBuild/ArrangementMatch.h"

#include "Algo/Reverse.h"
#include "MetaRoadMeshBuild/Geometry/Arrangement2d.h"
#include "MetaRoadMeshBuild/ProceduralPolygon.h" // MetaRoad::GUIFlags

namespace MetaRoad
{
namespace ArrangementMatch
{

/** Closest point on Poly to Pt: its arc-length parameter (OutS) and the distance to it (OutDist). */
static void ProjectOntoPolyline(const FVector2d& Pt, TArrayView<const FVector2d> Poly, double& OutS, double& OutDist)
{
	double BestDistSq = TNumericLimits<double>::Max();
	double BestS = 0.0;
	double Acc = 0.0;

	for (int32 i = 0; i + 1 < Poly.Num(); ++i)
	{
		const FVector2d A = Poly[i];
		const FVector2d AB = Poly[i + 1] - A;
		const double LenSq = AB.SizeSquared();
		const double Len = FMath::Sqrt(LenSq);

		double T = 0.0;
		if (LenSq > UE_DOUBLE_SMALL_NUMBER)
		{
			T = FMath::Clamp(FVector2d::DotProduct(Pt - A, AB) / LenSq, 0.0, 1.0);
		}

		const double DistSq = FVector2d::DistSquared(Pt, A + AB * T);
		if (DistSq < BestDistSq)
		{
			BestDistSq = DistSq;
			BestS = Acc + Len * T;
		}
		Acc += Len;
	}

	OutS = BestS;
	OutDist = FMath::Sqrt(BestDistSq);
}

/**
 * Deviation charged to one edge. Sampling only the two ENDPOINTS is not enough: a straight edge chording a curved
 * approximation has both ends ON it and its whole excursion in between, so it would be charged ~zero and become the
 * cheapest path outright — exactly the "cut the corner" the deviation weight exists to prevent. Simpson over the
 * midpoint is the minimum that makes the cost measure the area between path and approximation, as the header claims.
 */
static double EdgeDeviation(const FDynamicGraph2d& Graph, int U, int V, double DevU, double DevV,
	TArrayView<const FVector2d> Approx)
{
	double MidS = 0.0, MidDev = 0.0;
	ProjectOntoPolyline(0.5 * (Graph.GetVertex(U) + Graph.GetVertex(V)), Approx, MidS, MidDev);
	return (DevU + 4.0 * MidDev + DevV) / 6.0;
}

/**
 * An edge may be walked unless it carries no group at all (AppendEdge's -1 default). GIDs are OR-combined on
 * overlapping inserts and lane GID 0 is a legitimate zone (Marking/Median/Parking/Tram), so this can only EXCLUDE --
 * never identify. See the header.
 *
 * CenterLine is deliberately WALKABLE here, unlike in OpUtils::FindBoundaries' filter (RoadBaseOp.cpp:490) that this
 * was first modelled on. That filter answers "is this edge a surface boundary?" -- and a width-less reference line is
 * not. Matching answers a different question: "does the road mesh have real vertices on this edge?" -- and it does. A
 * spline magnetized to a road's control points follows the reference line, and only walking it shares those exact
 * vertices; sampling the same curve independently leaves a cracked seam, since the road samples it to its own
 * tolerances. Routing away from the intended edge is prevented by the deviation cost, not by hiding geometry.
 */
static bool IsWalkableEdge(int GID)
{
	return GID >= 0;
}

/** One attempt at a fixed corridor radius. */
static bool TryMatch(const FArrangement2d& Arrangement, TArrayView<const FVector2d> ApproxPolyline,
	int32 VidA, int32 VidB, const FParams& Params, double CorridorRadius, TArray<int>& OutVIDs, FReport& Report)
{
	OutVIDs.Reset();
	Report.RadiusTried = CorridorRadius;
	Report.CorridorVertices = 0;
	Report.bPathFound = false;
	Report.BestMeanDeviation = -1.0;

	const FDynamicGraph2d& Graph = Arrangement.Graph;

	// ---- Corridor: vertices near the approximation. Bounds the search; the deviation cost, not this, is what picks
	// the right edge among those inside it.
	//
	// Query points are stepped ALONG the approximation, not taken from its vertices: the corridor is a union of discs,
	// so vertices further apart than 2*CorridorRadius would leave gaps between them and disconnect it. The
	// approximation is free to be sparse -- an analytically sampled straight edge is just two points metres apart.
	TSet<int> Corridor;
	auto GatherAround = [&](const FVector2d& Query)
	{
		auto DistSqFunc = [&Graph, &Query](const int& VID) { return FVector2d::DistSquared(Graph.GetVertex(VID), Query); };
		for (const TPair<int, double>& Hit : Arrangement.PointHash.FindAllInRadius(Query, CorridorRadius, DistSqFunc))
		{
			if (Graph.IsVertex(Hit.Key))
			{
				Corridor.Add(Hit.Key);
			}
		}
	};

	const double QueryStep = FMath::Max(CorridorRadius, 1.0);
	GatherAround(ApproxPolyline[0]);
	for (int32 i = 0; i + 1 < ApproxPolyline.Num(); ++i)
	{
		const FVector2d A = ApproxPolyline[i];
		const FVector2d AB = ApproxPolyline[i + 1] - A;
		const double Len = AB.Length();
		const int32 Steps = FMath::Max(1, FMath::CeilToInt32(Len / QueryStep));
		for (int32 s = 1; s <= Steps; ++s)
		{
			GatherAround(A + AB * ((double)s / (double)Steps));
		}
	}
	Corridor.Add(VidA);
	Corridor.Add(VidB);
	Report.CorridorVertices = Corridor.Num();

	// ---- Project every candidate onto the approximation: S drives the monotonic guard, Dev drives the cost.
	TMap<int, double> SParam;
	TMap<int, double> Dev;
	SParam.Reserve(Corridor.Num());
	Dev.Reserve(Corridor.Num());
	for (int VID : Corridor)
	{
		double S = 0.0, D = 0.0;
		ProjectOntoPolyline(Graph.GetVertex(VID), ApproxPolyline, S, D);
		SParam.Add(VID, S);
		Dev.Add(VID, D);
	}

	// ---- Adjacency over corridor edges only, directed and pruned by progress along the approximation.
	TMap<int, TArray<TPair<int, double>>> Adj;
	for (int U : Corridor)
	{
		for (int EID : Graph.VtxEdgesItr(U))
		{
			if (!IsWalkableEdge(Graph.GetEdgeGroup(EID)))
			{
				continue;
			}
			const FIndex2i E = Graph.GetEdgeV(EID);
			const int V = (E.A == U) ? E.B : E.A;
			if (!Corridor.Contains(V) || SParam[V] < SParam[U] - Params.BacktrackTolerance)
			{
				continue;
			}
			const double Len = Graph.GetEdgeSegment(EID).Length();
			const double MeanDev = EdgeDeviation(Graph, U, V, Dev[U], Dev[V], ApproxPolyline);
			Adj.FindOrAdd(U).Add(TPair<int, double>(V, Len * (1.0 + Params.DeviationWeight * MeanDev)));
		}
	}

	// ---- Dijkstra over the pruned, deviation-weighted graph.
	auto Pred = [](const TPair<double, int>& L, const TPair<double, int>& R) { return L.Key < R.Key; };
	TMap<int, double> Dist;
	TMap<int, int> Prev;
	TSet<int> Visited;
	TArray<TPair<double, int>> Heap;
	Dist.Add(VidA, 0.0);
	Heap.HeapPush(TPair<double, int>(0.0, VidA), Pred);
	while (Heap.Num() > 0)
	{
		TPair<double, int> Top;
		Heap.HeapPop(Top, Pred);
		const int U = Top.Value;
		if (Visited.Contains(U))
		{
			continue;
		}
		Visited.Add(U);
		if (U == VidB)
		{
			break;
		}
		if (const TArray<TPair<int, double>>* Nbrs = Adj.Find(U))
		{
			for (const TPair<int, double>& N : *Nbrs)
			{
				const double ND = Top.Key + N.Value;
				const double* Cur = Dist.Find(N.Key);
				if (!Cur || ND < *Cur)
				{
					Dist.Add(N.Key, ND);
					Prev.Add(N.Key, U);
					Heap.HeapPush(TPair<double, int>(ND, N.Key), Pred);
				}
			}
		}
	}

	if (!Dist.Contains(VidB))
	{
		return false; // no route inside the corridor (disconnected, or the monotonic guard cut every way through)
	}
	Report.bPathFound = true;

	int Cur = VidB;
	OutVIDs.Add(Cur);
	while (Cur != VidA)
	{
		const int* P = Prev.Find(Cur);
		if (!P)
		{
			OutVIDs.Reset();
			return false;
		}
		Cur = *P;
		OutVIDs.Add(Cur);
	}
	Algo::Reverse(OutVIDs); // VidA -> VidB

	if (OutVIDs.Num() < 2)
	{
		OutVIDs.Reset();
		return false;
	}

	// ---- Reject a path that technically connects but does not actually follow the approximation.
	double TotalLen = 0.0;
	double WeightedDev = 0.0;
	for (int32 k = 0; k + 1 < OutVIDs.Num(); ++k)
	{
		const int EID = Graph.FindEdge(OutVIDs[k], OutVIDs[k + 1]);
		const double Len = (EID != FDynamicGraph2d::InvalidID) ? Graph.GetEdgeSegment(EID).Length() : 0.0;
		TotalLen += Len;
		// Same estimator as the cost above, on purpose: a guard that measures deviation differently from the cost it
		// guards can reject the very path the cost just chose.
		WeightedDev += Len * EdgeDeviation(Graph, OutVIDs[k], OutVIDs[k + 1], Dev[OutVIDs[k]], Dev[OutVIDs[k + 1]], ApproxPolyline);
	}
	if (TotalLen > UE_DOUBLE_SMALL_NUMBER)
	{
		Report.BestMeanDeviation = WeightedDev / TotalLen;
		if (Report.BestMeanDeviation > Params.MaxMeanDeviation)
		{
			OutVIDs.Reset();
			return false;
		}
	}

	return true;
}

void ProjectOnPolyline(TArrayView<const FVector2d> Poly, const FVector2d& Pt, int32& OutSeg, double& OutT)
{
	OutSeg = 0;
	OutT = 0.0;
	double BestDistSq = TNumericLimits<double>::Max();

	for (int32 i = 0; i + 1 < Poly.Num(); ++i)
	{
		const FVector2d AB = Poly[i + 1] - Poly[i];
		const double LenSq = AB.SizeSquared();
		const double T = LenSq > UE_DOUBLE_SMALL_NUMBER
			? FMath::Clamp(FVector2d::DotProduct(Pt - Poly[i], AB) / LenSq, 0.0, 1.0)
			: 0.0;
		const double DistSq = FVector2d::DistSquared(Pt, Poly[i] + AB * T);
		if (DistSq < BestDistSq)
		{
			BestDistSq = DistSq;
			OutSeg = i;
			OutT = T;
		}
	}
}

int32 FindPinnedVertex(const FArrangement2d& Arrangement, const FVector2d& Pt, double SearchRadius)
{
	const int32 VID = Arrangement.FindExistingVertex(Pt);
	return VID >= 0 ? VID : Arrangement.FindNearestVertex(Pt, SearchRadius);
}

bool MatchPolyline(const FArrangement2d& Arrangement, TArrayView<const FVector2d> ApproxPolyline,
	int32 VidA, int32 VidB, const FParams& Params, TArray<int>& OutVIDs, FReport* OutReport)
{
	OutVIDs.Reset();
	FReport Local;
	FReport& Report = OutReport ? *OutReport : Local;
	Report = FReport{};

	const FDynamicGraph2d& Graph = Arrangement.Graph;
	if (ApproxPolyline.Num() < 2 || VidA == VidB || !Graph.IsVertex(VidA) || !Graph.IsVertex(VidB))
	{
		return false;
	}

	// Escalate the corridor until the target is reachable. Stopping at the first success means the tightest corridor
	// that connects wins, so a well-fitted span still matches locally while a badly-fitted one (a Hermite that misses
	// a strongly curved edge by metres) is not rejected outright.
	double R = FMath::Max(Params.CorridorRadius, 1.0);
	const double MaxR = FMath::Max(R, Params.MaxCorridorRadius);
	while (true)
	{
		if (TryMatch(Arrangement, ApproxPolyline, VidA, VidB, Params, R, OutVIDs, Report))
		{
			return true;
		}
		if (R >= MaxR)
		{
			return false; // Report describes the widest attempt -- the most informative one
		}
		R = FMath::Min(R * 2.0, MaxR);
	}
}

bool RevalidateAndTagPath(FArrangement2d& Arrangement, TArrayView<const FVector2d> Approx,
	const FParams& Params, TArray<int>& InOutPath, int32 PID)
{
	if (InOutPath.Num() < 2)
	{
		return false;
	}

	FDynamicGraph2d& Graph = Arrangement.Graph;

	// Re-validate: a later insert may have split one of the stored path's edges, leaving two consecutive VIDs no longer
	// adjacent. Re-match in that case -- the path can only have GAINED vertices since, never lost them (nothing between
	// the original match and here removes geometry). InOutPath's own endpoints are the pinned VidA/VidB.
	bool bPathValid = true;
	for (int32 k = 0; bPathValid && k + 1 < InOutPath.Num(); ++k)
	{
		bPathValid = Graph.FindEdge(InOutPath[k], InOutPath[k + 1]) != FDynamicGraph2d::InvalidID;
	}

	if (!bPathValid)
	{
		const int32 VidA = InOutPath[0];
		const int32 VidB = InOutPath.Last();
		if (!MatchPolyline(Arrangement, Approx, VidA, VidB, Params, InOutPath))
		{
			return false;
		}
	}

	// Tag the EXISTING edges along the path with PID (no re-insert -> no new vertices / splits). After the check/re-match
	// above every pair is adjacent, so FindEdge cannot miss here; the guard is purely defensive.
	for (int32 k = 0; k + 1 < InOutPath.Num(); ++k)
	{
		const int EID = Graph.FindEdge(InOutPath[k], InOutPath[k + 1]);
		if (EID != FDynamicGraph2d::InvalidID)
		{
			Graph.AppendEdgePolylinesID(EID, PID);
		}
	}

	return true;
}

} // namespace ArrangementMatch
} // namespace MetaRoad
