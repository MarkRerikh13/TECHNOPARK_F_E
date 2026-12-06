/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "RoadSizingField.h"

#include "RoadDensityParams.h"
#include "MetaRoadMeshBuild/Ops/RoadRegionUtils.h" // the shared "what counts as an edge of the asphalt" rule
#include "MetaRoadMeshBuild/ProceduralPolygon.h"   // GUIFlags::CenterLine
#include "MetaRoadMeshBuild/RoadTriangulationData.h"
#include "MetaRoadMeshBuild/Utils/OpUtils.h"

#include "HAL/IConsoleManager.h"

using namespace MetaRoad;
using namespace UE::Geometry;

static TAutoConsoleVariable<int32> CVarRefineGrading(
	TEXT("meta.road.RefineGrading"),
	-1,
	TEXT("Surface density grading: -1 follows the settings (the shipping value), 0 forces a uniform field.\n")
	TEXT("Forcing it off is how the A/B is done in ONE build -- rebuild the same road either way, in a fresh\n")
	TEXT("editor with that road built first, and compare the density line against the 'triangle shape' line.\n")
	TEXT("Grading trades the flat 30-degree angle floor for a slope-dependent one, so the sliver counts are\n")
	TEXT("the numbers that decide whether a setting is too aggressive. Resets on editor restart."),
	ECVF_Default);

void FRoadSizingField::SetUniform(double InH)
{
	Index = FRoadSegmentIndex();
	Fine = InH;
	Coarse = InH;
	RampSlope = 0.0;
	Saturate = 0.0;
}

void FRoadSizingField::Build(const FDynamicGraph2d& Graph, const TArray<TArray<FIndex2i>>& Contours,
                             double InFineH, double InCoarseH, double InSlope)
{
	SetUniform(InCoarseH);

	if (InSlope <= 0.0 || InFineH <= 0.0 || InFineH >= InCoarseH)
	{
		return; // nothing to grade -- stay uniform, which is a state and not a failure
	}

	// Flatten first: the index wants one contiguous run, and the count has to be known before Build so the
	// endpoint callback can be a pure lookup rather than a stateful walk over nested arrays.
	TArray<FIndex2i> Segments;
	int32 Total = 0;
	for (const TArray<FIndex2i>& Contour : Contours)
	{
		Total += Contour.Num();
	}
	if (Total == 0)
	{
		return; // no contour to measure from; uniform is the honest answer
	}
	Segments.Reserve(Total);
	for (const TArray<FIndex2i>& Contour : Contours)
	{
		Segments.Append(Contour);
	}

	Fine = InFineH;
	Coarse = InCoarseH;
	RampSlope = InSlope;
	Saturate = (Coarse - Fine) / RampSlope;

	// CELL SIZE IS PICKED FOR THE QUERY, NOT FOR THE DATA, and that is the whole performance story here.
	//
	// Every seeded node pays one FindNearest, and FindNearest escalates its radius until the disc it needs is
	// fully covered by the cells it has looked at -- so a cell at the FINE size would make a saturating query
	// sweep (Reach/Fine)^2 buckets, which at a realistic 60 cm / 300 cm / 0.25 is 16x16 per node over thousands
	// of nodes. A quarter of the reach keeps the sweep near 5x5 while still holding only a handful of contour
	// segments per bucket, since a conditioned contour segment is at most CoarseH long.
	const double CellSize = FMath::Max(Fine, Saturate * 0.25);

	Index.Build(Segments.Num(), [&Graph, &Segments](int32 Slot, FVector2d& A, FVector2d& B)
	{
		A = Graph.GetVertex(Segments[Slot].A);
		B = Graph.GetVertex(Segments[Slot].B);
	}, CellSize);
}

double FRoadSizingField::At(const FVector2d& P) const
{
	if (!IsGraded())
	{
		return Coarse;
	}

	// MaxRadius is exactly the saturation distance: past it the answer is CoarseH by construction, so a miss is
	// not a failure to be worked around, it IS the coarse case. That is what bounds the cost of a query in the
	// middle of a wide carriageway, where the contour is far away and an unbounded nearest-search would
	// escalate across the whole scope.
	double Distance = 0.0;
	const int32 Nearest = Index.FindNearest(P, FMath::Min(Fine, Saturate), Saturate,
		[](int32) { return true; }, &Distance);

	if (Nearest == INDEX_NONE)
	{
		return Coarse;
	}
	return FMath::Clamp(Fine + RampSlope * Distance, Fine, Coarse);
}

int32 FRoadSizingField::NumLevels() const
{
	if (!IsGraded())
	{
		return 1;
	}
	// Stops with LevelSize(N-1) <= Fine, which is what makes the bands below cover the whole achievable range.
	int32 N = 1;
	while (N < MaxLevels && (Coarse / double(int64(1) << (N - 1))) > Fine)
	{
		++N;
	}
	return N;
}

double FRoadSizingField::LevelSize(int32 Level) const
{
	return Coarse / double(int64(1) << FMath::Clamp(Level, 0, MaxLevels - 1));
}

int32 FRoadSizingField::LevelAt(const FVector2d& P) const
{
	const double H = At(P);
	const int32 N = NumLevels();
	for (int32 Level = 0; Level < N; ++Level)
	{
		const double Size = LevelSize(Level);
		if (H >= Size && H < Size * 2.0)
		{
			return Level;
		}
	}
	// Unreachable while the bands partition the range -- but a size that fell through must land somewhere, and
	// the finest level is the safe end: too many points is a cost, too few is a hole in the mesh.
	return N - 1;
}

