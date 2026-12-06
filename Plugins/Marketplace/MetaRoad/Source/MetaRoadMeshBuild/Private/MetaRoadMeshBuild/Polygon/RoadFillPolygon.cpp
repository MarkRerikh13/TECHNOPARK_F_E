/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "MetaRoadMeshBuild/ProceduralPolygon.h"
#include "MetaRoadMeshBuild/RoadArrangementBuilder.h"
#include "MetaRoadMeshBuild/ArrangementMatch.h"
#include "MetaRoadModule.h"
#include "MetaRoadSettings.h"
#include "Attributes/RoadLaneAttributePolygonCustomization.h"
#include "Attributes/RoadLaneAttributeSidewalkHeight.h"
#if METAROAD_PRO
#include "Attributes/RoadLaneAttributePolygon.h"
#endif
#include "MetaRoadMeshBuild/Utils/OpUtils.h"
#include "MetaRoadMeshBuild/Utils/CurveUtils.h"
#include "MetaRoadMeshBuild/RoadTriangulationData.h"
#include "DynamicMesh/DynamicMeshAttributeSet.h"
#include "Algo/MaxElement.h"
#include "Algo/MinElement.h"
#include "Misc/Optional.h"
#include "MetaRoadMeshBuild/Utils/GeomUtils.h"
#include "MetaRoadMeshBuild/PolylineRecovery.h" // FindPolyline (the phase-1 PID-chain recovery)

#define LOCTEXT_NAMESPACE "FProceduralPolygon"

using namespace MetaRoad;
#include "MetaRoadMeshBuild/Polygon/RoadPolygonCommon.h"

void FProceduralPolygon_Simple::MatchMagneticSpans(const TArray<FVector2D>& Points2D, const TArray<FMagneticSpan>& Spans,
	TBitArray<>& OutSkipSeg)
{
	// A span may only be skipped once we know we can tag a real path in its place. Skipping one we cannot tag leaves a
	// gap -> FindPolyline fails -> the fill adds no Infos -> its OWN already-inserted vertices are left unowned -> the
	// height pass rejects the whole mesh. So an unmatched span stays ordinary geometry.
	const MetaRoad::ArrangementMatch::FParams MatchParams;
	const int32 NumPts = Points2D.Num();

	for (const FMagneticSpan& Span : Spans)
	{
		if (!Points2D.IsValidIndex(Span.StartIndex) || !Points2D.IsValidIndex(Span.EndIndex) || Span.StartIndex == Span.EndIndex)
		{
			continue;
		}

		FMagneticSpanRec Rec;
		Rec.VidA = MetaRoad::ArrangementMatch::FindPinnedVertex(Owner.GetArrangement(), Points2D[Span.StartIndex]);
		Rec.VidB = MetaRoad::ArrangementMatch::FindPinnedVertex(Owner.GetArrangement(), Points2D[Span.EndIndex]);
		Rec.Span = Span;
		if (Rec.VidA < 0 || Rec.VidB < 0)
		{
			// EXPECTED, not a warning: magnetism is now an opt-in per-segment flag, so a magnetic span can have
			// ends that do not coincide with any road-mesh vertex — an unanchored segment, or one anchored to
			// another spline rather than the road. There is nothing to attach it to here, so it silently stays its
			// own geometry (best-effort). Only a span whose ends ARE on vertices but that fails to route is worth a
			// warning (below). (Road-corner-anchored ends are pinned onto their vertices, so they don't reach here.)
			continue;
		}

		// The span's own samples are the match QUERY: they approximate the target, and the path we want is the real
		// geometry underneath them.
		TArray<FVector2d> Approx;
		for (int32 j = Span.StartIndex; ; j = (j + 1) % NumPts)
		{
			Approx.Add(Points2D[j]);
			if (j == Span.EndIndex)
			{
				break;
			}
		}

		MetaRoad::ArrangementMatch::FReport Report;
		if (!MetaRoad::ArrangementMatch::MatchPolyline(Owner.GetArrangement(), Approx, Rec.VidA, Rec.VidB, MatchParams, Rec.Path, &Report))
		{
			// Name the actual cause: "no route" and "route too far off" want opposite fixes (connectivity /
			// walkability vs the deviation limit), and guessing between them wastes an editor round-trip.
			const FText Cause = Report.bPathFound
				? FText::Format(LOCTEXT("FProceduralPolygon_Simple_MagneticSpanTooFar",
					"best route deviates {0} cm on average (limit {1})"),
					FMath::RoundToInt(Report.BestMeanDeviation), FMath::RoundToInt(MatchParams.MaxMeanDeviation))
				: FText::Format(LOCTEXT("FProceduralPolygon_Simple_MagneticSpanNoRoute",
					"no route between them through walkable edges (corridor widened to {0} cm, {1} candidate vertices)"),
					FMath::RoundToInt(Report.RadiusTried), Report.CorridorVertices);

			ResultInfo.AddWarning({ 0, FText::Format(LOCTEXT("FProceduralPolygon_Simple_MagneticSpanNoMatch",
				"FProceduralPolygon_Simple: {0}: magnetic span VID {1}->{2} did not match: {3} -- falling back to its own geometry"),
				GetDescription(), Rec.VidA, Rec.VidB, Cause) });
			continue;
		}

		for (int32 j = Span.StartIndex; j != Span.EndIndex; j = (j + 1) % NumPts)
		{
			OutSkipSeg[j] = true;
		}
		MagneticSpanRecs.Add(MoveTemp(Rec));
	}
}

