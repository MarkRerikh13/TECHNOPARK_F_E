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
#include "HAL/IConsoleManager.h"

/**
 * One line per road-lane triangle whose WRITTEN UV span is wider than meta.road.UVOutlierTiles, plus one line
 * per corner carrying the arithmetic behind it.
 *
 * A UV span of several tiles across a single triangle is what "smeared" looks like on screen: one texel is
 * stretched over the whole triangle, so a checker dissolves into a smooth gradient while the crisp pattern
 * around it says the surface itself is fine. Such a defect is DATA-dependent -- it shows on one junction in a
 * hundred -- so it cannot be found by reading the code, and a screenshot cannot say which of the several
 * divisions in SetUVLayers produced it.
 *
 * What this prints is therefore the DIVISION, not only its result: the S, the Alpha0, the lane WIDTH that
 * Alpha0 was divided by, and the road-level R shift the lane frame is measured against. See the per-corner
 * line for how those tell the candidates apart.
 */
static TAutoConsoleVariable<int32> CVarLogUVOutliers(
	TEXT("meta.road.LogUVOutliers"),
	0,
	TEXT("Log every road-lane triangle whose written UV spans more than meta.road.UVOutlierTiles tiles in U or\n")
	TEXT("V, with the S / Alpha0 / lane-width / road-R-shift arithmetic that produced it. Use it when a patch\n")
	TEXT("of asphalt goes smooth while the checker around it stays crisp. A blown U with a sub-centimetre lane\n")
	TEXT("width is the taper apex; a blown V with a normal width is an S defect; NOTHING logged means the\n")
	TEXT("smear was not written here at all -- look at the island fill (RegionUtils::WriteIslandUVs) or at the\n")
	TEXT("material. Resets on editor restart."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarUVOutlierTiles(
	TEXT("meta.road.UVOutlierTiles"),
	4.0f,
	TEXT("Tile span above which meta.road.LogUVOutliers calls a triangle an outlier. At the shipped scales a\n")
	TEXT("lane-wide triangle is 1.0 tile in U (Alpha0 is normalized) and the 375 cm segment ceiling is 0.94\n")
	TEXT("tiles in V (UV0 Scale 0.0025 = 400 cm per tile), so 4 clears every legitimate triangle four times\n")
	TEXT("over while still catching the smallest span a checker can visibly smear."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarUVStretchRatio(
	TEXT("meta.road.UVStretchRatio"),
	3.0f,
	TEXT("How many times faster than nominal V may advance along a triangle edge before meta.road.LogUVOutliers\n")
	TEXT("calls it a SMEAR. This is the test the tile span cannot make: the span is absolute, so it cannot tell\n")
	TEXT("a 5 cm triangle carrying 2 tiles (ruinous) from a 9 m one carrying the same 2 (ordinary) -- and with\n")
	TEXT("SurfaceDensityMode = None the triangles are lane-sized, so the span threshold has to be generous and a\n")
	TEXT("narrow crushed band at a seam passes straight through it. Measured per EDGE, since a smear is\n")
	TEXT("directional and averaging over the triangle dilutes the two corners that disagree. 0 disables."),
	ECVF_Default);

/**
 * Dump EVERY triangle near a world point, whatever the thresholds say.
 *
 * The three tests above all measure INSIDE a triangle -- the UV span, and how fast UV runs per centimetre. A
 * discontinuity BETWEEN two triangles is invisible to every one of them by construction, and `MinV` is exactly
 * that: a per-triangle constant, subtracted separately per layer, which cancels out of every difference they
 * take. So when the picture disagrees with all three, the only way forward is to stop asking questions and read
 * the numbers off the spot the eye is pointing at.
 *
 * The seam is found by ARITHMETIC rather than by coordinates: on a closed spline the join is S = 0 and
 * S = the arc length. A point-and-radius variant existed first and was deleted unused -- it needed the user to
 * read coordinates off the viewport, and this needs nothing.
 */
static TAutoConsoleVariable<float> CVarUVDumpSeam(
	TEXT("meta.road.UVDumpSeam"),
	0.0f,
	TEXT("On a CLOSED spline, dump in full every triangle whose written S is within this many centimetres of ")
	TEXT("the join (S = 0 or S = arc length). Finds the seam by itself, so no coordinates are needed. ")
	TEXT("0 disables. 300 is a good first try; it prints four lines per triangle per UV layer."),
	ECVF_Default);

#define LOCTEXT_NAMESPACE "FProceduralPolygon"

using namespace MetaRoad;
#include "MetaRoadMeshBuild/Polygon/RoadPolygonCommon.h"


static void RemovePointsFromBegin(TArray<FVector2D>& Vertices, double Distance)
{
	if (Vertices.Num() && Distance >= 0)
	{
		double Dt = 0;
		for (int i = 1; i < Vertices.Num(); ++i)
		{
			Dt += (Vertices[i] - Vertices[i - 1]).Length();
			if (Dt >= Distance)
			{
				Vertices.RemoveAt(0, i);
				return;
			}
		}
		Vertices.Empty();
	}
}

static void RemovePointsFromEnd(TArray<FVector2D>& Vertices, double Distance)
{
	if (Vertices.Num() && Distance > 0)
	{
		double Dt = 0;
		for (int i = Vertices.Num() - 2; i >= 0; --i)
		{
			Dt += (Vertices[i] - Vertices[i + 1]).Length();
			if (Dt >= Distance)
			{
				Vertices.RemoveAt(i + 1, Vertices.Num() - i - 1);
				return;
			}
		}
		Vertices.Empty();
	}
}

/**
 * Index of the polyline point coincident with Pt, or INDEX_NONE.
 *
 * Tolerance is 2 x the polyline snap distance: NormalizePolyline may have dropped our point in favour of one up
 * to DefSnapDistance away in S. Still far below any real vertex spacing, so it cannot grab a different vertex.
 *
 * Used by every cross edge a lane inserts (today: the zone seams). Such an edge must SNAP onto a vertex that is
 * already in the arrangement rather than re-sample GetRoadPosition -- see the comment in InsertZoneBoundaryEdges
 * for what re-sampling costs.
 */
static int32 FindPointOnLine2D(const TArray<FVector2D>& Line, const FVector2D& Pt)
{
	const double SnapDistSq = FMath::Square(2.0 * GeomUtils::DefSnapDistance);

	int32 Best = INDEX_NONE;
	double BestDistSq = SnapDistSq;
	for (int32 i = 0; i < Line.Num(); ++i)
	{
		const double DistSq = FVector2D::DistSquared(Line[i], Pt);
		if (DistSq <= BestDistSq)
		{
			BestDistSq = DistSq;
			Best = i;
		}
	}
	return Best;
}


// If the polygon is not looped, then it simply returns Info.Pos.SOffset,
// otherwise it is necessary to determine the SOffset on the seam (0 or SplineLength)
static double GetSOffsetBase(const FTriInfo& TriInfo, int TID, int VID)
{
	auto& VertexInfo = TriInfo.GetVertexInfo(VID);

	if (VertexInfo.bLoopSeam)
	{
		auto* Poly = static_cast<const FProceduralPolygon_RoadLane*>(VertexInfo.Poly);

		double SplineLength = Poly->GetRoadSpline().SplineCurves.GetSplineLength();

		check(VertexInfo.Poly);
		auto& BasOpData = VertexInfo.Poly->Owner;

		const FVector ForwardVector = VertexInfo.Pos.Quat.GetForwardVector();
		auto& T = BasOpData.Triangles[TID];

		const FVector& V_A = BasOpData.Vertices3d[T.A].Vertex;
		const FVector& V_B = BasOpData.Vertices3d[T.B].Vertex;
		const FVector& V_C = BasOpData.Vertices3d[T.C].Vertex;

		bool bIsSeam_A = TriInfo.A->bLoopSeam;
		bool bIsSeam_B = TriInfo.B->bLoopSeam;
		bool bIsSeam_C = TriInfo.C->bLoopSeam;

		if (bIsSeam_A && bIsSeam_B && bIsSeam_C)
		{
			ensure(false);
			return VertexInfo.Pos.SOffset;
		}

		TOptional<FVector> V1;
		TOptional<FVector> V2;

		if (VertexInfo.VID == T.A)
		{
			if (!bIsSeam_B)
			{
				V1 = (V_B - V_A).GetSafeNormal();
			}
			if (!bIsSeam_C)
			{
				V2 = (V_C - V_A).GetSafeNormal();
			}
		}
		else if (VertexInfo.VID == T.B)
		{
			if (!bIsSeam_A)
			{
				V1 = (V_A - V_B).GetSafeNormal();
			}
			if (!bIsSeam_C)
			{
				V2 = (V_C - V_B).GetSafeNormal();
			}
		}
		else if (VertexInfo.VID == T.C)
		{
			if (!bIsSeam_A)
			{
				V1 = (V_A - V_C).GetSafeNormal();
			}
			if (!bIsSeam_B)
			{
				V2 = (V_B - V_C).GetSafeNormal();
			}
		}
		else
		{
			ensure(false);
			return VertexInfo.Pos.SOffset;
		}

		if (V1.IsSet() && V2.IsSet())
		{
			if (ForwardVector.Dot(*V1) < 0 && ForwardVector.Dot(*V2) < 0)
			{
				return SplineLength;
			}
			else
			{
				return VertexInfo.Pos.SOffset;
			}
		}
		else if (V1.IsSet())
		{
			if (ForwardVector.Dot(*V1) < 0)
			{
				return SplineLength;
			}
			else
			{
				return VertexInfo.Pos.SOffset;
			}
		}
		else if (V2.IsSet())
		{
			if (ForwardVector.Dot(*V2) < 0)
			{
				return SplineLength;
			}
			else
			{
				return VertexInfo.Pos.SOffset;
			}
		}
		else
		{
			return VertexInfo.Pos.SOffset;
		}
	}
	else
	{
		return VertexInfo.Pos.SOffset;
	}
}

/**
 * GetSOffsetBase, plus the wrap for a triangle that STRADDLES THE JOIN OF THE TWO SPLINE ENDS.
 *
 * A ring road whose ends did not weld into one vertex is not a loop as far as the build is concerned:
 * `bIsLoop` is `InsideLineInfo.IsLoop()`, i.e. the recovered boundary chain closing on the SAME VID, and the
 * ends stay separate whenever they land further apart than VertexSnapTolerance (0.01 cm). The polygon is then
 * built through the OPEN path, no vertex is flagged bLoopSeam, and the branch above never fires -- while the
 * triangulation, which only sees points, happily bridges the two cap rows because they are neighbours in
 * space.
 *
 * Those bridging triangles then get one corner at S = 0 and another at S = SplineLength. Measured on a 403 m
 * ring: a V span of 101 tiles in UV0, 40 in UV1 and 121 in UV2 -- one texel stretched over the triangle, i.e.
 * a smeared patch, in ALL THREE layers at once (each is the full length times its own scale, which is the
 * signature that the defect is in S and not in any UV rule).
 *
 * S is periodic across that join, so the fix is to unwrap it: if the three raw offsets span more than half the
 * spline, the triangle sits on the join, and the corners on the low branch belong to the high one.
 *
 * SAFE ON AN OPEN ROAD, and that is structural rather than lucky: the test only passes when one triangle
 * touches both ends of the spline at once, which requires those ends to be adjacent IN SPACE. On a road whose
 * ends are far apart no triangle connects them and the condition is unreachable.
 */
static double GetSOffset(const FTriInfo& TriInfo, int TID, int VID)
{
	const double Base = GetSOffsetBase(TriInfo, TID, VID);

	const FRoadVertexInfo& VertexInfo = TriInfo.GetVertexInfo(VID);
	if (!VertexInfo.Poly)
	{
		return Base;
	}
	const auto* Poly = static_cast<const FProceduralPolygon_RoadLane*>(VertexInfo.Poly);
	const double SplineLength = Poly->GetRoadSpline().SplineCurves.GetSplineLength();
	if (SplineLength <= UE_DOUBLE_SMALL_NUMBER)
	{
		return Base;
	}

	// All three corners, resolved the SAME way this one was -- the decision is a property of the triangle, so
	// every corner has to reach it from the same three numbers or they would disagree with each other.
	const double S_A = GetSOffsetBase(TriInfo, TID, TriInfo.A->VID);
	const double S_B = GetSOffsetBase(TriInfo, TID, TriInfo.B->VID);
	const double S_C = GetSOffsetBase(TriInfo, TID, TriInfo.C->VID);

	const double Half = SplineLength * 0.5;
	if (FMath::Max3(S_A, S_B, S_C) - FMath::Min3(S_A, S_B, S_C) <= Half)
	{
		return Base;
	}

	return (Base < Half) ? Base + SplineLength : Base;
}

/**
 * The S the LANE FRAME may be evaluated at, which is not always the S UpRayIntersection returned.
 *
 * `FRoadVertexInfo::Pos.SOffset` is a `FindNearest` answer, and on a CLOSED spline the seam has two equally
 * correct ones: 0 and the arc length. The solve picks between them on floating-point noise, so a vertex owned
 * by the LAST section routinely comes back carrying S = 0.
 *
 * For a position that is harmless -- both branches describe the same point. For the LANE FRAME it is not, and
 * this is the whole defect: lane width curves and the road ROffset curve are keyed in ABSOLUTE S, so
 * `EvalLaneROffset(LaneIndex, 0, ...)` reads the layout at the OTHER END OF THE RING, where the lane count and
 * the widths are different. Measured on a real ring: a vertex on lane 4's outer edge (R = 1500, lane spanning
 * 1125..1500) came out with `Alpha0 = 2.0` -- the edges of lane 3 had been used, `(1500-750)/375` to the digit
 * -- and a neighbouring one reported a lane width of exactly 0.
 *
 * `Alpha0` is UV0's U and nothing else reads it, so the damage is confined to UV0 while UV1 and UV2 stay
 * perfectly clean. That asymmetry is the signature, and it is what finally named this after every whole-mesh
 * diagnostic had come back green: the surface is flat, the fill is complete, the UV spans and rates are within
 * tolerance everywhere. Nothing is stretched. One coordinate is simply measured against the wrong ruler.
 *
 * S is periodic on a ring, so the fix is to pick the branch that lands in this polygon's OWN section window.
 * An open spline is returned untouched -- there is no second branch for it to have.
 */
static double ResolveLaneFrameS(const FProceduralPolygon_RoadLane& Lane, double RawS)
{
	if (!Lane.GetRoadSpline().IsClosedLoop())
	{
		return RawS;
	}
	const double Arc = Lane.GetRoadSpline().SplineCurves.GetSplineLength();
	if (Arc <= UE_DOUBLE_SMALL_NUMBER)
	{
		return RawS;
	}

	// The arithmetic lives in MetaRoad::UnwrapSOffsetIntoWindow so it can be asked without a world or a road;
	// this function is the part that knows WHEN to apply it.
	return MetaRoad::UnwrapSOffsetIntoWindow(RawS, Lane.GetStartOffset(), Lane.GetEndOffset(), Arc);
}

double FProceduralPolygon_RoadLane::ResolveFrameSOffset(double RawS) const
{
	return ResolveLaneFrameS(*this, RawS);
}

void FProceduralPolygon_RoadLane::GetLaneEdgesAt(double RawSOffset, double& OutInnerR, double& OutOuterR) const
{
	// THE TWO SIDES MUST BE IN THE SAME R FRAME, and the road-level ROffset curve is what makes them differ.
	// `Pos.ROffset` is UpRayIntersection's raw lateral distance from the REFERENCE LINE, so it carries the road
	// shift, while EvalLaneROffset accumulates lane WIDTHS only -- and the overload that actually PLACED these
	// vertices is `EvalLaneROffset(...) + EvalROffset(S)` (URoadSplineComponent::GetRoadPosition). Without the
	// term added back, Alpha0 came out as `alpha_true + EvalROffset(S) / LaneWidth(S)`: off by a fraction of a
	// lane wherever the curve has keys, and blowing up where the lane tapers -- a whole lane at 50 cm wide, five
	// at 10 cm. Invisible on every road that never authored an ROffset curve, since EvalROffset returns 0 there.
	const double S = ResolveFrameSOffset(RawSOffset);
	const double RoadROffset = GetRoadSpline().EvalROffset(S);
	OutInnerR = GetSection().EvalLaneROffset(LaneIndex, S, 0.0) + RoadROffset;
	OutOuterR = GetSection().EvalLaneROffset(LaneIndex, S, 1.0) + RoadROffset;
}

double FProceduralPolygon_RoadLane::GetLaneWidthAt(double RawSOffset) const
{
	double InnerR = 0.0;
	double OuterR = 0.0;
	GetLaneEdgesAt(RawSOffset, InnerR, OuterR);
	return FMath::Abs(OuterR - InnerR);
}

static TArray<FVector2D> GetPolyline2D(const TArray<FRoadPosition>& InPoints)
{
	if (InPoints.Num() == 0)
	{
		return {};
	}

	TArray<FVector2D> Points2D;
	Points2D.Reserve(InPoints.Num());
	for (auto& It : InPoints)
	{
		Points2D.Add(FVector2D{ It.Location });
	}
	GeomUtils::RemovedPolylineSelfIntersection(Points2D);
	return Points2D;
}

// Zone -> surface GID for a plain filling polygon (RoadLoop / Simple): Driving surface, else a Sidewalk maps to the


FProceduralPolygon_RoadLane::FProceduralPolygon_RoadLane(const FRoadTriangulationData& Owner, FRoadArrangementBuilder& Builder, int SplineIndex, int SectionIndex, int LaneIndex, double MaxSquareDistanceFromSpline, double MaxSquareDistanceFromCap, double MinSegmentLength)
	: FProceduralPolygon_RoadBase(Owner, SplineIndex)
	, SectionIndex(SectionIndex)
	, LaneIndex(LaneIndex)
	, MaxSquareDistanceFromSpline(MaxSquareDistanceFromSpline)
	, MinSegmentLength(MinSegmentLength)
	, bIsLoop(false)
{
	ResultInfo = { EGeometryResultType::InProgress };

	// Before anything else: the zone spans decide where the boundary polylines need a vertex and where a
	// constrained edge has to cross the lane. The centre line has no lane zone to override.
	if (LaneIndex != MetaRoad::ZeroLaneIndex)
	{
		MetaRoad::BuildRoadLaneZoneSpans(GetLane(), GetStartOffset(), GetEndOffset(), ZoneSpans);
	}

	// Shape, then insertion, then hooks. The order between them is the ORDER OF INSERTION into the arrangement,
	// which is byte-observable downstream (it numbers the vertices); the split into three is what makes that
	// order readable instead of implied by 200 lines of position in a constructor.
	const FLaneContour Contour = BuildLaneContour(MaxSquareDistanceFromCap);

	if (!InsertLaneContour(Builder, Contour))
	{
		return; // InsertLaneContour has already named which line failed in ResultInfo
	}

	RunLaneAttributeHooks(Builder);

	ResultInfo.SetSuccess();
}

FProceduralPolygon_RoadLane::FLaneContour FProceduralPolygon_RoadLane::BuildLaneContour(double MaxSquareDistanceFromCap) const
{
	// PURE: it samples the spline and reads the layout, and touches neither the arrangement nor Owner's mutable
	// state. Nothing here can half-build the polygon, because nothing here is stored on it.
	FLaneContour Out;

	const auto& RoadSplineCache = GetRoadSpline();
	const auto& Section = GetSection();

	// TWO pointers, because the two things this function reads off the zone are answered at different levels.
	// The CAP SHAPE is a base-FRoadZone question: bBegin/bEndCurb do two things at once -- they shape the lane's
	// end cap (the curve below, trimming both boundary polylines back by MaxValue * LaneWidth) and they tell
	// FCurbsOp to sweep a curb along it, and any surface may now carry a curb. On a driving lane that means a
	// rounded end to the carriageway, which is why both default to off and nothing existing changes here.
	// The GID stays a SUBTYPE question (bIsSoftBorder lives on the sidewalk) -- see the tail of this function.
	const FRoadZone* Zone = GetRoadZone().GetPtr<FRoadZone>();
	const FRoadZoneSidewalk* AsSidewalk = GetRoadZone().GetPtr<FRoadZoneSidewalk>();

	// Taken from the INNER side because it is the one every lane has (the centre line included).
	const TArray<FRoadPosition> InsideLinePositions = GetPolyline(ERoadLaneSide::Inner);
	Out.Inside = GetPolyline2D(InsideLinePositions);

	if (LaneIndex != MetaRoad::ZeroLaneIndex)
	{
		Out.Outside = GetPolyline2D(GetPolyline(ERoadLaneSide::Outer));
	}

	if (Zone && LaneIndex != MetaRoad::ZeroLaneIndex)
	{
		const FRoadLane& Lane = GetLane();

		if (Zone->bEndCurb && Zone->EndCapCurve.GetRichCurveConst()->GetNumKeys())
		{
			double LaneWidth = Lane.Width.Eval(Lane.GetEndOffset());

			TArray<float> Values;
			TArray<float> Times;
			CurveUtils::CurveToPolyline(*Zone->EndCapCurve.GetRichCurveConst(), 0.0, 1.0, MaxSquareDistanceFromCap / (LaneWidth * LaneWidth), 0.0001f, 200, Values, Times);
			double MaxValue = *Algo::MaxElement(Values);

			for (int i = 0; i < Values.Num(); ++i)
			{
				Out.EndCap.Add(FVector2D{ RoadSplineCache.GetRoadPosition(SectionIndex, LaneIndex, Times[i], Lane.GetEndOffset() - (MaxValue - Values[i]) * LaneWidth, ESplineCoordinateSpace::World).Location});
			}
			if (MaxValue > 0)
			{
				RemovePointsFromEnd(Out.Inside, MaxValue * LaneWidth);
				RemovePointsFromEnd(Out.Outside, MaxValue * LaneWidth);

				Out.Inside.Add(Out.EndCap[0]);
				Out.Outside.Add(Out.EndCap.Last());
			}
		}
		if (Zone->bBeginCurb && Zone->BeginCapCurve.GetRichCurveConst()->GetNumKeys())
		{
			double LaneWidth = Lane.Width.Eval(Section.SOffset);

			TArray<float> Values;
			TArray<float> Times;
			CurveUtils::CurveToPolyline(*Zone->BeginCapCurve.GetRichCurveConst(), 0.0, 1.0, MaxSquareDistanceFromCap / (LaneWidth * LaneWidth), 0.0001f, 200, Values, Times);
			double MaxValue = *Algo::MaxElement(Values);

			for (int i = 0; i < Values.Num(); ++i)
			{
				Out.BeginCap.Add(FVector2D{ RoadSplineCache.GetRoadPosition(SectionIndex, LaneIndex, Times[i], Section.SOffset + (MaxValue - Values[i]) * LaneWidth, ESplineCoordinateSpace::World).Location });
			}
			if (MaxValue > 0)
			{
				RemovePointsFromBegin(Out.Inside, MaxValue * LaneWidth);
				RemovePointsFromBegin(Out.Outside, MaxValue * LaneWidth);

				Out.Inside.Insert(Out.BeginCap[0], 0);
				Out.Outside.Insert(Out.BeginCap.Last(), 0);
			}
		}
	}

	if (LaneIndex != MetaRoad::ZeroLaneIndex)
	{
		if (Out.BeginCap.Num() < 2)
		{
			Out.BeginCap.Empty();
			Out.BeginCap.Add(Out.Inside[0]);
			Out.BeginCap.Add(Out.Outside[0]);
		}

		if (Out.EndCap.Num() < 2)
		{
			Out.EndCap.Empty();
			Out.EndCap.Add(Out.Inside.Last());
			Out.EndCap.Add(Out.Outside.Last());
		}
	}

	if (LaneIndex == 0)
	{
		Out.GID = GUIFlags::CenterLine;
	}
	else if (GetRoadZone().GetPtr<FRoadZoneDriving>() != nullptr)
	{
		Out.GID = GUIFlags::DrivingSurface;
	}
	else if (AsSidewalk)
	{
		Out.GID = AsSidewalk->bIsSoftBorder ? GUIFlags::SidewalksSoft : GUIFlags::SidewalksHard;
	}

	return Out;
}

bool FProceduralPolygon_RoadLane::InsertLaneContour(FRoadArrangementBuilder& Builder, const FLaneContour& Contour)
{
	// THE ONE PHASE THAT TOUCHES THE OPEN ARRANGEMENT, and the order below is load-bearing: inside -> outside ->
	// endcap -> begincap -> zone seams. Vertices are numbered in insertion order, so a permutation here silently
	// renumbers every index the rest of the build derives from the graph.
	//
	// The five failure exits stay distinct: which line failed to insert is the only diagnostic this path produces,
	// and a lane that fails here fails the whole build in AddLanePolygons anyway.
	InsideLineInfo = Builder.InsertPolyline(Contour.Inside, Contour.GID);
	if (!InsideLineInfo.IsValid())
	{
		// The message named the lane and nothing about WHY, and this exit fails the whole scope -- so a road
		// that stops building says only "some section of some spline could not insert its inner edge". The two
		// causes need opposite fixes and the numbers separate them in one line: fewer than 2 points means the
		// SECTION is degenerate (its S range collapsed, so GetPolyline sampled nothing), while points present
		// but rejected means the ARRANGEMENT refused them.
		const auto& Sections = GetRoadSpline().RoadLayout.Sections;
		const double S0 = Sections.IsValidIndex(SectionIndex) ? Sections[SectionIndex].SOffset : -1.0;
		const double S1 = Sections.IsValidIndex(SectionIndex) ? Sections[SectionIndex].SOffsetEnd_Cached : -1.0;
		UE_LOG(LogMetaRoad, Warning,
			TEXT("MetaRoad: inner edge insert failed -- spline \"%s\" section %d of %d, lane %d: %d point(s) offered, ")
			TEXT("section S range [%.2f, %.2f] (length %.2f), spline arc length %.2f, closed loop=%s"),
			*GetRoadSpline().GetOriginSplineName(), SectionIndex, Sections.Num(), LaneIndex,
			Contour.Inside.Num(), S0, S1, S1 - S0,
			GetRoadSpline().SplineCurves.GetSplineLength(),
			GetRoadSpline().IsClosedLoop() ? TEXT("yes") : TEXT("no"));

		ResultInfo.SetFailed(FText::Format(LOCTEXT("FProceduralPolygon_RoadLane_InsideLineFailed", "FProceduralPolygon_RoadLane: {0}: InsideLineInfo failed"), GetDescription()));
		return false;
	}

	bIsLoop = InsideLineInfo.IsLoop();

	if (LaneIndex == MetaRoad::ZeroLaneIndex)
	{
		return true; // the centre line is a bare construction line: one polyline, no caps, no seams
	}

	OutsideLineInfo = Builder.InsertPolyline(Contour.Outside, Contour.GID);
	if (!OutsideLineInfo.IsValid())
	{
		ResultInfo.SetFailed(FText::Format(LOCTEXT("FProceduralPolygon_RoadLane_OutsideLineFailed", "FProceduralPolygon_RoadLane: {0}: OutsideLineInfo failed "), GetDescription()));
		return false;
	}

	if (InsideLineInfo.IsLoop() ^ OutsideLineInfo.IsLoop())
	{
		// There should not be situations when only one of the lines is a loop.
		ResultInfo.SetFailed(FText::Format(LOCTEXT("FProceduralPolygon_RoadLane_LoopFailed", "FProceduralPolygon_RoadLane: {0}: Wrong loop"), GetDescription()));
		return false;
	}

	EndCapInfo = Builder.InsertPolyline(Contour.EndCap, Contour.GID);
	BeginCapInfo = Builder.InsertPolyline(Contour.BeginCap, Contour.GID);

	if (!BeginCapInfo.IsValid())
	{
		ResultInfo.SetFailed(FText::Format(LOCTEXT("FProceduralPolygon_RoadLane_BeginCapInfo", "FProceduralPolygon_RoadLane: {0}: BeginCapInfo line info failed "), GetDescription()));
		return false;
	}

	if (!EndCapInfo.IsValid())
	{
		ResultInfo.SetFailed(FText::Format(LOCTEXT("FProceduralPolygon_RoadLane_EndCapInfo", "FProceduralPolygon_RoadLane: {0}: EndCapInfo line info failed "), GetDescription()));
		return false;
	}

	// Folded into this phase rather than given one of its own: the seams' only ordering constraint is "after both
	// boundary polylines are final", which is here. A separate phase would add the rule "immediately after the
	// second one" and buy nothing.
	InsertZoneBoundaryEdges(Builder, Contour.Inside, Contour.Outside);

	return true;
}

void FProceduralPolygon_RoadLane::RunLaneAttributeHooks(FRoadArrangementBuilder& Builder)
{
	// LAST, on a COMPLETE polygon: the hooks read this polygon's geometry, so they cannot run before the contour
	// is inserted. Builder -- not *this* -- is the sink now; the polygon is the subject only.
	if (LaneIndex != MetaRoad::ZeroLaneIndex)
	{
		for (const auto& [Desc, Attribute] : GetLane().Attributes)
		{
			if (Attribute.IsChildOf<FRoadLaneAttributePolygonCustomizationValue>())
			{
				for (auto& Key : Attribute.Keys)
				{
					if (auto* Value = Key.GetValuePtr< FRoadLaneAttributePolygonCustomizationValue>())
					{
						Value->OnPolygonCreated(*this, Builder, Key.SOffset);
					}
				}
			}
		}
	}

#if METAROAD_PRO
	// The centre line takes part in this one (its attributes live on the section), which is why it sits outside
	// the lane-only block above rather than beside the hook it looks like.
	for (const auto& [Desc, Attribute] : GetLaneAttributes())
	{
		if (Attribute.IsChildOf<FRoadLaneAttributePolygonValue>())
		{
			for (auto& Key : Attribute.Keys)
			{
				if (auto* Value = Key.GetValuePtr< FRoadLaneAttributePolygonValue>())
				{
					const FRoadPosition RoadPose = GetRoadSpline().EvalAttributeAnchorPosition(SectionIndex, LaneIndex, GetStartOffset() + Key.SOffset, *Value, ESplineCoordinateSpace::World);
					const bool bIsForward = (LaneIndex == MetaRoad::ZeroLaneIndex) || GetRoadSpline().GetRoadLayout().Sections[SectionIndex].GetLaneByIndex(LaneIndex).IsForwardLane();
					const FTransform Transform(RoadPose.Quat * FRotator(0.0, bIsForward ? -90.0 : +90.0, 0.0).Quaternion(), RoadPose.Location, FVector(-1.0, 1.0, 1.0));
					// Appends to the build's working fill list, in lane order -- which is what fixes
					// FProceduralPolygon_Simple's index and therefore GetObjectIndex().
					Builder.AddSurfacePolygons(Value->BuildPolygons(Transform));
				}
			}
		}
	}
#endif
}


const FRoadLaneSection& FProceduralPolygon_RoadLane::GetSection() const
{
	return GetRoadSpline().RoadLayout.Sections[SectionIndex];
}

// Straight off the lane. Deliberately NOT resolved through the RoadZone attribute's spans: that attribute
// overrides the base FRoadZone fields per S, and TrafficPriority lives on the LANE, not on its zone -- a
// stretch of lane does not become more or less important to traffic because its surface type changed.
double FProceduralPolygon_RoadLane::GetTrafficPriority() const
{
	return GetLane().TrafficPriority;
}

const FRoadLane& FProceduralPolygon_RoadLane::GetLane() const
{
	check(LaneIndex != MetaRoad::ZeroLaneIndex);
	if (LaneIndex > 0)
	{
		return GetSection().Right[LaneIndex - 1];
	}
	else
	{
		return GetSection().Left[-LaneIndex - 1];
	}
}

const TMap<TSoftClassPtr<URoadLaneAttributeDescriptor>, FRoadLaneAttribute>& FProceduralPolygon_RoadLane::GetLaneAttributes() const
{
	if (LaneIndex != MetaRoad::ZeroLaneIndex)
	{
		return GetLane().Attributes;
	}
	else
	{
		return GetSection().Attributes;
	}
}

double FProceduralPolygon_RoadLane::GetStartOffset() const
{
	if (LaneIndex != MetaRoad::ZeroLaneIndex)
	{
		return GetLane().GetStartOffset();
	}
	else
	{
		return GetSection().SOffset;
	}
}

double FProceduralPolygon_RoadLane::GetEndOffset() const
{
	if (LaneIndex != MetaRoad::ZeroLaneIndex)
	{
		return GetLane().GetEndOffset();
	}
	else
	{
		return GetSection().SOffsetEnd_Cached;
	}
}

bool FProceduralPolygon_RoadLane::OnCompleteArrangement(FRoadCompletionSink& Sink)
{
	if (ResultInfo.HasFailed())
	{
		return false;
	}

	FRoadVertexTable& Vertices = Sink.Vertices;

	if (!ProcessPolyline(Vertices, InsideLineInfo, InsideLineVertices, /*bLoopSeam*/ false))
	{
		ResultInfo.SetFailed(FText::Format(LOCTEXT("FProceduralPolygon_RoadLane_InsideLineNotFound", "FProceduralPolygon_RoadLane: {0}: Inside line not found after arrangement"), GetDescription()));
		return false;
	}

	if (LaneIndex != MetaRoad::ZeroLaneIndex)
	{
		if (!ProcessPolyline(Vertices, OutsideLineInfo, OutsideLineVertices, /*bLoopSeam*/ false))
		{
			ResultInfo.SetFailed(FText::Format(LOCTEXT("FProceduralPolygon_RoadLane_OutsideLineNotFound", "FProceduralPolygon_RoadLane: {0}: Outside line not found after arrangement"), GetDescription()));
			return false;
		}

		if (!bIsLoop)
		{
			if (!ProcessPolyline(Vertices, BeginCapInfo, BeginCapVertices, /*bLoopSeam*/ false))
			{
				ResultInfo.SetFailed(FText::Format(LOCTEXT("FProceduralPolygon_RoadLane_BeginCapeNotFound", "FProceduralPolygon_RoadLane: {0}: BeginCap line not found after arrangement"), GetDescription()));
				return false;
			}

			if (!ProcessPolyline(Vertices, EndCapInfo, EndCapVertices, /*bLoopSeam*/ false))
			{
				ResultInfo.SetFailed(FText::Format(LOCTEXT("FProceduralPolygon_RoadLane_EndCapLineNotFound", "FProceduralPolygon_RoadLane: {0}: EndCap line not found after arrangement"), GetDescription()));
				return false;
			}
		}
		else
		{
			if (!ProcessPolyline(Vertices, BeginCapInfo, BeginCapVertices, /*bLoopSeam*/ true))
			{
				ResultInfo.SetFailed(FText::Format(LOCTEXT("FProceduralPolygon_RoadLane_LoopSeamNotFound", "FProceduralPolygon_RoadLoop: {0}: LoopSeam line not found after arrangement"), GetDescription()));
				return false;
			}
		}
	}

	if (LaneIndex == MetaRoad::ZeroLaneIndex)
	{
		for (int i = 0; i < InsideLineVertices.Num() - 1; ++i)
		{
			Boundary.Add({ InsideLineVertices[i], InsideLineVertices[i + 1] });
		}
	}
	else if (bIsLoop)
	{
		FAxisAlignedBox2d InsideBound;
		for (int i = 0; i < InsideLineVertices.Num() - 1; ++i)
		{
			const auto& It = Owner.Vertices3d[InsideLineVertices[i]].Infos[this];
			InsideBound.Contain(FVector2D{ It.Pos.Location });
		}
		FAxisAlignedBox2d OutsideBound;
		for (int i = 0; i < OutsideLineVertices.Num() - 1; ++i)
		{
			const auto& It = Owner.Vertices3d[OutsideLineVertices[i]].Infos[this];
			OutsideBound.Contain(FVector2D{ It.Pos.Location });
		}

		auto AddBoundaries = [this](const TArray<int> & InBoundary, const TArray<int>& InHole)
		{
			for (int i = 0; i < InBoundary.Num() - 1; ++i)
			{
				Boundary.Add({ InBoundary[i], InBoundary[i + 1] });
			}
			Holes.Add({});
			for (int i = 0; i < InHole.Num() - 1; ++i)
			{
				Holes[0].Add({ InHole[i], InHole[i + 1]});
			}
			if (InBoundary.Num())
			{
				LocalSplineBounds.Contain(FVector2D{
					GetRoadSpline().SplineCurves.GetSplineLength(),
					Owner.Vertices3d[InBoundary[0]].Infos[this].Pos.ROffset
				});
			}
		};

		if (InsideBound.Area() > OutsideBound.Area())
		{
			AddBoundaries(InsideLineVertices, OutsideLineVertices);
		}
		else 
		{
			AddBoundaries(OutsideLineVertices, InsideLineVertices);
		}
	}
	else
	{
		for (int i = 0; i < InsideLineVertices.Num() - 1; ++i)
		{
			Boundary.Add({ InsideLineVertices[i], InsideLineVertices[i + 1] });
		}
		for (int i = 0; i < EndCapVertices.Num() - 1; ++i)
		{
			Boundary.Add({ EndCapVertices[i], EndCapVertices[i + 1] });
		}
		for (int i = OutsideLineVertices.Num() - 1; i >= 1; --i)
		{
			Boundary.Add({ OutsideLineVertices[i], OutsideLineVertices[i - 1] });
		}
		for (int i = BeginCapVertices.Num() - 1; i >= 1; --i)
		{
			Boundary.Add({ BeginCapVertices[i], BeginCapVertices[i - 1] });
		}
	}

	auto MakePoly = [this](TArray<FIndex2i>& InBoundary)
	{
		TArray<FVector2d> Vertex2d;
		{
			const auto& FirstInfo = Owner.Vertices3d[InBoundary[0].A].Infos[this];
			Vertex2d.Add(FVector2D{ FirstInfo.Pos.Location });
			LocalSplineBounds.Contain(FVector2D{ FirstInfo.Pos.SOffset, FirstInfo.Pos.ROffset });
		}
		for (const auto& It : InBoundary)
		{
			const auto& Info = Owner.Vertices3d[It.B].Infos[this];
			Vertex2d.Add(FVector2D{ Info.Pos.Location });
			LocalSplineBounds.Contain(FVector2D{ Info.Pos.SOffset, Info.Pos.ROffset });
		}
		auto Poly = UE::Geometry::FPolygon2d(Vertex2d);

		if (!Poly.IsClockwise())
		{
			Algo::Reverse(InBoundary);
			for (auto& It : InBoundary)
			{
				It = FIndex2i{ It.B, It.A };
			}
		}

		return Poly;
	};


	Poly2d = MakePoly(Boundary);

	if (Holes.Num())
	{
		MakePoly(Holes[0]);
	}

	GetSplineBounds().Contain(LocalSplineBounds);

	return true;
}

bool FProceduralPolygon_RoadLane::ProcessPolyline(FRoadVertexTable& Vertices, const FLineInfo& LineInfo, TArray<int>& VIDs, bool bLoopSeam)
{
	if (!FindPolyline(Owner.GetGraph(), LineInfo, VIDs))
	{
		return false;
	}

	for (int i = 0; i < VIDs.Num(); ++i)
	{
		AddVertexInfo(Vertices, VIDs[i], bLoopSeam, false);
	}

	return true;
};

void FProceduralPolygon_RoadLane::AddVertexInfo(FRoadVertexTable& Vertices, int VID, bool bLoopSeam) const
{
	AddVertexInfo(Vertices, VID, bLoopSeam, true);
}

void FProceduralPolygon_RoadLane::AddVertexInfo(FRoadVertexTable& Vertices, int VID, bool bLoopSeam, bool bWithUV1) const
{
	check(Owner.GetGraph().IsVertex(VID));

	const auto& SplineBounds = GetSplineBounds();

	// Both alphas normalize a lateral position by a WIDTH, and both widths can legitimately be zero:
	//   - the lane width, wherever a lane tapers to a point (a slip lane opening out of nothing, a lay-by
	//     closing) -- the correct way to author a lane appearing mid-road, since it leaves no step in the kerb;
	//   - the road-wide R extent, on a degenerate/one-vertex spline.
	// Dividing there produced NaN and fed it straight into UV0/UV1 of the drive surface. Collapse to 0 instead:
	// at zero width the inner and outer edges ARE the same line, so 0 (the inner edge) is the honest answer.
	const double RoadWidth = SplineBounds.Max.Y - SplineBounds.Min.Y;
	auto NormalizeLateral = [](double Numerator, double Width)
	{
		return FMath::IsNearlyZero(Width) ? 0.0 : Numerator / Width;
	};

	if (auto* FoundVertex = Vertices[VID].Infos.Find(this))
	{
		// If found just update and return
		FoundVertex->Alpha1 = bWithUV1 ? NormalizeLateral(FoundVertex->Pos.ROffset - SplineBounds.Max.Y, RoadWidth) : 0.0; // Alpha1 = [0..1]
		FoundVertex->bLoopSeam = FoundVertex->bLoopSeam || bLoopSeam;
		return;
	}

	const auto& RoadSplineCache = GetRoadSpline();

	const auto V2d = Owner.GetGraph().GetVertex(VID);
	const auto Pos = Owner.Inputs.Splines[GetSplineIndex()]->UpRayIntersection(V2d);

	// The lane frame, resolved S and road ROffset included -- see GetLaneEdgesAt, which is the ONE spelling of
	// this and the reason it can no longer be got wrong here.
	double ROffset1 = 0.0;
	double ROffset2 = 0.0;
	GetLaneEdgesAt(Pos.SOffset, ROffset1, ROffset2);

	auto& VertexInfo = Vertices[VID].Infos.Add(this);
	VertexInfo.Poly = this;
	VertexInfo.Pos = Pos;
	VertexInfo.Pos.Location.X = V2d.X;
	VertexInfo.Pos.Location.Y = V2d.Y;
	VertexInfo.Alpha0 = NormalizeLateral(Pos.ROffset - ROffset1, ROffset2 - ROffset1);  // Alpha0 = [0..1]
	VertexInfo.Alpha1 = bWithUV1 ? NormalizeLateral(VertexInfo.Pos.ROffset - SplineBounds.Max.Y, RoadWidth) : 0.0; // Alpha1 = [0..1]
	VertexInfo.VID = VID;
	VertexInfo.bLoopSeam = bLoopSeam;
	VertexInfo.HeightOffset = 0;

	if (const FRoadZoneDriving* LaneDriving = GetRoadZone().GetPtr<FRoadZoneDriving>())
	{
		if (LaneDriving && LaneDriving->bInvertUV0)
		{
			VertexInfo.Alpha0 = 1.0 - VertexInfo.Alpha0;
		}
	}
	else if (const FRoadZoneSidewalk* LaneSidewalk = GetRoadZone().GetPtr<FRoadZoneSidewalk>())
	{
		VertexInfo.HeightOffset = LaneSidewalk->DefaultHeight;

		const FRoadLaneAttributeSidewalkHeightValue DefHeightValue(VertexInfo.HeightOffset);

		const auto& Lane = GetLane();

		for (const auto& [Desc, Attribute] : Lane.Attributes)
		{
			if (Attribute.IsChildOf<FRoadLaneAttributeSidewalkHeightValue>())
			{
				VertexInfo.HeightOffset = Attribute.Evaluate(VertexInfo.Pos.SOffset - GetStartOffset(), DefHeightValue).Height;
			}
		}

		for (const auto& [Desc, Attribute] : Lane.Attributes)
		{
			if (Attribute.IsChildOf<FRoadLaneAttributePolygonCustomizationValue>())
			{
				for (auto& Key : Attribute.Keys)
				{
					if (auto* Value = Key.GetValuePtr< FRoadLaneAttributePolygonCustomizationValue>())
					{
						VertexInfo.HeightOffset = Value->GetHeightOffset(*this, Key.SOffset, Pos.SOffset, VertexInfo.Alpha0, VertexInfo.HeightOffset);
					}
				}
			}
		}
	}
}

const TInstancedStruct<FRoadZone>& FProceduralPolygon_RoadLane::GetRoadZone() const
{ 
	if (LaneIndex != MetaRoad::ZeroLaneIndex)
	{
		return GetLane().RoadZone;
	}
	else
	{
		static const TInstancedStruct<FRoadZone> Dummy;
		return Dummy;
	}
}

const TInstancedStruct<FRoadZone>& FProceduralPolygon_RoadLane::GetRoadZoneAt(double SOffset) const
{
	if (ZoneSpans.IsEmpty())
	{
		return GetRoadZone();
	}

	const int32 Index = MetaRoad::FindRoadLaneZoneSpan(ZoneSpans, SOffset);
	return (Index != INDEX_NONE) ? ZoneSpans[Index].Zone : GetRoadZone();
}

const TInstancedStruct<FRoadZone>& FProceduralPolygon_RoadLane::GetRoadZoneForTri(int TID) const
{
	// The empty case is the norm; keeping it ahead of FindTri is what makes a lane without the attribute
	// cost exactly what it did before (three map lookups per triangle per op is not free).
	if (ZoneSpans.IsEmpty())
	{
		return GetRoadZone();
	}

	const FTriInfo TriInfo = FindTri(TID);
	if (!TriInfo.IsValid())
	{
		return GetRoadZone();
	}

	// Mean S of the three corners. InsertZoneBoundaryEdges put a CONSTRAINED edge on every boundary, so no
	// claimed triangle straddles one and the mean always lands in the span the whole triangle belongs to.
	// GetSOffset (not Pos.SOffset) because a loop seam vertex reads as 0 or SplineLength depending on which
	// side of the seam the triangle sits.
	const double S = (GetSOffset(TriInfo, TID, TriInfo.A->VID)
		            + GetSOffset(TriInfo, TID, TriInfo.B->VID)
		            + GetSOffset(TriInfo, TID, TriInfo.C->VID)) / 3.0;

	return GetRoadZoneAt(S);
}

void FProceduralPolygon_RoadLane::GetDistinctRoadZones(TArray<const TInstancedStruct<FRoadZone>*>& Out) const
{
	Out.Reset();
	Out.Add(&GetRoadZone());
	for (const FRoadLaneZoneSpan& Span : ZoneSpans)
	{
		Out.Add(&Span.Zone);
	}
}

void FProceduralPolygon_RoadLane::InsertZoneBoundaryEdges(FRoadArrangementBuilder& Builder, const TArray<FVector2D>& InsideLine2D, const TArray<FVector2D>& OutsideLine2D)
{
	// Without a constrained edge at the boundary the Delaunay lets triangles straddle it, and a material /
	// UV-density change would then follow a zigzag of triangle edges instead of a straight cross-section.
	//
	// GID = Other + PID = -1 is the curb-cut "rung" idiom (FRoadLaneAttributeCurbCutValue::OnPolygonCreated):
	// an untracked edge never becomes a polygon boundary, so FindPolyline ignores it and this polygon still
	// claims the triangles on BOTH sides -- the lane stays ONE polygon that merely gained an interior seam.
	//
	// Both endpoints are SNAPPED ONTO an existing boundary vertex rather than re-sampled, and the span is
	// skipped when either side has none. Re-sampling GetRoadPosition() looks equivalent -- GetPolyline() put a
	// point at exactly this S -- but is not: a sidewalk with cap curves calls RemovePointsFromEnd/Begin, which
	// strip MaxValue * LaneWidth cm off each end of BOTH polylines, boundary points included. The outer end of
	// such a span has no neighbouring lane to re-supply the vertex, so a re-sampled edge would introduce a
	// vertex outside every polygon -- one with no FRoadVertexInfo, which fails the whole build at the height
	// pass ("Mesh is broken", RoadBaseOp). Snapping also absorbs the case where NormalizePolyline kept a
	// neighbouring sample instead of ours.
	auto& RoadSplineCache = GetRoadSpline();

	for (const FRoadLaneZoneSpan& Span : ZoneSpans)
	{
		// The first span may start at the lane start, where the begin cap already IS the cross edge.
		if (Span.S0 - GetStartOffset() < GeomUtils::DefSnapDistance)
		{
			continue;
		}

		const FVector2D Inner{ RoadSplineCache.GetRoadPosition(SectionIndex, LaneIndex, 0.0, Span.S0, ESplineCoordinateSpace::World).Location };
		const FVector2D Outer{ RoadSplineCache.GetRoadPosition(SectionIndex, LaneIndex, 1.0, Span.S0, ESplineCoordinateSpace::World).Location };

		const int32 InnerIndex = FindPointOnLine2D(InsideLine2D, Inner);
		const int32 OuterIndex = FindPointOnLine2D(OutsideLine2D, Outer);

		if (InnerIndex == INDEX_NONE || OuterIndex == INDEX_NONE)
		{
			// Truncated away by a sidewalk cap (or dropped as a self-intersection). The zone still applies to
			// the triangles there -- only the straight seam is lost, and the boundary follows triangle edges.
			continue;
		}

		Builder.AddConstraintEdge(InsideLine2D[InnerIndex], OutsideLine2D[OuterIndex]);
	}
}

FText FProceduralPolygon_RoadLane::GetDescription() const
{
	return FText::Format(LOCTEXT("FProceduralPolygon_RoadLane_GetDescription", "RoadLanePoly (ComponentName: \"{0}\", SectionIndex: {1}, LaneIndex: {2})"),
		FText::FromString(GetRoadSpline().GetOriginSplineName()),
		FText::AsNumber(SectionIndex), 
		FText::AsNumber(LaneIndex)
	);
}

/**
 * meta.road.LogUVOutliers, for one layer of one triangle.
 *
 * FOUR TESTS, and the reason there are four is that each of the first three is BLIND to what the next one
 * catches -- which cost four rounds of reading silence as a clean result:
 *
 *   1. the SPAN in tiles. Absolute, so it cannot tell a 5 cm triangle carrying 2 tiles (ruinous) from a 9 m one
 *      carrying the same 2 (ordinary road). With SurfaceDensityMode = None the triangles are lane-sized, so the
 *      threshold has to be generous and a narrow crushed band slips straight through.
 *   2. the STRETCH -- texels per centimetre against the rate this layer should run at, per EDGE and on BOTH
 *      AXES. V alone was a real gap: UV0's U is Alpha0, a lateral position over the LANE WIDTH, so it blows up
 *      where a lane tapers to a point while V stays perfectly well behaved. But a stretch test only sees a
 *      RATE, so an OFFSET -- Alpha0 measured against the wrong lane -- passes it untouched.
 *   3. a corner whose raw S is outside this polygon's own section, which is that offset made visible.
 *   4. the SEAM dump, which ignores all three: when the picture disagrees with every threshold, the only way
 *      forward is to read the numbers off the spot the eye is pointing at.
 *
 * Whatever they conclude, the running maximum is announced -- a silent detector is indistinguishable from a
 * build that does not contain one, and that ambiguity cost three more rounds on its own.
 *
 * NONE of them can see MinV: it is constant across the triangle and cancels out of every difference taken here.
 */
void FProceduralPolygon_RoadLane::ProbeUVLayer(const FUVProbe& Probe, int32 Layer, double NominalU, double NominalV,
                                               const FVector2f& UV_A, const FVector2f& UV_B, const FVector2f& UV_C) const
{
	if (CVarLogUVOutliers.GetValueOnAnyThread() == 0)
	{
		return;
	}

	const FVector2f* const UV[3] = { &UV_A, &UV_B, &UV_C };

	const double SpanU = FMath::Max3(UV_A.X, UV_B.X, UV_C.X) - FMath::Min3(UV_A.X, UV_B.X, UV_C.X);
	const double SpanV = FMath::Max3(UV_A.Y, UV_B.Y, UV_C.Y) - FMath::Min3(UV_A.Y, UV_B.Y, UV_C.Y);
	const double Limit = CVarUVOutlierTiles.GetValueOnAnyThread();

	const FVector& P_A = Owner.Vertices3d[Probe.Corners[0]->VID].Vertex;
	const FVector& P_B = Owner.Vertices3d[Probe.Corners[1]->VID].Vertex;
	const FVector& P_C = Owner.Vertices3d[Probe.Corners[2]->VID].Vertex;
	const FVector* const P[3] = { &P_A, &P_B, &P_C };
	const FVector Centre = (P_A + P_B + P_C) / 3.0;

	// ---- 2. stretch, per edge, both axes ----
	const double StretchLimit = CVarUVStretchRatio.GetValueOnAnyThread();
	const double NominalRate[2] = { FMath::Abs(NominalU), FMath::Abs(NominalV) };
	double WorstStretch[2] = { 0.0, 0.0 };
	if (StretchLimit > 0.0)
	{
		for (int32 Axis = 0; Axis < 2; ++Axis)
		{
			// A zero nominal means the layer has no rate to compare against here -- UV0's U on a lane whose
			// width has genuinely collapsed. Skipped rather than divided by.
			if (NominalRate[Axis] <= UE_DOUBLE_SMALL_NUMBER)
			{
				continue;
			}
			for (int32 i = 0; i < 3; ++i)
			{
				const int32 j = (i + 1) % 3;
				const double EdgeLen = FVector::Dist(*P[i], *P[j]);
				// A degenerate edge is skipped rather than reported: two coincident corners divide by ~0 and
				// would name every welded seam in the road. Their SPAN still trips the absolute test.
				if (EdgeLen > 0.1)
				{
					const double D = (Axis == 0)
						? FMath::Abs(UV[i]->X - UV[j]->X)
						: FMath::Abs(UV[i]->Y - UV[j]->Y);
					WorstStretch[Axis] = FMath::Max(WorstStretch[Axis], (D / EdgeLen) / NominalRate[Axis]);
				}
			}
		}
	}

	// PROOF OF LIFE, before any early-out: turning the cvar on ALWAYS produces output, so silence can only ever
	// mean the code is not loaded.
	for (int32 Axis = 0; Axis < 2; ++Axis)
	{
		if (WorstStretch[Axis] > WorstUVStretchSeen[Axis])
		{
			WorstUVStretchSeen[Axis] = WorstStretch[Axis];
			UE_LOG(LogMetaRoad, Log,
				TEXT("MetaRoad UV scan: spline \"%s\" section %d lane %d -- worst %s stretch so far x%.2f ")
				TEXT("(reports above x%.1f), UV%d tri %d"),
				*GetRoadSpline().GetOriginSplineName(), SectionIndex, LaneIndex,
				Axis == 0 ? TEXT("U") : TEXT("V"), WorstStretch[Axis], StretchLimit, Layer, Probe.TID);
		}
	}

	// ---- 3. a corner outside this polygon's own S window ----
	// A vertex this polygon owns belongs in this polygon's S window, so anything outside it is wrong whatever
	// the cause. The tolerance is generous because a boundary vertex legitimately sits ON an end.
	const double WindowS0 = GetStartOffset();
	const double WindowS1 = GetEndOffset();
	const double WindowSlack = FMath::Max(10.0, 0.01 * (WindowS1 - WindowS0));
	bool bCornerOutOfSection = false;
	for (int32 i = 0; i < 3; ++i)
	{
		const double S = Probe.Corners[i]->Pos.SOffset;
		if (S < WindowS0 - WindowSlack || S > WindowS1 + WindowSlack)
		{
			bCornerOutOfSection = true;
		}
	}

	// ---- 4. the seam dump, which needs no coordinates ----
	// On a closed spline the join IS S = 0 and S = the arc length, and after GetSOffset unwraps a straddling
	// triangle its corners sit on both sides of the latter.
	const double SeamBand = CVarUVDumpSeam.GetValueOnAnyThread();
	bool bNearSeam = false;
	if (SeamBand > 0.0 && GetRoadSpline().IsClosedLoop())
	{
		const double Arc = GetRoadSpline().SplineCurves.GetSplineLength();
		for (int32 i = 0; i < 3; ++i)
		{
			const double S = Probe.WrittenS[i];
			if (FMath::Abs(S) <= SeamBand || FMath::Abs(S - Arc) <= SeamBand)
			{
				bNearSeam = true;
			}
		}
	}

	// NaN fails every comparison and is therefore REPORTED rather than skipped, deliberately: a NaN UV is the
	// historic symptom of these same divisions (see NormalizeLateral in AddVertexInfo).
	if (SpanU <= Limit && SpanV <= Limit
		&& !(WorstStretch[0] > StretchLimit) && !(WorstStretch[1] > StretchLimit)
		&& !bCornerOutOfSection && !bNearSeam)
	{
		return;
	}

	// BOTH lengths, because they are two different numbers and a whole class of seam bug is them disagreeing:
	// the ARC length is what GetSOffset unwraps a seam to, the BOUNDS extent is what the vertices' own re-solved
	// S actually reached. On an open road they may legitimately differ (trimmed sections, a cap curve); on a
	// CLOSED one a gap means the ring's vertices never resolved onto the high branch, which is the state that
	// put a fractional tile count across the seam.
	const double ArcLength = GetRoadSpline().SplineCurves.GetSplineLength();
	const double BoundsExtent = GetSplineBounds().Max.X - GetSplineBounds().Min.X;
	UE_LOG(LogMetaRoad, Warning,
		TEXT("MetaRoad UV outlier: UV%d spans U=%.2f V=%.2f tiles (limit %.2f), stretch U x%.1f V x%.1f (limit x%.1f) ")
		TEXT("on tri %d, spline %d \"%s\", corner outside section: %s, ")
		TEXT("section %d, lane %d; centre %.0f %.0f %.0f; aligned UV0=%.6g UV1=%.6g, UVMaxSize=%d; ")
		TEXT("closed loop=%s, aligned against %.1f (arc %.1f, bounds extent %.1f), UV0 tiles over it %.4f"),
		Layer, SpanU, SpanV, Limit, WorstStretch[0], WorstStretch[1], StretchLimit,
		Probe.TID, GetSplineIndex(), *GetRoadSpline().GetOriginSplineName(),
		bCornerOutOfSection ? TEXT("YES") : TEXT("no"),
		SectionIndex, LaneIndex, Centre.X, Centre.Y, Centre.Z,
		Probe.AlignedUV0, Probe.AlignedUV1, Probe.UVMaxSize,
		GetRoadSpline().IsClosedLoop() ? TEXT("yes") : TEXT("no"),
		Probe.SnapLength, ArcLength, BoundsExtent, ArcLength * Probe.AlignedUV0);

	// PER CORNER, and this is the half that names the cause. Alpha0 is measured-R minus the lane's inner edge
	// over the lane WIDTH, so a blown U is always one of: a width that has collapsed (the taper apex), or a
	// numerator in the wrong frame. Printing the width and the road-level R shift beside Alpha0 separates those
	// without another build -- and the UV that was WRITTEN, which every earlier version of this omitted while
	// printing only the mapping's inputs.
	const TCHAR* const Names[3] = { TEXT("A"), TEXT("B"), TEXT("C") };
	for (int32 i = 0; i < 3; ++i)
	{
		const double S = Probe.Corners[i]->Pos.SOffset;
		// The SAME call the mapping made, or the log reports a width the mapping never saw -- which is precisely
		// how this read "lane width=0.000 cm" while the geometry was fine.
		const double Width = GetLaneWidthAt(S);
		const double RoadShift = GetRoadSpline().EvalROffset(ResolveFrameSOffset(S));
		// The WORLD POSITION is what turns "these two vertices should have welded" from a theory into a number:
		// two cap rows at a ring's seam are the same place, so if they are separate VIDs the log has to say by
		// how far they missed.
		UE_LOG(LogMetaRoad, Warning,
			TEXT("    corner %s VID %d at %.3f %.3f %.3f: S=%.1f (written %.1f) R=%.2f Alpha0=%.4f ")
			TEXT("Alpha1=%.4f | lane width=%.3f cm, road R shift=%.2f cm, shift/width=%.3f | UV%d=(%.4f, %.4f)"),
			Names[i], Probe.Corners[i]->VID, P[i]->X, P[i]->Y, P[i]->Z, S, Probe.WrittenS[i],
			Probe.Corners[i]->Pos.ROffset, Probe.Corners[i]->Alpha0, Probe.Corners[i]->Alpha1, Width, RoadShift,
			(Width > UE_DOUBLE_SMALL_NUMBER) ? RoadShift / Width : 0.0,
			Layer, UV[i]->X, UV[i]->Y);
	}
}

bool FProceduralPolygon_RoadLane::SetUVLayers(FDynamicMesh3& Mesh, int TID) const
{
	check(Mesh.Attributes()->NumUVLayers() >= 2);

	const int UVMaxSize = Owner.Params.UVMaxSize;

	// NOT the bounds extent on a ring -- see MetaRoad::UVAlignmentLength. A closed spline has to snap against
	// the ARC LENGTH, because that is the number GetSOffset unwraps its seam to, and only then is V an integer
	// there. The bounds' own upper edge is a FindNearest coin flip at the seam and lands short of it as often
	// as not.
	const double SplineLength = MetaRoad::UVAlignmentLength(GetRoadSpline(), GetSplineBounds());

	// Snap the tile count to a whole number so V closes on a CLOSED spline's seam (GetSOffset returns exactly
	// SplineLength there, hence an integer V). Clamped to >= 1: RoundToInt is 0 whenever SplineLength < 0.5/Scale
	// (under 200 cm for UV0, 500 cm for UV1) -- which collapsed the whole V axis, and Alpha1Mul with it, so a short
	// junction connector sampled a single texel. The length guard covers empty/degenerate spline bounds.
	// The rule itself lives in MetaRoad::AlignedUVScale (RoadPolygonCommon), where it can be asked in isolation.
	auto Aligned = [SplineLength](double Scale) { return MetaRoad::AlignedUVScale(SplineLength, Scale); };

	const double UV0ScaleFactorAligned = Aligned(Owner.Params.UV0ScaleFactor);
	const double UV1ScaleFactorAligned = Aligned(Owner.Params.UV1ScaleFactor);

	const double Alpha1Mul = GetSplineBounds().Extents().Y * UV1ScaleFactorAligned * 2.0;

	auto TriInfo = FindTri(TID);

	if (ensure(TriInfo.IsValid()))
	{
		const double SOffsetA = GetSOffset(TriInfo, TID, TriInfo.A->VID);
		const double SOffsetB = GetSOffset(TriInfo, TID, TriInfo.B->VID);
		const double SOffsetC = GetSOffset(TriInfo, TID, TriInfo.C->VID);

		// Resolved PER TRIANGLE: a RoadZone attribute key can change bOverrideUVDensity along S. With no
		// spans GetRoadZoneAt() returns the lane zone straight away, so this is the old whole-polygon value.
		const double Density = ResolveUVDensity(GetRoadZoneAt((SOffsetA + SOffsetB + SOffsetC) / 3.0), Owner.Params.DefaultUVDensity);
		// UV2 is the uniform-density layer. Tile snapping only buys a seamless wrap on a closed spline; on an open one
		// it is pure density error (up to 0.5/N -- 25% at N=2), so it is applied only where it pays for itself.
		//
		// THE SPLINE'S OWN FLAG, not this polygon's IsLoop(). The latter is the recovered CHAIN closing on the
		// same VID, which is true only of a lane that spans the whole ring -- add a second FRoadLaneSection to a
		// closed road and every lane in it reports false while the road is still a ring that V must wrap on. So
		// UV2 stopped aligning the moment a ring gained a section, silently, and only on UV2. Same confusion the
		// seam unwrap was fixed for; this is the other half of it.
		const double UV2Factor = GetRoadSpline().IsClosedLoop() ? Aligned(Density) : Density;

		// UV0's U is Alpha0 -- 0 at the lane's inner edge, 1 at its outer -- so its nominal rate is one unit per
		// LANE WIDTH, measured at this triangle. UV1 and UV2 carry their own scale in both axes and need no such
		// lookup (UV1's dU/dROffset works out to UV1ScaleFactorAligned exactly, since Alpha1Mul is the road
		// width times that scale and Alpha1 divides by the road width again).
		const double SMid = (SOffsetA + SOffsetB + SOffsetC) / 3.0;
		const double LaneWidthHere = GetLaneWidthAt(SMid);
		const double NominalU0 = (LaneWidthHere > UE_DOUBLE_SMALL_NUMBER) ? (1.0 / LaneWidthHere) : 0.0;

		// THE THREE LAYERS DIFFER ONLY IN HOW U IS BUILT and at what rate V runs, so they are a table rather than
		// three near-identical copies of the same twelve lines.
		//
		// The order is preserved exactly -- layer 0 appends A, B, C, then layer 1, then layer 2 -- and it has to
		// be: the element ids that order produces are observable through meta.road.BuildFingerprint.
		const double VRate[3]    = { UV0ScaleFactorAligned, UV1ScaleFactorAligned, UV2Factor };
		const double NominalU[3] = { NominalU0,             UV1ScaleFactorAligned, Density   };

		// WHERE V STARTS, in tiles -- 0 for a road that grows out of nothing, which is every road until one is
		// connected to it. See FRoadSplineUVOrigin: without it every road restarts its texture at its own
		// S = 0, so the pattern jumps at a joint by frac(the neighbour's V there). At a spline END that
		// fraction happens to be zero on UV0/UV1 because AlignedUVScale snapped the count to a whole number;
		// mid-spline -- an exit ramp leaving at an arbitrary station -- it is anything at all.
		const double VOrigin[3] = {
			Owner.Inputs.GetSplineVOrigin(GetSplineIndex(), 0),
			Owner.Inputs.GetSplineVOrigin(GetSplineIndex(), 1),
			Owner.Inputs.GetSplineVOrigin(GetSplineIndex(), 2),
		};

		auto MakeU = [Alpha1Mul, Density](int32 Layer, const FRoadVertexInfo& Info) -> float
		{
			switch (Layer)
			{
			case 0:  return static_cast<float>(Info.Alpha0);
			case 1:  return static_cast<float>((Info.Alpha1 - 0.5) * Alpha1Mul + 0.5);
				// UV2's U is centimetres from the SPLINE's reference line, so it runs continuously across lane
				// boundaries. (It used to be Alpha2 -- centimetres from each LANE's inner edge, restarting at 0 on
				// every lane, which cut the tiling mid-texel at every lane edge.)
			default: return static_cast<float>(Info.Pos.ROffset * Density);
			}
		};

		const FRoadVertexInfo* const Corners[3] = { TriInfo.A, TriInfo.B, TriInfo.C };
		const double CornerS[3] = { SOffsetA, SOffsetB, SOffsetC };

		FUVProbe Probe;
		Probe.TID = TID;
		for (int32 i = 0; i < 3; ++i)
		{
			Probe.Corners[i]  = Corners[i];
			Probe.WrittenS[i] = CornerS[i];
		}
		Probe.AlignedUV0 = UV0ScaleFactorAligned;
		Probe.AlignedUV1 = UV1ScaleFactorAligned;
		Probe.SnapLength = SplineLength;
		Probe.UVMaxSize  = UVMaxSize;

		for (int32 Layer = 0; Layer < 3; ++Layer)
		{
			FDynamicMeshUVOverlay* UVLayer = (Layer < Mesh.Attributes()->NumUVLayers())
				? Mesh.Attributes()->GetUVLayer(Layer) : nullptr;
			if (!UVLayer)
			{
				continue;
			}

			// The chain origin is part of V before anything else looks at it -- including MinV, which has to
			// be computed from the value actually written or it stops being a whole number of tiles away.
			const double V[3] = {
				VOrigin[Layer] + CornerS[0] * VRate[Layer],
				VOrigin[Layer] + CornerS[1] * VRate[Layer],
				VOrigin[Layer] + CornerS[2] * VRate[Layer],
			};

			// MinV keeps V in a workable range by subtracting a whole multiple of UVMaxSize -- invisible to a
			// tiling texture, and identical for all three corners, which is exactly why no per-triangle test can
			// see it. It cancels out of every difference the probe below takes.
			int MinV = static_cast<int>(FMath::Min3(V[0], V[1], V[2]));
			MinV = MinV - MinV % UVMaxSize;

			// Hoisted into locals so the probe reads the numbers that were actually WRITTEN -- a second copy of
			// these expressions is a second thing to keep in sync, and the one that drifts is the one that is only
			// compiled into a diagnostic.
			const FVector2f UV[3] = {
				FVector2f(MakeU(Layer, *Corners[0]), static_cast<float>(V[0] - MinV)),
				FVector2f(MakeU(Layer, *Corners[1]), static_cast<float>(V[1] - MinV)),
				FVector2f(MakeU(Layer, *Corners[2]), static_cast<float>(V[2] - MinV)),
			};

			UVLayer->SetTriangle(TID, FIndex3i{
				UVLayer->AppendElement(UV[0]),
				UVLayer->AppendElement(UV[1]),
				UVLayer->AppendElement(UV[2])
			});

			ProbeUVLayer(Probe, Layer, NominalU[Layer], VRate[Layer], UV[0], UV[1], UV[2]);
		}

		return true;
	}

	return false;
}


TArray<FRoadPosition> FProceduralPolygon_RoadLane::GetPolyline(int InLaneIndex, double Alpha) const
{
	auto& RoadSplineCache = GetRoadSpline();

	if (!RoadSplineCache.RoadLayout.Sections.IsValidIndex(SectionIndex))
	{
		return {};
	}

	const auto& Section = RoadSplineCache.RoadLayout.Sections[SectionIndex];

	if (InLaneIndex != MetaRoad::ZeroLaneIndex && !Section.CheckLaneIndex(InLaneIndex))
	{
		return {};
	}

	TArray<FRoadPosition> OutPoints;

	if (InLaneIndex != MetaRoad::ZeroLaneIndex)
	{
		const auto& Lane = Section.GetLaneByIndex(InLaneIndex);


		for (int i = Lane.GetStartSectionIndex(); i <= Lane.GetEndSectionIndex(); ++i)
		{
			TArray<FRoadPosition> TmpPoints;
			if (RoadSplineCache.ConvertSplineToPolyline(
				[this, InLaneIndex, &RoadSplineCache, Alpha](double SOffset, ESplineCoordinateSpace::Type CoordinateSpace)
				{
					return RoadSplineCache.GetRoadPosition(SectionIndex, InLaneIndex, Alpha, SOffset, CoordinateSpace);
				},
				ESplineCoordinateSpace::World, MaxSquareDistanceFromSpline, MinSegmentLength,
				RoadSplineCache.RoadLayout.Sections[i].SOffset, RoadSplineCache.RoadLayout.Sections[i].SOffsetEnd_Cached,
				{}, true, TmpPoints))
			{
				if (OutPoints.Num())
				{
					OutPoints.RemoveAt(OutPoints.Num() - 1);
				}
				OutPoints.Append(MoveTemp(TmpPoints));
			}
		}

		if (Lane.RoadZone.GetPtr<FRoadZoneSidewalk>())
		{
			for (const auto& [Desc, Attribute] : Lane.Attributes)
			{
				if (Attribute.IsChildOf<FRoadLaneAttributePolygonCustomizationValue>())
				{
					for (auto& Key : Attribute.Keys)
					{
						if (auto* Value = Key.GetValuePtr< FRoadLaneAttributePolygonCustomizationValue>())
						{
							TArray<double> Segments;
							Value->GetAdditionalSplinePoints(*this, Key.SOffset, Alpha, Segments);

							TArray<FRoadPosition> AttributePoints;
							AttributePoints.Reserve(Segments.Num());
							for (double SOffset : Segments)
							{
								AttributePoints.Add(RoadSplineCache.GetRoadPosition(SectionIndex, InLaneIndex, Alpha, SOffset, ESplineCoordinateSpace::World));
							}
							GeomUtils::InsertPolyline(OutPoints, AttributePoints);
						}
					}
				}
			}
		}

		// Zone boundaries of the RoadZone attribute must be real vertices on this edge, so the constrained
		// edge InsertZoneBoundaryEdges lays across the lane meets the boundary AT a vertex instead of a
		// T-junction somewhere along a chord.
		//
		// Deliberately NOT gated by zone subtype (unlike the sidewalk-only block above): a RoadZone key is
		// legal on any lane. And deliberately keyed off `Lane` / `InLaneIndex` rather than this polygon's own
		// lane -- when the shared boundary between two lanes is assembled, this runs once for each of them
		// (see GetPolyline(ERoadLaneSide)), so both sides sample the same S and the seam welds.
		{
			TArray<double> BoundaryOffsets;
			MetaRoad::GetRoadLaneZoneBoundaryOffsets(Lane, Lane.GetStartOffset(), Lane.GetEndOffset(), BoundaryOffsets);

			// Appended then normalized in one pass. NOT GeomUtils::InsertPolyline: with more than one point it
			// first RemoveSegmant()s everything between the first and last S, which would delete the sampled
			// curve between two boundaries.
			for (double BoundaryS : BoundaryOffsets)
			{
				OutPoints.Add(RoadSplineCache.GetRoadPosition(SectionIndex, InLaneIndex, Alpha, BoundaryS, ESplineCoordinateSpace::World));
			}

			if (BoundaryOffsets.Num())
			{
				GeomUtils::NormalizePolyline(OutPoints);
			}
		}
	}
	else
	{
		RoadSplineCache.ConvertSplineToPolyline(
			[this, &RoadSplineCache](double SOffset, ESplineCoordinateSpace::Type CoordinateSpace)
			{
				return RoadSplineCache.GetRoadPosition(SectionIndex, MetaRoad::ZeroLaneIndex, 0.0, SOffset, CoordinateSpace);
			},
			ESplineCoordinateSpace::World, MaxSquareDistanceFromSpline, MinSegmentLength,
			Section.SOffset, Section.SOffsetEnd_Cached,
			{}, true, OutPoints);

		// THE SAME points the looped zone's ring takes, INSERTED the same way. This is a second sampling of the
		// reference line -- the ring is the first -- and two densities for one curve is two chains that never
		// weld. Inserted rather than passed above, so one offset is one vertex on both hosts (see
		// InsertCentreLineRingCuts).
		TArray<TArray<double>> RingCuts;
		GatherCentreLineRingOffsets(RoadSplineCache, RoadSplineCache.GetSplineLength(), RingCuts);
		InsertCentreLineRingCuts(RoadSplineCache, SectionIndex, Section.SOffset, Section.SOffsetEnd_Cached,
			RingCuts, OutPoints);
	}

	return OutPoints;
}

TArray<FRoadPosition> FProceduralPolygon_RoadLane::GetCenterPolyline(double S0, double S1) const
{
	TArray<FRoadPosition> OutPoints;

	auto& RoadSplineCache = GetRoadSpline();
	auto& Sections = RoadSplineCache.RoadLayout.Sections;

	// SUSPECTED REDUNDANCY (verify at runtime before "fixing"): GetPolyline(0/±1, 0.0) below all sample the MEMBER
	// SectionIndex's S-range, NOT this loop's `Section`, so on an N-section road the loop appends N IDENTICAL copies
	// (NormalizePolyline + GetSubPolyline then clip to [S0,S1]). Likely wasteful, possibly harmless (arrangement
	// dedup), possibly a multi-section boundary defect. Needs a baked multi-section road to confirm before changing.
	for (auto& Section: Sections)
	{
		OutPoints.Append(GetPolyline(0, 0.0));

		if(Section.Left.Num())
		{
			OutPoints.Append(GetPolyline(-1, 0.0));
		}

		if (Section.Right.Num())
		{
			OutPoints.Append(GetPolyline(+1, 0.0));
		}
	}

	GeomUtils::NormalizePolyline(OutPoints);
	OutPoints = GeomUtils::GetSubPolyline(OutPoints, S0, S1);

	return OutPoints;
}

TArray<FRoadPosition> FProceduralPolygon_RoadLane::GetPolyline(ERoadLaneSide Side) const
{
	auto& RoadSplineCache = GetRoadSpline();

	const auto& Section = RoadSplineCache.RoadLayout.Sections[SectionIndex];

	if (LaneIndex == MetaRoad::ZeroLaneIndex)
	{
		return GetCenterPolyline(Section.SOffset, Section.SOffsetEnd_Cached);
	}

	const auto& Lane = Section.GetLaneByIndex(LaneIndex);
	const double Alpha = Side == ERoadLaneSide::Inner ? 0.0 : 1.0;
	const double S0 = Lane.GetStartOffset();
	const double S1 = Lane.GetEndOffset();

	TArray<FRoadPosition> OutPoints = GetPolyline(LaneIndex, Alpha);

	if (Side == ERoadLaneSide::Inner)
	{
		if (LaneIndex == 1 || LaneIndex == -1)
		{
			OutPoints.Append(GetCenterPolyline(S0, S1));
		}
		else if(LaneIndex < 0)
		{
			OutPoints.Append(GetPolyline(LaneIndex + 1, 1.0));
		}
		else if (LaneIndex > 0)
		{
			OutPoints.Append(GetPolyline(LaneIndex - 1, 1.0));
		}
	}
	else // if (Side == ERoadLaneSide::Outer)
	{
		if (LaneIndex < 0)
		{
			OutPoints.Append(GetPolyline(LaneIndex - 1, 0.0));
		}
		else if (LaneIndex > 0)
		{
			OutPoints.Append(GetPolyline(LaneIndex + 1, 0.0));
		}
	}

	GeomUtils::NormalizePolyline(OutPoints);
	OutPoints = GeomUtils::GetSubPolyline(OutPoints, S0, S1);

	return OutPoints;
}


#undef LOCTEXT_NAMESPACE
