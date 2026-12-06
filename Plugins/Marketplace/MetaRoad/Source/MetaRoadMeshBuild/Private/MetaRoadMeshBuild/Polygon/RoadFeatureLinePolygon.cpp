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


FProceduralPolygon_FeatureLine::FProceduralPolygon_FeatureLine(const FRoadTriangulationData& Owner, FRoadArrangementBuilder& Builder, int FeatureLineIndex)
	: FProceduralPolygon(Owner)
	, FeatureLineIndex(FeatureLineIndex)
{
	ResultInfo = { EGeometryResultType::InProgress };

	const FRoadFeatureLine& Line = Owner.Inputs.FeatureLines[FeatureLineIndex];
	bClosedLine = Line.bClosed;

	// Cache XY + Z (Z includes the per-vertex height override, like a curb top).
	Points2D.Reserve(Line.Vertices.Num());
	PointsZ.Reserve(Line.Vertices.Num());
	for (int32 i = 0; i < Line.Vertices.Num(); ++i)
	{
		Points2D.Add(FVector2D{ Line.Vertices[i].Location });
		const double H = Line.VertexHeights.IsValidIndex(i) ? Line.VertexHeights[i] : 0.0;
		PointsZ.Add(Line.Vertices[i].Location.Z + H);
	}

	// A closed run carries a seam-closing duplicate (Vn == V0); drop it so the wrap segment is not zero-length.
	if (bClosedLine && Points2D.Num() >= 2 && FVector2D::DistSquared(Points2D.Last(), Points2D[0]) < 1e-4)
	{
		Points2D.Pop();
		PointsZ.Pop();
	}

	// Magnetize: do NOT insert. Pin the endpoints to existing arrangement vertices and match the line's own
	// (approximate) polyline onto the REAL geometry underneath it; OnCompleteArrangement then tags that existing-edge
	// path with our PID and FindPolyline recovers it -- exact hug through crossing vertices, adding no edges. Open lines
	// only (RoadBaseOp gates closed magnetize out -> drape). A pin/match miss fails the poly here so the sweep op drapes
	// (mode-blind), unchanged from the old best-effort behaviour.
	if (Line.HugMode == EFeatureHugMode::Magnetize)
	{
		bMagnetize = true;
		if (Points2D.Num() < 2)
		{
			ResultInfo.SetFailed(); // silent: nothing to magnetize -> drape
			return;
		}

		VidA = MetaRoad::ArrangementMatch::FindPinnedVertex(Owner.GetArrangement(), FVector2d(Points2D[0]));
		VidB = MetaRoad::ArrangementMatch::FindPinnedVertex(Owner.GetArrangement(), FVector2d(Points2D.Last()));
		if (VidA < 0 || VidB < 0)
		{
			// EXPECTED, silent: magnetism is opt-in per-segment, so an endpoint may not sit on any road-mesh vertex
			// (an unanchored run). Nothing to attach to -> no published path -> the sweep op drapes the line.
			ResultInfo.SetFailed();
			return;
		}

		TArray<FVector2d> Approx;
		Approx.Reserve(Points2D.Num());
		for (const FVector2D& P : Points2D)
		{
			Approx.Add(FVector2d(P));
		}

		// KNOWN EXCEPTION, and a legitimate one: this allocates a PID and inserts NOTHING. A magnetized line does
		// not add geometry -- MatchPolyline tags edges the arrangement already has, so the chain can be recovered
		// later like a welded one. That is a third operation, and the builder now names it rather than leaving it
		// as a raw reach-through.
		LineInfo.PID = Builder.AllocatePolylineIdForExistingEdges();
		MetaRoad::ArrangementMatch::FReport Report;
		const MetaRoad::ArrangementMatch::FParams MatchParams;
		if (!MetaRoad::ArrangementMatch::MatchPolyline(Owner.GetArrangement(), Approx, VidA, VidB, MatchParams, MatchedPath, &Report))
		{
			// Endpoints ARE on vertices but no acceptable route between them: name the cause (as the old sweep-time
			// matcher did) so the drape fallback is explained rather than silent.
			const FText Cause = Report.bPathFound
				? FText::Format(LOCTEXT("FProceduralPolygon_FeatureLine_MagnetizeTooFar",
					"best route deviates {0} cm on average (limit {1})"),
					FMath::RoundToInt(Report.BestMeanDeviation), FMath::RoundToInt(MatchParams.MaxMeanDeviation))
				: FText::Format(LOCTEXT("FProceduralPolygon_FeatureLine_MagnetizeNoRoute",
					"no route between them through walkable edges (corridor widened to {0} cm, {1} candidate vertices)"),
					FMath::RoundToInt(Report.RadiusTried), Report.CorridorVertices);
			ResultInfo.AddWarning({ 0, FText::Format(LOCTEXT("FProceduralPolygon_FeatureLine_MagnetizeNoMatch",
				"FProceduralPolygon_FeatureLine: {0}: magnetized line VID {1}->{2} did not match: {3} -- falling back to drape"),
				GetDescription(), VidA, VidB, Cause) });
			ResultInfo.SetFailed();
			return;
		}

		LineInfo.VID_A = VidA;
		LineInfo.VID_B = VidB;
		ResultInfo.SetSuccess();
		return;
	}

	// Insert as constrained edges. GID = CenterLine: walkable for the matcher (GID >= 0) but NOT a surface boundary
	// (FindBoundaries excludes '== CenterLine'), so it subdivides existing triangles without creating any fill.
	if (bClosedLine)
	{
		if (Points2D.Num() < 3)
		{
			ResultInfo.SetFailed(FText::Format(LOCTEXT("FProceduralPolygon_FeatureLine_DegenerateRing", "FProceduralPolygon_FeatureLine: {0}: degenerate closed ring"), GetDescription()));
			return;
		}
		// Insert the full ring INCLUDING the wrap, and mark LineInfo as a loop (VID_A == VID_B). FindPolyline's
		// loop branch then recovers the whole ring; OnCompleteArrangement drops the closing edge from Boundary so
		// IsPolyline() stays true and the contour never fills.
		LineInfo = Builder.InsertClosedRing(Points2D, GUIFlags::CenterLine);
	}
	else
	{
		LineInfo = Builder.InsertPolyline(Points2D, GUIFlags::CenterLine);
	}

	if (!LineInfo.IsValid())
	{
		ResultInfo.SetFailed(FText::Format(LOCTEXT("FProceduralPolygon_FeatureLine_InsertFailed", "FProceduralPolygon_FeatureLine: {0}: insert failed"), GetDescription()));
		return;
	}

	ResultInfo.SetSuccess();
}