FProceduralPolygon_Simple::FProceduralPolygon_Simple(const FRoadTriangulationData& Owner, FRoadArrangementBuilder& Builder, int SimplePolygonIndex)
	: FProceduralPolygon(Owner)
	, SimplePolygonIndex(SimplePolygonIndex)
{
	ResultInfo = { EGeometryResultType::InProgress };

	const TArray<FVector>& Vertices = Owner.SurfacePolygons[SimplePolygonIndex].Vertices;

	// Curb cuts are anchored by arc length along the SOURCE ring (the producer's own Vertices, not the cleaned
	// Points2D below), so the prefix sums are built from it once and reused by every per-vertex evaluation.
	if (Owner.SurfacePolygons[SimplePolygonIndex].CurbCuts.Num() > 0 && Vertices.Num() >= 3)
	{
		MetaRoad::CurbCutRing::BuildArcLengths(Vertices, RingArcs);
	}

	TArray<FVector2D> Points2D;
	Points2D.Reserve(Vertices.Num());
	for (auto& It : Vertices)
	{
		Points2D.Add(FVector2D{ It });
	}

	// Match the magnetized spans BEFORE deciding anything else: whether this behaves as a magnetic fill or as a plain
	// one depends on whether a real path was actually found, not merely on spans being present. Road lanes + loops are
	// already inserted (they precede Simple polygons), so the target geometry is fully available here.
	const TArray<FMagneticSpan>& Spans = Owner.SurfacePolygons[SimplePolygonIndex].MagneticSpans;
	TBitArray<> SkipSeg(false, Points2D.Num());
	if (Spans.Num() > 0)
	{
		MatchMagneticSpans(Points2D, Spans, SkipSeg);
	}
	const bool bMagneticFill = MagneticSpanRecs.Num() > 0;

	if (!bMagneticFill)
	{
		// Collapse near-coincident vertices (exact closing dup, the loop seam, and any sub-tolerance
		// vertices) before triangulation — they otherwise produce degenerate sliver triangles / holes.
		// This MUST also run when spans were present but none matched: we then insert the full boundary like any
		// plain fill, and skipping the cleanup there is what leaves unfilled slivers. It is skipped only for a real
		// magnetic fill, whose span indices into Points2D the (index-shifting) cleanup would invalidate.
		GeomUtils::RemoveClosePolylineVertices(Points2D, GeomUtils::DefSnapDistance, /*bClosed*/ true);
		GeomUtils::RemovedPolylineSelfIntersection(Points2D);
	}

	FVector2D IntersectionPoint;
	FIndex2i IntersectionIndex;
	if (GeomUtils::FindPolylineSelfIntersection(Points2D, IntersectionPoint, IntersectionIndex))
	{
		ResultInfo.SetFailed(FText::Format(LOCTEXT("FProceduralPolygon_Simple_SelfIntersectionFailed", "FProceduralPolygon_Simple: {0}: Self intersection found"), GetDescription()));
		return;
	}

	if (!IntersectApproximation.UpdateAABBTree(Vertices))
	{
		ResultInfo.SetFailed(FText::Format(LOCTEXT("FProceduralPolygon_Simple_UpdateAABBTreeFailed", "FProceduralPolygon_Simple: {0}: UpdateAABBTree() failed"), GetDescription()));
		return;
	}

	int GID = SelectSurfaceGID(GetRoadZone());

	// A magnetic fill omits its matched spans here (SkipSeg) -- the real path is tagged in OnCompleteArrangement instead
	// of inserted; everything else is inserted as a normal closed ring.
	LineInfo = Builder.InsertClosedRing(Points2D, GID, bMagneticFill ? &SkipSeg : nullptr);

	if (!LineInfo.IsValid())
	{
		ResultInfo.SetFailed(FText::Format(LOCTEXT("FProceduralPolygon_Simple_OutsideLineFailed", "FProceduralPolygon_Simple: {0}: polygon failed "), GetDescription()));
		return;
	}

	// Holes go in AFTER the boundary of the same polygon and BEFORE its curb cuts. The order is byte-observable
	// (every VID downstream is assigned in insertion order) -- fix it and do not permute it.
	InsertHoleRings(Builder, Points2D, GID);

	InsertCurbCutContours(Builder, Points2D);

	ResultInfo.SetSuccess();
}