MetaRoad::SizingField::FSetup MetaRoad::SizingField::MakeSetup(const FRoadDensityParams& Density, double CoarseH)
{
	const double UnitScale = (Density.UserTargetEdgeLength > 0.0) ? (CoarseH / Density.UserTargetEdgeLength) : 1.0;
	return FSetup{ Density.EdgeH * UnitScale, CoarseH, Density.GradingSlope * UnitScale };
}

void MetaRoad::SizingField::BuildForScope(FRoadSizingField& Out, const FRoadTriangulationData& Data,
                                          const FRoadDensityParams& Density, double CoarseH)
{
	if (!Density.IsGraded() || CVarRefineGrading.GetValueOnAnyThread() == 0)
	{
		Out.SetUniform(CoarseH);
		return;
	}

	const FDynamicGraph2d& Graph = Data.GetGraph();

	// WHICH EDGES ATTRACT DENSITY: the boundary of the DRIVING region, not the outline of the pavement.
	//
	// Those two are the same road only when there is no sidewalk, which is why using the outline looked right
	// for a while. Put a sidewalk on and they part company: the outline runs along the OUTER edge of the
	// sidewalk, the gutter runs along the kerb between sidewalk and carriageway, and density lands on the
	// sidewalk while the surface that actually bends stays coarse. The whole feature exists to resolve the
	// cross-section, so it has to follow the cross-section's own edge.
	//
	// The kerb is an INTERIOR edge, so a contour walk cannot find it. Every graph edge is examined instead.
	//
	// The test is on the zone GIDs, which each lane stamps on its whole contour at insertion
	// (FProceduralPolygon_RoadLane::BuildLaneContour) and which the arrangement OR-combines on shared edges:
	//
	//   driving | sidewalk  -> the KERB. Both bits present means both polygons use this edge.
	//   driving             -> either the outer edge of the carriageway, or a lane-to-lane seam INSIDE it.
	//   sidewalk            -> the outer edge of the sidewalk. Real pavement edge, but nothing bends there.
	//
	// So: carries DrivingSurface, AND (carries a sidewalk bit OR lies on the outer contour). The outer-contour
	// term is what keeps a plain road without sidewalks working, and dropping it would make an interior
	// lane-to-lane seam attract density -- the "merged region" mistake the edge profile documents at length.
	//
	// This is a BITMASK test, which the boundary rule elsewhere forbids -- and the difference is worth naming.
	// That rule forbids reading a bit as "this edge belongs ONLY to this zone", which OR-combining makes false.
	// Here every term is a presence test: "at least one driving polygon uses this edge" is exactly what the bit
	// means, and combining two presence tests to identify a SEAM is sound for the same reason.
	//
	// GIDs are stamped at insertion, so this answers identically before and after CompleteArrangement -- unlike
	// the cap chains, which forced the PID detour below.
	// const, not constexpr: the GUIFlags values are plain `static uint8`, not constant expressions.
	const int32 SidewalkBits = GUIFlags::SidewalksSoft | GUIFlags::SidewalksHard;

	TArray<TArray<FIndex2i>> Contours;
	OpUtils::FindBoundaries(Graph, {}, Contours, [](int GID) { return GID != GUIFlags::CenterLine; });

	TSet<uint64> OnOuterContour;
	for (const TArray<FIndex2i>& Contour : Contours)
	{
		for (const FIndex2i& Edge : Contour)
		{
			OnOuterContour.Add(RegionUtils::MakeEdgeKey(Edge.A, Edge.B));
		}
	}

	// DROP THE END CAPS. They carry their lane's GID like the rest of its contour, so without this a driving
	// lane's cap would read as a perfectly good edge -- but the road continues past a spline end and nothing
	// bends there, and refining it lays a fine band clean across the width of the road for nothing.
	//
	// BY POLYLINE ID, not by vertex pair. The VID-chain form (RegionUtils::GatherCapEdges, which the edge
	// profile uses) needs the chains recovered in CompleteArrangement, but the boundary conditioner runs BEFORE
	// that and builds a field of its own. Given the VID form it would get an empty cap map, treat the caps as
	// real edges, and condition every constrained line near a spline end at the FINE size -- including the
	// reference line down the middle of the road, where the seed then places nothing to match. That is a
	// visible band of extra vertices along the centre line towards each end, and it shipped for one build.
	const TSet<int32> ExemptCapPIDs = RegionUtils::GatherExemptCapPIDs(Data, Density.bLaneCutsAreEdges);

	TArray<FIndex2i> Attractors;
	for (int32 EID : Graph.EdgeIndices())
	{
		const int32 GID = Graph.GetEdgeGroup(EID);
		if ((GID & GUIFlags::DrivingSurface) == 0)
		{
			continue;
		}

		const FIndex2i EV = Graph.GetEdgeV(EID);
		const bool bKerb = (GID & SidewalkBits) != 0;
		if (!bKerb && !OnOuterContour.Contains(RegionUtils::MakeEdgeKey(EV.A, EV.B)))
		{
			continue; // a lane-to-lane seam inside the carriageway
		}
		if (RegionUtils::IsExemptCapEdge(Data, ExemptCapPIDs, EV.A, EV.B))
		{
			continue;
		}
		Attractors.Add(EV);
	}

	// Every term in this stage's own unit -- see MakeSetup for why scaling only the coarse end is a defect with
	// three silent faces.
	const FSetup Setup = MakeSetup(Density, CoarseH);

	// A scope with no driving surface at all -- a standalone fill, a sidewalk-only actor -- has nothing to
	// measure from; Build falls back to uniform on an empty set, which is the honest answer.
	Out.Build(Graph, { Attractors }, Setup.FineH, Setup.CoarseH, Setup.Slope);
}