bool FProceduralPolygon_FeatureLine::OnCompleteArrangement(FRoadCompletionSink& Sink)
{
	if (ResultInfo.HasFailed())
	{
		return false;
	}

	// Magnetize: the ctor inserted nothing -- tag the matched real-edge path with our PID now so FindPolyline below can
	// recover it (same PID-recovery as the welded path). RevalidateAndTagPath re-matches first if a later insert split
	// an edge; with RoadBaseOp's magnetize-after-weld ordering there is no later insert, so it is a no-op check. On a
	// re-match miss the line publishes nothing -> the sweep op drapes it (best-effort), not a hard failure.
	if (bMagnetize)
	{
		TArray<FVector2d> Approx;
		Approx.Reserve(Points2D.Num());
		for (const FVector2D& P : Points2D)
		{
			Approx.Add(FVector2d(P));
		}
		const MetaRoad::ArrangementMatch::FParams MatchParams;
		if (!Sink.TagMatchedPath(Approx, MatchParams, MatchedPath, LineInfo.PID))
		{
			ResultInfo.AddWarning({ 0, FText::Format(LOCTEXT("FProceduralPolygon_FeatureLine_MagnetizeUnresolved",
				"FProceduralPolygon_FeatureLine: {0}: magnetized line VID {1}->{2} matched at ctor time but no longer resolves -- falling back to drape"),
				GetDescription(), VidA, VidB) });
			return false;
		}
	}

	// Recover the VID chain through the (possibly split by later inserts / crossings) graph, walking only THIS line's
	// PID. Adds no new vertices -> Vertices3d (sized before this loop) stays valid.
	if (!FindPolyline(Owner.GetGraph(), LineInfo, LineVertices))
	{
		ResultInfo.SetFailed(FText::Format(LOCTEXT("FProceduralPolygon_FeatureLine_NotFound", "FProceduralPolygon_FeatureLine: {0}: line not found after arrangement"), GetDescription()));
		return false;
	}

	// Fill Infos so every inserted / crossing vertex is owned (>= 1-Infos invariant, RoadBaseOp height pass).
	for (int i = 0; i < LineVertices.Num(); ++i)
	{
		AddVertexInfo(Sink.Vertices, LineVertices[i], /*bLoopSeam*/ false);
	}

	// Publish the EXACT recovered path (all inserted + crossing vertices, in order) so FMarksOp/FCurbsOp can sweep the
	// welded mark/curb along the real mesh edges -- hugging the geometry -- instead of matching or draping chords.
	if (Sink.FeatureLinePaths.IsValidIndex(FeatureLineIndex))
	{
		Sink.FeatureLinePaths[FeatureLineIndex] = LineVertices;
	}

	// Build the Boundary from the recovered chain, then guarantee it stays an OPEN polyline (first.A != last.B) so
	// IsPolyline()==true -> skipped by FindBoundaries and the triangle-claim loop; a polyline neither winds nor fills.
	// A closed contour's chain comes back as [V0 .. V0]; dropping the last edge keeps the wrap SEGMENT welded into
	// the arrangement (surface conforms along the full contour) while the polygon itself never fills.
	Boundary.Reset();
	for (int i = 0; i + 1 < LineVertices.Num(); ++i)
	{
		Boundary.Add({ LineVertices[i], LineVertices[i + 1] });
	}
	if (Boundary.Num() >= 2 && Boundary[0].A == Boundary.Last().B)
	{
		Boundary.Pop();
	}

	return true;
}