void FProceduralPolygon_Simple::InsertHoleRings(FRoadArrangementBuilder& Builder, const TArray<FVector2D>& OuterPoints2D, int GID)
{
	const FRoadPolygonData& Data = Owner.SurfacePolygons[SimplePolygonIndex];
	if (Data.Holes.Num() == 0)
	{
		return;
	}

	auto Reject = [this](int32 HoleIndex, const FText& Reason)
	{
		ResultInfo.AddWarning({ 0, FText::Format(LOCTEXT("FProceduralPolygon_Simple_HoleRejected",
			"FProceduralPolygon_Simple: {0}: hole {1} {2} -- dropped, the fill is solid there"),
			GetDescription(), HoleIndex, Reason) });
	};

	// The CLEANED boundary, not Data.Vertices: a hole has to be inside what actually went into the arrangement,
	// which after RemoveClosePolylineVertices / RemovedPolylineSelfIntersection is not quite the producer's ring.
	// (Same reason InsertCurbCutContours takes RingPoints2D rather than re-deriving it.)
	const FPolygon2d OuterPoly(OuterPoints2D);

	HoleLineInfos.Reserve(Data.Holes.Num());
	HolePoints2D.Reserve(Data.Holes.Num());

	for (int32 HoleIndex = 0; HoleIndex < Data.Holes.Num(); ++HoleIndex)
	{
		const TArray<FVector>& Source = Data.Holes[HoleIndex].Vertices;
		if (Source.Num() < 3)
		{
			Reject(HoleIndex, LOCTEXT("FProceduralPolygon_Simple_HoleTooFewPoints", "has fewer than 3 vertices"));
			continue;
		}

		TArray<FVector2D> Ring;
		Ring.Reserve(Source.Num());
		for (const FVector& V : Source)
		{
			Ring.Add(FVector2D{ V });
		}

		// The same cleanup the boundary gets, and UNCONDITIONALLY -- unlike the boundary there is no magnetic-span
		// exemption to make: FMagneticSpan indices address Vertices, i.e. the OUTER ring only, so this
		// index-shifting cleanup has nothing to invalidate here.
		GeomUtils::RemoveClosePolylineVertices(Ring, GeomUtils::DefSnapDistance, /*bClosed*/ true);
		GeomUtils::RemovedPolylineSelfIntersection(Ring);
		if (Ring.Num() < 3)
		{
			Reject(HoleIndex, LOCTEXT("FProceduralPolygon_Simple_HoleDegenerate", "collapsed to fewer than 3 vertices"));
			continue;
		}

		FVector2D IntersectionPoint;
		FIndex2i IntersectionIndex;
		if (GeomUtils::FindPolylineSelfIntersection(Ring, IntersectionPoint, IntersectionIndex))
		{
			Reject(HoleIndex, LOCTEXT("FProceduralPolygon_Simple_HoleSelfIntersects", "self-intersects"));
			continue;
		}

		const FPolygon2d HolePoly(Ring);

		// STRICTLY inside: FPolygon2d::Contains(FPolygon2d) is all-vertices-inside AND no edge crossing, so a hole
		// coincident with, touching or straddling the boundary is rejected here. That matters more than it looks --
		// a hole equal to the boundary leaves an EMPTY annulus, GetFilledTriangles then returns nothing, the fill
		// claims no triangle, and its own already-inserted vertices end up owned by nobody, which hard-fails the
		// whole scope at the height pass with "Mesh is broken".
		if (!OuterPoly.Contains(HolePoly))
		{
			Reject(HoleIndex, LOCTEXT("FProceduralPolygon_Simple_HoleNotInside", "is not strictly inside the boundary"));
			continue;
		}

		// Overlapping holes: reject the LATER one. Two overlapping CW rings sum to winding -2 in their intersection,
		// which cancels back to a FILLED island inside the hole under NonZeroWinding -- a sliver nobody authored.
		// Merging them would need a boolean and belongs to the editor, not to the build.
		bool bOverlaps = false;
		for (const TArray<FVector2D>& Accepted : HolePoints2D)
		{
			if (FPolygon2d(Accepted).Overlaps(HolePoly))
			{
				bOverlaps = true;
				break;
			}
		}
		if (bOverlaps)
		{
			Reject(HoleIndex, LOCTEXT("FProceduralPolygon_Simple_HoleOverlaps", "overlaps another hole"));
			continue;
		}

		// The SAME GID as the boundary: a hole edge IS a surface boundary (the surface ends there), so it has to
		// read as one to FindBoundaries' `GID != CenterLine` filter and to the boundary vertex-colour pass. Its own
		// PID -- which InsertClosedRing allocates per call -- is what makes it recoverable independently.
		const FLineInfo Info = Builder.InsertClosedRing(Ring, GID);
		if (!Info.IsValid())
		{
			Reject(HoleIndex, LOCTEXT("FProceduralPolygon_Simple_HoleInsertFailed", "could not be inserted"));
			continue;
		}

		HoleLineInfos.Add(Info);
		HolePoints2D.Add(MoveTemp(Ring));
	}
}


