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

void FProceduralPolygon_RoadLoop::ForEachRingCustomization(TFunctionRef<void(const FRoadLaneAttributePolygonCustomizationValue&, double AbsS)> Fn) const
{
	const auto& Sections = GetRoadSpline().RoadLayout.Sections;
	for (const FRoadLaneSection& Section : Sections)
	{
		for (const auto& [Desc, Attribute] : Section.Attributes)
		{
			if (!Attribute.IsChildOf<FRoadLaneAttributePolygonCustomizationValue>())
			{
				continue;
			}
			for (const auto& Key : Attribute.Keys)
			{
				if (auto* Value = Key.GetValuePtr<FRoadLaneAttributePolygonCustomizationValue>())
				{
					// Centre-line keys are SECTION-relative (unlike the ring, which spans the whole spline).
					Fn(*Value, Section.SOffset + Key.SOffset);
				}
			}
		}
	}
}

FVector2D FProceduralPolygon_RoadLoop::SampleRingInward(double S, double InwardDistance) const
{
	const auto& Spline = GetRoadSpline();
	// The ring is NOT at R = 0: GetRoadPosition(_, ZeroLaneIndex, _) yields EvalLaneROffset(0) == 0 PLUS the
	// layout's ROffset curve. Anchor the inward offset on that same R or the contour drifts off the boundary
	// wherever ROffset has keys.
	const double RingR = Spline.EvalROffset(S);
	return FVector2D(Spline.GetRoadPosition(S, RingR + InwardSignR * InwardDistance, ESplineCoordinateSpace::World).Location);
}

FProceduralPolygon_RoadLoop::FProceduralPolygon_RoadLoop(const FRoadTriangulationData& Owner, FRoadArrangementBuilder& Builder, int SplineIndex, double MaxSquareDistanceFromSpline, double MinSegmentLength)
	:FProceduralPolygon_RoadBase(Owner, SplineIndex)
{
	ResultInfo = { EGeometryResultType::InProgress };

	auto RoadPositionFunc = [this](double SOffset, ESplineCoordinateSpace::Type CoordinateSpace)
	{
		return GetRoadSpline().GetRoadPosition(0, MetaRoad::ZeroLaneIndex, 0.0, SOffset, CoordinateSpace);
	};

	RingLength = GetRoadSpline().SplineCurves.GetSplineLength();

	TArray<FRoadPosition> RoadPoints;
	if (!GetRoadSpline().ConvertSplineToPolyline(RoadPositionFunc, ESplineCoordinateSpace::World, MaxSquareDistanceFromSpline, MinSegmentLength, 0.0, RingLength, {}, true, RoadPoints))
	{
		ResultInfo.SetFailed(FText::Format(LOCTEXT("FProceduralPolygon_RoadLoop_ConvertSplineToPolyline", "FProceduralPolygon_RoadLoop: {0}: Can't ConvertSplineToPolyline"), GetDescription()));
		return;
	}

	// The cut's profile breakpoints, INSERTED rather than handed to the sampler as segment boundaries: without a
	// vertex at each one the ramp has no topology to bend over, but a boundary would also make the sampler
	// subdivide every interval between them and double the ring's density for the same MeshDensity. The identical
	// list goes into lane +-1's copy of this same reference line -- see GatherCentreLineRingOffsets.
	{
		TArray<TArray<double>> RingCuts;
		GatherCentreLineRingOffsets(GetRoadSpline(), RingLength, RingCuts);
		InsertCentreLineRingCuts(GetRoadSpline(), 0, 0.0, RingLength, RingCuts, RoadPoints);
	}

	TArray<FVector2D> Points2D;
	Points2D.Reserve(RoadPoints.Num());
	for (auto& It : RoadPoints)
	{
		Points2D.Add(FVector2D{ It.Location });
	}
	GeomUtils::RemovedPolylineSelfIntersection(Points2D);

	// Which R direction points into the island — from the ONE shared helper, which decides it by probing the ring
	// rather than by reasoning about winding. Shared deliberately: the viewport preview of a cut resolves the same
	// question through the same call, and two independent derivations of one sign is how a cut ends up drawn into
	// the island and carved out of it (or the reverse).
	InwardSignR = MetaRoad::GetLoopInwardSignR(GetRoadSpline().GetOriginSpline());

	int GID = SelectSurfaceGID(GetRoadZone());

	// KNOWN EXCEPTION, named on the builder rather than collapsed: the loop below runs i < Num-1 with no wrap
	// (i.e. it assumes the last point duplicates the first), while the winding computation twenty lines above
	// runs (i + 1) % Num (i.e. it assumes the opposite). Both cannot be right, and it also feeds no sample
	// digest -- so collapsing it into InsertPolyline would move the fingerprint's `samples` column on every road
	// with a looped zone, i.e. break the instrument that would check the collapse. See the header.
	LineInfo = Builder.InsertRingAsPolyline(Points2D, GID);

	if (!LineInfo.IsValid())
	{
		ResultInfo.SetFailed(FText::Format(LOCTEXT("FProceduralPolygon_RoadLoop_OutsideLineFailed", "FProceduralPolygon_RoadLoop: {0}: polygon failed "), GetDescription()));
		return;
	}

	InsertRingCutContours(Builder, Points2D);
	RegisterCurbCutSites(Builder);

	ResultInfo.SetSuccess();
}