double FProceduralPolygon_FeatureLine::EvaluateZAt2D(const FVector2d& V2d) const
{
	// Every inserted / crossing vertex lies ON the line, so project onto the source polyline and lerp bracketing Z.
	double BestDistSq = TNumericLimits<double>::Max();
	int32 BestSeg = 0;
	double BestT = 0.0;
	const int32 N = Points2D.Num();
	const int32 NumSeg = bClosedLine ? N : N - 1; // closed: include the wrap segment (N-1 -> 0)
	for (int32 i = 0; i < NumSeg; ++i)
	{
		const int32 j = (i + 1) % N;
		const FVector2D& VA = Points2D[i];
		const FVector2D& VB = Points2D[j];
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
	return FMath::Lerp(PointsZ[BestSeg], PointsZ[(BestSeg + 1) % N], BestT);
}

void FProceduralPolygon_FeatureLine::FillVertexInfo(FRoadVertexInfo& VertexInfo, int VID, FVector2d V2d) const
{
	// Only the fallback height for a vertex NO surface polygon owns: GetSurfaceMode() is Inlay, so this Info
	// never takes part in resolving a shared vertex's Z.
	VertexInfo.Pos.Location.Z = EvaluateZAt2D(V2d);
	VertexInfo.Pos.Quat = FQuat::Identity;
	VertexInfo.Pos.ROffset = 0;
	VertexInfo.Pos.SOffset = 0;
}

const TInstancedStruct<FRoadZone>& FProceduralPolygon_FeatureLine::GetRoadZone() const
{
	// INVALID on purpose, and for ONE reason now: a feature line has no surface subtype, so every op that
	// selects polygons by concrete FRoadZone subclass (RegionUtils::IsSurfacePolygon, the drive surface, the
	// sidewalks, the decal layer) skips it. It is a line, not a surface.
	//
	// It used to be carrying a SECOND job as well -- the height pass read an unresolvable zone type as "decal",
	// so returning nothing here was also how this polygon stayed out of the Z solve. That is GetSurfaceMode()
	// returning Inlay now, said out loud, and the fallback it leaned on is gone.
	static const TInstancedStruct<FRoadZone> Invalid;
	return Invalid;
}

FText FProceduralPolygon_FeatureLine::GetDescription() const
{
	return LOCTEXT("FProceduralPolygon_FeatureLine_GetDescription", "FeatureLine");
}

int FProceduralPolygon_FeatureLine::GetObjectIndex() const
{
	return Owner.Inputs.Splines.Num() + Owner.SurfacePolygons.Num() + FeatureLineIndex;
}


#undef LOCTEXT_NAMESPACE