bool FProceduralPolygon_Simple::OnCompleteArrangement(FRoadCompletionSink& Sink)
{
	if (ResultInfo.HasFailed())
	{
		return false;
	}

	// Magnetized-fill tagging stage: every span here MATCHED a real path at ctor time (and only then were its own
	// approximate segments skipped). Tag that path with THIS polygon's PID so FindPolyline recovers the boundary along
	// the REAL road-lane geometry (curb-cut / crossing vertices included). Tagging EXISTING edges (FindEdge +
	// AppendEdgePolylinesID) adds NO new vertices / splits -> Vertices3d (sized in RoadBaseOp before this loop) stays
	// valid.
	//
	// The stored path can still go stale: a LATER Simple polygon's ctor may have split one of its edges, leaving two
	// consecutive VIDs no longer adjacent. Re-match in that case -- the path can only have gained vertices since, never
	// lost them, because nothing between the ctors and here removes geometry.
	if (MagneticSpanRecs.Num() > 0)
	{
		const TArray<FVector>& Vertices = Owner.SurfacePolygons[SimplePolygonIndex].Vertices;
		const int32 NumPts = Vertices.Num();
		const MetaRoad::ArrangementMatch::FParams MatchParams;

		for (FMagneticSpanRec& Rec : MagneticSpanRecs)
		{
			// The span's own samples are the re-match query (used by the helper only if a later insert split the stored
			// path). Wraps around the closed fill boundary between Start/End.
			TArray<FVector2d> Approx;
			for (int32 j = Rec.Span.StartIndex; ; j = (j + 1) % NumPts)
			{
				Approx.Add(FVector2D(Vertices[j]));
				if (j == Rec.Span.EndIndex)
				{
					break;
				}
			}

			// Re-validate the ctor-time match against the final graph and tag the real path with THIS fill's PID so
			// FindPolyline recovers the boundary along the real road-lane geometry. Tagging existing edges adds NO new
			// vertices -> Vertices3d (sized in RoadBaseOp before this loop) stays valid.
			if (!Sink.TagMatchedPath(Approx, MatchParams, Rec.Path, LineInfo.PID))
			{
				// The ctor already skipped this span on the strength of the earlier match, so there is no geometry
				// to fall back to -- the boundary keeps its gap and FindPolyline below drops the fill.
				ResultInfo.AddWarning({ 0, FText::Format(LOCTEXT("FProceduralPolygon_Simple_MagneticSpanUnresolved",
					"FProceduralPolygon_Simple: {0}: magnetic span VID {1}->{2} matched at ctor time but no longer resolves"),
					GetDescription(), Rec.VidA, Rec.VidB) });
				continue;
			}
		}
	}

	if (!FindPolyline(Owner.GetGraph(), LineInfo, LineVertices))
	{
		ResultInfo.SetFailed(FText::Format(LOCTEXT("FProceduralPolygon_Simple_InsideLineNotFound", "FProceduralPolygon_Simple: {0}: line not found after arrangement"), GetDescription()));
		return false;
	}

	BuildClosedRingBoundary(Sink.Vertices);

	// Holes, each recovered from its OWN PID. A hole that cannot be recovered is DROPPED WITH A WARNING, neither
	// silently nor fatally:
	//   * silently is what an EMPTY Holes[] entry would be -- MergeBoundaries appends nothing for one, so the fill
	//     would come out solid and no line of log would say so;
	//   * fatally (SetFailed + return false, the boundary's policy) leaves Boundary empty -> IsPolyline() -> the
	//     polygon claims NOTHING -> its boundary AND hole vertices are unowned -> "Mesh is broken" fails the whole
	//     (AMetaRoad, SubGroup) scope over one bad hole in one marking.
	// Dropping keeps every inserted vertex owned (the now-solid claim covers the hole ring too), so the build stays
	// valid and the difference from the authored shape is announced.
	for (int32 i = 0; i < HoleLineInfos.Num(); ++i)
	{
		if (!BuildClosedRingHole(Sink.Vertices, HoleLineInfos[i]))
		{
			ResultInfo.AddWarning({ 0, FText::Format(LOCTEXT("FProceduralPolygon_Simple_HoleNotFound",
				"FProceduralPolygon_Simple: {0}: hole {1} could not be recovered after arrangement -- the fill is solid there"),
				GetDescription(), i) });
		}
	}

	return true;
}