void FProceduralPolygon_RoadLoop::RegisterCurbCutSites(FRoadArrangementBuilder& Builder) const
{
	ForEachRingCustomization([&](const FRoadLaneAttributePolygonCustomizationValue& Value, double AbsS)
	{
		FRoadCurbCut Cut;
		if (!Value.GetRingCurbCut(Cut) || Cut.Depth <= UE_DOUBLE_SMALL_NUMBER)
		{
			return;
		}

		FRoadCurbCutSite Site;
		Site.ArcOffset = AbsS;
		Site.RingLength = RingLength;
		Site.Cut = Cut;

		// This ring IS the spline reference line, so the site's arc coordinate is simply spline S and the chain is
		// the line sampled across the cut's window. SampleRingInward wraps S itself, so a cut sitting on the seam
		// needs no special case here, while the arcs stay unwrapped and monotonic — which is what ProjectOnChain
		// needs and what lets the cut measure along the shortest arc.
		constexpr int32 NumSteps = 32;
		const double Half = Cut.GetSpan() * 0.5;
		Site.Chain.Reserve(NumSteps + 1);
		Site.Arcs.Reserve(NumSteps + 1);
		for (int32 i = 0; i <= NumSteps; ++i)
		{
			const double S = AbsS - Half + (2.0 * Half) * i / NumSteps;
			Site.Chain.Add(SampleRingInward(S, 0.0));
			Site.Arcs.Add(S);
		}

		Builder.AddCurbCutSite(MoveTemp(Site));
	});
}

void FProceduralPolygon_RoadLoop::InsertRingCutContours(FRoadArrangementBuilder& Builder, const TArray<FVector2D>& RingPoints2D)
{
	// The ring counterpart of the lane hook's OnPolygonCreated: carve the cut's inner chain + rungs so the
	// ramp has triangles to bend over. Inserted HERE, in the ctor, because Vertices3d is sized from
	// Graph.MaxVertexID() once every insert is done (RoadBaseOp) — a later insert would break that 1:1 contract.
	const FPolygon2d RingPoly(RingPoints2D);

	// A contour point outside the ring would end up owned by NO polygon and hard-fail the build at the height
	// pass ("Mesh is broken"), which is exactly what happens once Depth exceeds the local inner curvature
	// radius on a tight island. Drop such a contour instead of poisoning the whole mesh.
	auto ToWorld = [this](const FRoadRingCutPoint& Pt) { return SampleRingInward(Pt.S, Pt.InwardDistance); };
	auto IsInside = [&RingPoly](const FVector2D& P) { return RingPoly.Contains(FVector2d(P.X, P.Y)); };

	ForEachRingCustomization([&](const FRoadLaneAttributePolygonCustomizationValue& Value, double AbsS)
	{
		FRoadRingCutContour Contour;
		Value.BuildRingCutContour(AbsS, RingLength, Contour);
		if (Contour.IsEmpty())
		{
			return;
		}

		TArray<FVector2D> Chain;
		Chain.Reserve(Contour.InnerChain.Num());
		for (const FRoadRingCutPoint& Pt : Contour.InnerChain)
		{
			const FVector2D P = ToWorld(Pt);
			if (!IsInside(P))
			{
				return; // whole contour rejected: a partial chain leaves a dangling vertex outside the fill
			}
			Chain.Add(P);
		}

		// A rung's OUTER end lies on the ring, which is a SEAM — so it comes from splitting the edge already
		// there, never from an independently sampled point. ToWorld evaluates the true spline curve at that S,
		// while the inserted ring is a CHORD approximation of it, so the two do not coincide: inserting the
		// sample gives the ring a vertex a few millimetres off its own polyline AND splits it where the rung
		// crosses. The curb, which sweeps the ring's recovered chain, then carries cross-sections the surface
		// boundary has no vertices for -- one strand denser than the edge it is supposed to follow.
		constexpr double SnapRadius = 15.0;
		TArray<TPair<FVector2D, FVector2D>> Rungs;
		Rungs.Reserve(Contour.Rungs.Num() / 2);
		for (int i = 0; i + 1 < Contour.Rungs.Num(); i += 2)
		{
			FVector2D Outer;
			if (!Builder.SplitConstraintNear(ToWorld(Contour.Rungs[i]), SnapRadius, Outer))
			{
				continue;
			}
			const FVector2D Inner = ToWorld(Contour.Rungs[i + 1]);
			if (!IsInside(Inner))
			{
				return;
			}
			Rungs.Emplace(Outer, Inner);
		}

		// PID = -1 is load-bearing, not laziness: FindPolyline recovers the ring by Dijkstra over PID-tagged
		// edges, so tagging the contour with the ring's PID would let the recovered boundary short-cut straight
		// across the cut window.
		for (int i = 0; i + 1 < Chain.Num(); ++i)
		{
			Builder.AddConstraintEdge(Chain[i], Chain[i + 1]);
		}
		for (const auto& [Outer, Inner] : Rungs)
		{
			Builder.AddConstraintEdge(Outer, Inner);
		}
	});
}