double FProceduralPolygon_Simple::EvaluateHeightAt2D(const FVector2d& V2d) const
{
	const FRoadPolygonData& Data = Owner.SurfacePolygons[SimplePolygonIndex];
	const int32 N = Data.Vertices.Num();

	// Boundary vertices lie ON the ring -> project + lerp the bracketing per-vertex heights (EXACT). Interior
	// (Steiner) vertices lie strictly inside -> mean-value coordinates (Floater 2003), a smooth field that
	// degenerates to linear on the boundary. First the projection (also classifies boundary vs interior).
	double BestDistSq = TNumericLimits<double>::Max();
	int32 BestSeg = 0;
	double BestT = 0.0;
	for (int32 i = 0; i < N; ++i)
	{
		const FVector& VA = Data.Vertices[i];
		const FVector& VB = Data.Vertices[(i + 1) % N];
		const double ABx = VB.X - VA.X;
		const double ABy = VB.Y - VA.Y;
		const double L2 = ABx * ABx + ABy * ABy;
		double T = (L2 > 1e-8) ? (((V2d.X - VA.X) * ABx + (V2d.Y - VA.Y) * ABy) / L2) : 0.0;
		T = FMath::Clamp(T, 0.0, 1.0);
		const double Px = VA.X + ABx * T;
		const double Py = VA.Y + ABy * T;
		const double DSq = (V2d.X - Px) * (V2d.X - Px) + (V2d.Y - Py) * (V2d.Y - Py);
		if (DSq < BestDistSq)
		{
			BestDistSq = DSq;
			BestSeg = i;
			BestT = T;
		}
	}

	// Boundary (projection distance ~0): exact linear interp along the edge.
	if (BestDistSq <= 1.0) // 1cm^2
	{
		return FMath::Lerp(Data.VertexHeights[BestSeg], Data.VertexHeights[(BestSeg + 1) % N], BestT);
	}

	// Interior (Steiner) vertex: mean-value coordinates over the ring. h(P) = sum(w_i * h_i) / sum(w_i), where
	// w_i = (tan(g_{i-1}/2) + tan(g_i/2)) / r_i and g_i is the angle at P subtended by ring edge i. Smooth, valid
	// for concave rings, winding-agnostic (the ratio normalizes signs). Coincidence-guarded + clamped to the ring's
	// [min,max] height (kills reflex-corner overshoot). tan(g_i/2) = cross_i / (r_i*r_{i+1} + dot_i) (signed).
	TArray<double> R;
	R.SetNumUninitialized(N);
	for (int32 i = 0; i < N; ++i)
	{
		const double dx = Data.Vertices[i].X - V2d.X;
		const double dy = Data.Vertices[i].Y - V2d.Y;
		R[i] = FMath::Sqrt(dx * dx + dy * dy);
		if (R[i] < 1e-6)
		{
			return Data.VertexHeights[i]; // P coincides with a ring vertex
		}
	}
	TArray<double> TanHalf;
	TanHalf.SetNumUninitialized(N);
	for (int32 i = 0; i < N; ++i)
	{
		const int32 j = (i + 1) % N;
		const double uix = Data.Vertices[i].X - V2d.X, uiy = Data.Vertices[i].Y - V2d.Y;
		const double ujx = Data.Vertices[j].X - V2d.X, ujy = Data.Vertices[j].Y - V2d.Y;
		const double Dot = uix * ujx + uiy * ujy;
		const double Cross = uix * ujy - uiy * ujx;
		const double Denom = R[i] * R[j] + Dot;
		TanHalf[i] = (FMath::Abs(Denom) > 1e-9) ? (Cross / Denom) : 0.0;
	}
	double SumW = 0.0, SumWH = 0.0;
	double MinH = Data.VertexHeights[0], MaxH = Data.VertexHeights[0];
	for (int32 i = 0; i < N; ++i)
	{
		const int32 iPrev = (i + N - 1) % N;
		const double W = (TanHalf[iPrev] + TanHalf[i]) / R[i];
		SumW += W;
		SumWH += W * Data.VertexHeights[i];
		MinH = FMath::Min(MinH, Data.VertexHeights[i]);
		MaxH = FMath::Max(MaxH, Data.VertexHeights[i]);
	}
	const double Result = (FMath::Abs(SumW) > 1e-12) ? (SumWH / SumW) : Data.VertexHeights[BestSeg];
	return FMath::Clamp(Result, MinH, MaxH);
}

void FProceduralPolygon_Simple::InsertCurbCutContours(FRoadArrangementBuilder& Builder, const TArray<FVector2D>& RingPoints2D)
{
	const FRoadPolygonData& Data = Owner.SurfacePolygons[SimplePolygonIndex];
	if (Data.CurbCuts.Num() == 0 || RingArcs.Num() < 2)
	{
		return;
	}

	const double RingLength = RingArcs.Last();
	const double Sign = MetaRoad::CurbCutRing::InwardSign(Data.Vertices);
	const FPolygon2d RingPoly(RingPoints2D);

	// Built once, outside the per-cut loop.
	TArray<FPolygon2d> HolePolys;
	HolePolys.Reserve(HolePoints2D.Num());
	for (const TArray<FVector2D>& Hole : HolePoints2D)
	{
		HolePolys.Emplace(Hole);
	}

	// "Inside the SURFACE", not merely inside the ring. Inside a hole is OUTSIDE the surface: the fill claims
	// nothing there, so a vertex placed in it would belong to no polygon and hard-fail the height pass -- exactly
	// the failure the outside-the-ring rejection below was written for.
	auto IsInSurface = [&RingPoly, &HolePolys](const FVector2D& P)
	{
		const FVector2d P2d(P.X, P.Y);
		if (!RingPoly.Contains(P2d))
		{
			return false;
		}
		for (const FPolygon2d& Hole : HolePolys)
		{
			if (Hole.Contains(P2d))
			{
				return false;
			}
		}
		return true;
	};

	auto ToWorld = [&](double S, double Inward)
	{
		return MetaRoad::CurbCutRing::SampleInward(Data.Vertices, RingArcs, S, Inward, Sign);
	};

	for (const FRoadCurbCutPlacement& Placement : Data.CurbCuts)
	{
		const FRoadCurbCut& Cut = Placement.Cut;
		if (Cut.Depth <= UE_DOUBLE_SMALL_NUMBER)
		{
			continue;
		}

		// FIRST, and unconditionally: the site is the HEIGHT field, the contour below is only the crease geometry
		// that makes it crisp. Registering it at the end of this body (where it started) meant every early-out
		// under it — above all the contour-outside-the-ring rejection — silently switched the whole ramp off
		// instead of just leaving it coarse. A Depth slightly too large for the local curvature is an authoring
		// slip, not a reason to ignore the cut.
		RegisterCurbCutSite(Builder, Placement);

		// Unwrapped so the chain stays monotonic; SampleInward wraps each S itself.
		TArray<double> InnerS;
		Cut.GetAdditionalOffsets(Placement.ArcOffset, 1.0, InnerS);
		if (InnerS.Num() < 2)
		{
			continue;
		}

		// ---- Ring-side vertices: SPLIT the seam, never lay a second chain beside it -------------------------
		// The ring the cut needs vertices on is a SEAM — the boundary this fill shares with whatever abuts it —
		// and the two sides share it by sharing its arrangement edges. So a vertex the ramp needs there has to
		// come from splitting one of those edges; SplitEdge copies GID and PID onto both halves, so both
		// recovered boundaries pick it up and the joint stays vertex-for-vertex identical.
		//
		// An earlier version inserted a chain sampled from this fill's own Data.Vertices instead. On a MAGNETIZED
		// span that is precisely what the design forbids: the span deliberately inserts nothing because those
		// samples are only an approximation of the real edge, so re-inserting them crossed the seam, split it at
		// arbitrary points and left each side holding vertices the other did not have.
		//
		// SnapRadius covers that approximation error without reaching a different edge.
		constexpr double SnapRadius = 15.0;
		{
			TArray<double> OuterS;
			Cut.GetAdditionalOffsets(Placement.ArcOffset, 0.0, OuterS);
			for (double S : OuterS)
			{
				// The split IS the effect — it puts the vertex on the edge both sides already share. Nothing has
				// to be connected afterwards: the seam edge itself is what joins the new vertices.
				FVector2D Unused;
				Builder.SplitConstraintNear(ToWorld(S, 0.0), SnapRadius, Unused);
			}
		}

		// A contour point outside the SURFACE would belong to NO polygon and hard-fail the height pass, which is
		// what a Depth larger than the local inner curvature radius produces — or, once this fill has holes, a
		// Depth that reaches into one. Reject the whole contour then — a partial one strands a vertex just the same.
		TArray<FVector2D> Chain;
		Chain.Reserve(InnerS.Num());
		bool bInside = true;
		for (double S : InnerS)
		{
			const FVector2D P = ToWorld(S, Cut.Depth);
			if (!IsInSurface(P))
			{
				bInside = false;
				break;
			}
			Chain.Add(P);
		}
		if (!bInside)
		{
			continue;
		}

		// PID = -1: FindPolyline recovers this fill's boundary by Dijkstra over PID-tagged edges, so a contour
		// tagged with the fill's PID would let the recovered ring short-cut across the cut window.
		for (int i = 0; i + 1 < Chain.Num(); ++i)
		{
			Builder.AddConstraintEdge(Chain[i], Chain[i + 1]);
		}

		// Rungs. The OUTER end is snapped onto the seam for the same reason as above — an unsnapped one would
		// re-introduce the very crossing the block above exists to avoid, four times per cut. The inner end is
		// strictly inside this fill, where no seam exists and a plain insert is correct.
		const FInterpCurve<double> OuterCurve = Cut.GetCurveByProgress(Placement.ArcOffset, 0.0);
		const FInterpCurve<double> InnerCurve = Cut.GetCurveByProgress(Placement.ArcOffset, 1.0);
		if (OuterCurve.Points.Num() == InnerCurve.Points.Num())
		{
			for (int i = 0; i < OuterCurve.Points.Num(); ++i)
			{
				FVector2D Outer;
				if (!Builder.SplitConstraintNear(ToWorld(OuterCurve.Points[i].InVal, 0.0), SnapRadius, Outer))
				{
					continue;
				}
				const FVector2D Inner = ToWorld(InnerCurve.Points[i].InVal, Cut.Depth);

				// The rungs sample S independently of InnerS above, so passing that check does not cover these
				// points. Skipping ONE rung is safe where skipping one chain point is not: a rung is a single
				// standalone edge, so it strands nothing.
				if (!IsInSurface(Inner))
				{
					continue;
				}

				Builder.AddConstraintEdge(Outer, Inner);
			}
		}
	}
}