bool FProceduralPolygon_RoadLoop::OnCompleteArrangement(FRoadCompletionSink& Sink)
{
	if (ResultInfo.HasFailed())
	{
		return false;
	}

	if (!FindPolyline(Owner.GetGraph(), LineInfo, LineVertices))
	{
		ResultInfo.SetFailed(FText::Format(LOCTEXT("FProceduralPolygon_RoadLoop_InsideLineNotFound", "FProceduralPolygon_RoadLoop: {0}: line not found after arrangement"), GetDescription()));
		return false;
	}

	BuildClosedRingBoundary(Sink.Vertices);

	return true;
}

void FProceduralPolygon_RoadLoop::FillVertexInfo(FRoadVertexInfo& VertexInfo, int VID, FVector2d V2d) const
{
	VertexInfo.Pos = Owner.Inputs.Splines[GetSplineIndex()]->UpRayIntersection(V2d);

	const FRoadZoneSidewalk* LaneSidewalk = GetRoadZone().GetPtr<FRoadZoneSidewalk>();
	if (!LaneSidewalk)
	{
		return;
	}

	VertexInfo.HeightOffset = LaneSidewalk->DefaultHeight;

	const auto& Spline = GetRoadSpline();
	const double S = VertexInfo.Pos.SOffset;

	// ---- Sidewalk height: the centre-line key of the section this vertex falls in ----------------------------
	// Keys are section-relative, so each section evaluates its own attribute over its own S window; the ring, by
	// contrast, spans the whole spline.
	{
		const FRoadLaneAttributeSidewalkHeightValue DefHeightValue(VertexInfo.HeightOffset);
		const auto& Sections = Spline.RoadLayout.Sections;
		for (int i = 0; i < Sections.Num(); ++i)
		{
			const FRoadLaneSection& Section = Sections[i];
			const bool bIsLast = (i == Sections.Num() - 1);
			if (S < Section.SOffset || (!bIsLast && S >= Section.SOffsetEnd_Cached))
			{
				continue;
			}
			for (const auto& [Desc, Attribute] : Section.Attributes)
			{
				if (Attribute.IsChildOf<FRoadLaneAttributeSidewalkHeightValue>())
				{
					VertexInfo.HeightOffset = Attribute.Evaluate(S - Section.SOffset, DefHeightValue).Height;
				}
			}
			break;
		}
	}

	// Curb cuts are NOT applied here — they are registered as scope-wide sites (RegisterCurbCutSites) and applied
	// by BuildStages::ApplyCurbCuts to every vertex in reach. Doing it from this polygon reached only the vertices
	// it owns, which is where the ramp used to stop dead at the seam with an abutting sidewalk lane.
}

const TInstancedStruct<FRoadZone>& FProceduralPolygon_RoadLoop::GetRoadZone() const
{
	return GetRoadSpline().RoadLayout.LoopedRoadZone;
}

ERoadSurfaceMode FProceduralPolygon_RoadLoop::GetSurfaceMode() const
{
	// OVERLAY IS CLAMPED TO INLAY HERE, and this is a real gap rather than an oversight.
	//
	// An Overlay surface is stamped by FOverlaysOp, which reads its ring out of FRoadTriangulationData::
	// SurfacePolygons -- and a looped zone has no entry there. Its ring is sampled from the SPLINE, inside
	// this polygon's own constructor, so there is nothing for the stamp to be handed without first teaching
	// the loop host to publish one. Clamping keeps the honest half of the request (a looped marking still
	// stays out of the height solve) instead of silently building a surface the author said was paint.
	//
	// BuildStages::AddLoopPolygons warns once per build when it sees one, because a mode that quietly means
	// something else is exactly the kind of silence this pipeline is bad at.
	const ERoadSurfaceMode Authored = GetRoadSpline().RoadLayout.LoopedSurfaceMode;
	return (Authored == ERoadSurfaceMode::Overlay) ? ERoadSurfaceMode::Inlay : Authored;
}

FText FProceduralPolygon_RoadLoop::GetDescription() const
{
	return LOCTEXT("FProceduralPolygon_RoadLoop_GetDescription", "LoopPoly");
}


bool FProceduralPolygon_RoadLoop::SetUVLayers(FDynamicMesh3& Mesh, int TID) const
{
	return SetPlanarDensityUVLayers(Mesh, TID, GetRoadSpline().RoadLayout.LoopedTexture);
}

#undef LOCTEXT_NAMESPACE