void FProceduralPolygon_Simple::RegisterCurbCutSite(FRoadArrangementBuilder& Builder, const FRoadCurbCutPlacement& Placement) const
{
	const FRoadPolygonData& Data = Owner.SurfacePolygons[SimplePolygonIndex];

	FRoadCurbCutSite Site;
	Site.ArcOffset = Placement.ArcOffset;
	Site.RingLength = RingArcs.Last();
	Site.Cut = Placement.Cut;
	MetaRoad::CurbCutRing::ExtractWindow(Data.Vertices, RingArcs, Placement.ArcOffset,
		Placement.Cut.GetSpan() * 0.5, Site.Chain, Site.Arcs);

	Builder.AddCurbCutSite(MoveTemp(Site));
}

void FProceduralPolygon_Simple::FillVertexInfo(FRoadVertexInfo& VertexInfo, int VID, FVector2d V2d) const
{
	FVector Point;
	FVector Normal;
	IntersectApproximation.Intersect(V2d, Point, Normal);

	VertexInfo.Pos.Location.Z = Point.Z;
	VertexInfo.Pos.Quat = FQuat::FindBetweenNormals(FVector::UpVector, Normal);
	VertexInfo.Pos.ROffset = 0;
	VertexInfo.Pos.SOffset = 0;

	if (const FRoadZoneSidewalk* LaneSidewalk = GetRoadZone().GetPtr<FRoadZoneSidewalk>())
	{
		VertexInfo.HeightOffset = LaneSidewalk->DefaultHeight;

		// Per-node height (Phase 3): if the Sidewalk spline supplied per-vertex heights, evaluate this vertex by
		// projecting its 2D position onto the source ring. Empty array (crosswalks, pre-feature sidewalks) -> keep
		// the flat DefaultHeight (bit-for-bit unchanged).
		const FRoadPolygonData& Data = Owner.SurfacePolygons[SimplePolygonIndex];
		if (Data.VertexHeights.Num() == Data.Vertices.Num() && Data.Vertices.Num() >= 2)
		{
			// Curb cuts are NOT applied here. They are registered as scope-wide sites and applied to every vertex
			// in reach by BuildStages::ApplyCurbCuts — doing it from this polygon reached only the vertices it
			// owns, which is exactly where the ramp used to stop at the seam with the road lane.
			VertexInfo.HeightOffset = EvaluateHeightAt2D(V2d);
		}
	}
}

const TInstancedStruct<FRoadZone>& FProceduralPolygon_Simple::GetRoadZone() const
{
	return Owner.SurfacePolygons[SimplePolygonIndex].RoadZone;
}

ERoadSurfaceMode FProceduralPolygon_Simple::GetSurfaceMode() const
{
	return Owner.SurfacePolygons[SimplePolygonIndex].SurfaceMode;
}

FText FProceduralPolygon_Simple::GetDescription() const
{
	return LOCTEXT("FProceduralPolygon_Simple_GetDescription", "SimplePoly");
}

bool FProceduralPolygon_Simple::SetUVLayers(FDynamicMesh3& Mesh, int TID) const
{
	return SetPlanarDensityUVLayers(Mesh, TID, Owner.SurfacePolygons[SimplePolygonIndex].Texture);
}

double FProceduralPolygon_Simple::GetMaterialPriority() const
{
	// Tie-break among equal zone priorities, following the road family's convention: earlier index wins, and
	// the term stays inside [0, 1e-6) so it can never cross a zone boundary.
	//
	// The line was copied from FProceduralPolygon_RoadBase, where GetObjectIndex() returns SplineIndex and
	// `Splines.Num() - GetObjectIndex() - 1` is consequently non-negative. Here GetObjectIndex() returns
	// `Splines.Num() + SimplePolygonIndex`, so the Splines.Num() term CANCELS and what remained was
	// -(SimplePolygonIndex + 1)/1e6 -- always negative. A fill could therefore never win a tie against a
	// lane, and later fills sorted BELOW earlier ones: both backwards from the convention it was copied from.
	// NORMALISED by the count, not a raw index over 1e6. The nudge has to stay strictly inside the band below
	// the one above it: FProceduralPolygon_RoadBase adds MaterialPriority/1000, so anything reaching 1e-3 stops
	// being a tie-break and starts reordering across material priorities. A raw index does reach it -- fills are
	// per-marking (every crosswalk, island and arrow is one), and a city scope having a thousand of them is
	// ordinary, whereas the road family's identical-looking expression is indexed by SPLINE and never got near.
	const int32 NumSimple = FMath::Max(1, Owner.SurfacePolygons.Num());
	const double Tie = double(NumSimple - SimplePolygonIndex - 1) / double(NumSimple); // [0, 1)
	return ComputeZoneProfilePriority(GetRoadZone()) + Tie / 1000000.0;
}

int FProceduralPolygon_Simple::GetObjectIndex() const
{
	return 	Owner.Inputs.Splines.Num() + SimplePolygonIndex;
}


#undef LOCTEXT_NAMESPACE
