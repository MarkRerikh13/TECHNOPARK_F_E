/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "RoadBuildStages.h"
#include "MetaRoadMeshBuild/Utils/OpUtils.h"
#include "MetaRoadMeshBuild/RoadBuildCancel.h"

#include "MetaRoadModule.h"
#include "Async/ParallelFor.h"
#include "SegmentTypes.h"
#include "RoadEdgeProfileBuilder.h"
#include "MetaRoadMeshBuild/Ops/RoadRegionUtils.h" // RegionUtils::FSurfaceIdentity -- the one "same surface?" rule
#include "MetaRoadMeshBuild/RoadArrangementBuilder.h"
#include "MetaRoadMeshBuild/Refine/RoadDensityParams.h"
#include "MetaRoadMeshBuild/Refine/RoadSizingField.h"
#include "MetaRoadMeshBuild/Refine/RoadSurfaceDensify.h"
#include "MetaRoadMeshBuild/RoadSplineEditorComponent.h"
#include "DynamicMesh/MeshNormals.h"
#include "SmoothingOps/CotanSmoothingOp.h"
#include "WeightMapTypes.h" // FIndexedWeightMap1f -- how the seam limit reaches a single vertex
#include "MetaRoadMeshBuild/RoadJointWalk.h" // SeamStationTolerance -- which row a shared frame lands on

#define LOCTEXT_NAMESPACE "RoadBaseOperator"

using namespace MetaRoad;
using namespace UE::Geometry;

namespace
{

FGeometryWarning ErrorToWarning(const FGeometryError& Error)
{
	FGeometryWarning Ret;
	Ret.WarningCode = Error.ErrorCode;
	Ret.Message = Error.Message;
	Ret.Timestamp = Error.Timestamp;
	Ret.CustomData = Error.CustomData;
	return Ret;
}

TArray<FGeometryWarning> ErrorToWarning(const TArray<FGeometryError>& Errors)
{
	TArray<FGeometryWarning> Ret;
	Ret.Reserve(Errors.Num());
	for (auto& It : Errors)
	{
		Ret.Add(ErrorToWarning(It));
	}
	return Ret;
}

/** A polygon that failed to build still has warnings/errors worth surfacing; drain them into the result. */
void DrainPolygonDiagnostics(FRoadTriangulationData& Data, const FProceduralPolygon& Poly)
{
	Data.ResultInfo.Warnings.Append(Poly.GetResult().Warnings);
	Data.ResultInfo.Warnings.Append(ErrorToWarning(Poly.GetResult().Errors));
}

bool MakeDelaunay2(const MetaRoad::FDynamicGraph2d& Graph, FDelaunay2& Delaunay, TArray<int32>* SkippedEdges)
{
	// A flat array of the vertices, copied out of the graph
	TArray<FVector2d> InputVertices;

	check(Graph.MaxVertexID() == Graph.VertexCount());

	for (int i = 0; i < Graph.MaxVertexID(); i++)
	{
		FVector2d Vertex = FVector2d(Graph.GetVertex(i));
		InputVertices.Add(Vertex);
	}

	Delaunay.bAutomaticallyFixEdgesToDuplicateVertices = false; // Arrangement will remove duplicates already

	if (!Delaunay.Triangulate(InputVertices))
	{
		return false;
	}

	Delaunay.bValidateEdges = false;
	Delaunay.bKeepFastEdgeAdjacencyData = true;

	TArray<FIndex2i> AllEdges;

	for (int EdgeIdx : Graph.EdgeIndices())
	{
		auto& Edge = Graph.GetEdgeRef(EdgeIdx);
		AllEdges.Emplace(Edge.A, Edge.B);
	}

	Delaunay.ConstrainEdges(InputVertices, AllEdges);

	// Verify all edges after all constraints are in -- to ensure that inserted edges were also not removed by
	// subsequent edge insertion
	for (int EdgeIdx : Graph.EdgeIndices())
	{
		auto& Edge = Graph.GetEdgeRef(EdgeIdx);
		if (!Delaunay.HasEdge(FIndex2i(Edge.A, Edge.B), false))
		{
			if (SkippedEdges)
			{
				SkippedEdges->Add(EdgeIdx);
			}
		}
	}

	return true;
}

/**
 * The shape of the mesh, as three numbers.
 *
 * Sliver count is exactly the quantity the two density modes trade against alignment, and it is the one thing
 * a screenshot cannot settle: an A/B between Refined and Aligned on the same road is otherwise a matter of
 * opinion. Measured in 2D on the graph vertices, which is where the triangulation actually happens -- heights
 * are resolved later and cannot change an angle here.
 *
 * The refiner claims no angle below 30 degrees except where the INPUT forces one, so a non-zero count is not
 * automatically a bug: two roads crossing at a shallow angle legitimately produce them. A count that JUMPS
 * between two builds of the same road is.
 */
void LogMinAngleHistogram(const FRoadTriangulationData& Data)
{
	const FDynamicGraph2d& Graph = Data.GetGraph();

	int32 Below5 = 0, Below15 = 0;
	double Worst = 180.0;

	for (const FIndex3i& T : Data.Triangles)
	{
		const FVector2d P[3] = { Graph.GetVertex(T.A), Graph.GetVertex(T.B), Graph.GetVertex(T.C) };
		double Side[3] = { (P[1] - P[2]).Length(), (P[2] - P[0]).Length(), (P[0] - P[1]).Length() };
		if (Side[0] > Side[1]) { Swap(Side[0], Side[1]); }
		if (Side[1] > Side[2]) { Swap(Side[1], Side[2]); }
		if (Side[0] > Side[1]) { Swap(Side[0], Side[1]); }

		// Smallest angle sits opposite the shortest side. Degenerate triangles count as 0 rather than NaN.
		const double Denom = 2.0 * Side[1] * Side[2];
		const double MinAngleDeg = (Denom > UE_DOUBLE_SMALL_NUMBER)
			? FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(
				(Side[1] * Side[1] + Side[2] * Side[2] - Side[0] * Side[0]) / Denom, -1.0, 1.0)))
			: 0.0;

		Worst = FMath::Min(Worst, MinAngleDeg);
		if (MinAngleDeg < 15.0) { ++Below15; }
		if (MinAngleDeg < 5.0) { ++Below5; }
	}

	UE_LOG(LogMetaRoad, Log, TEXT("MetaRoad build: triangle shape -- worst min-angle %.1f deg, %d below 15 deg, %d below 5 deg (of %d)"),
		Data.Triangles.Num() ? Worst : 0.0, Below15, Below5, Data.Triangles.Num());
}

/**
 * ALPHA0 IS A FRACTION ACROSS A LANE, so it belongs in [0, 1] -- and nothing said so until a build shipped 2.0.
 *
 * It is UV0's U and nothing else reads it, which makes every failure here look like a texturing problem and
 * sends the search into the mapping code. The one that cost this pass a whole session was `Alpha0 = 2.0` at a
 * ring's seam: the lane edges had been evaluated at the wrong branch of S, so the NEIGHBOURING lane's edges
 * were used and the fraction came out `(1500-750)/375`. One line here would have named it immediately.
 *
 * A HARD CHECK WOULD BE WRONG, which is why this is a statistic. A lane tapering to a point divides by a width
 * approaching zero, and values well outside [0, 1] there are real, known and tolerated (measured: 2.63 and
 * -1.63 on a lane 0.56 cm wide). So the band is generous, the report names the WORST and its world position,
 * and it warns only past a count that a few taper apexes cannot reach on their own.
 */
void LogLaneAlphaRange(const FRoadTriangulationData& Data)
{
	constexpr double Slack = 0.05;   // a hair outside is float noise on a boundary vertex, not a defect
	constexpr int32 WarnAbove = 8;   // a handful is taper apexes; a crowd is a rule pointing at the wrong lane

	int32 Outside = 0;
	double Worst = 0.5;              // distance-from-the-band is measured against this, so start centred
	FVector WorstAt = FVector::ZeroVector;
	int32 WorstVID = INDEX_NONE;

	for (int32 VID = 0; VID < Data.Vertices3d.Num(); ++VID)
	{
		const FArrangementVertex3d& Vertex = Data.Vertices3d[VID];
		for (const TPair<const FProceduralPolygon*, FRoadVertexInfo>& It : Vertex.Infos)
		{
			if (!It.Key || It.Key->GetType() != ERoadPolygonType::RoadLane)
			{
				continue;
			}
			const double A = It.Value.Alpha0;
			if (A < -Slack || A > 1.0 + Slack)
			{
				++Outside;
				if (FMath::Abs(A - 0.5) > FMath::Abs(Worst - 0.5))
				{
					Worst = A;
					WorstAt = Vertex.Vertex;
					WorstVID = VID;
				}
			}
		}
	}

	if (Outside == 0)
	{
		return; // the normal state of every road; saying so on each build would be noise
	}

	const FString Line = FString::Printf(
		TEXT("MetaRoad build: lane Alpha0 -- %d value(s) outside [0,1], worst %.4f at VID %d (%.0f %.0f %.0f). ")
		TEXT("A few are taper apexes, where the lane width divides to nothing; many mean a lane frame is being ")
		TEXT("measured against the wrong lane."),
		Outside, Worst, WorstVID, WorstAt.X, WorstAt.Y, WorstAt.Z);

	if (Outside > WarnAbove)
	{
		UE_LOG(LogMetaRoad, Warning, TEXT("%s"), *Line);
	}
	else
	{
		UE_LOG(LogMetaRoad, Log, TEXT("%s"), *Line);
	}
}

/**
 * A ROAD SURFACE HAS NO CLIFFS IN IT -- and nothing in this build said so, which is why one cost a long hunt.
 *
 * The companion to the histogram above and deliberately NOT the same measurement: that one is 2D, on the graph,
 * before heights exist, so it answers "is this triangle a needle in PLAN". A face can be perfectly shaped in
 * plan and stand vertically once its three heights are resolved -- two rows of vertices at the same place and
 * different Z, bridged into a wall.
 *
 * Such a wall is close to invisible in every view a user has. From above it is a thin band, and because the
 * surface is seen almost edge-on the texture on it is foreshortened into stripes -- which reads as a UV smear
 * and sends everyone to the mapping code. It is not a mapping fault: the UVs on those triangles are exactly
 * right, and every UV diagnostic correctly stays silent. Worse, the one that measures how fast V advances per
 * centimetre is structurally BLIND here, since a wall makes V advance too SLOWLY (delta-V near zero over a long
 * 3D edge), not too fast.
 *
 * So the honest test is the geometry itself. |N.z|/|N| is cos(tilt) whichever way the triangle is wound, which
 * matters because this pipeline does not guarantee winding (the same reason FRoadProjector forces its face
 * normal up).
 *
 * 60 degrees is chosen to be unreachable by anything real -- a steep ramp is 20-30 -- so a non-zero count is a
 * defect rather than a threshold to tune, and it warrants a WARNING rather than a stat line.
 */
void LogSurfaceTilt(const FRoadTriangulationData& Data)
{
	constexpr double SteepDeg = 60.0;

	int32 Steep = 0;
	double WorstTiltDeg = 0.0;
	FVector WorstAt = FVector::ZeroVector;

	for (const FIndex3i& T : Data.Triangles)
	{
		if (!Data.Vertices3d.IsValidIndex(T.A) || !Data.Vertices3d.IsValidIndex(T.B) || !Data.Vertices3d.IsValidIndex(T.C))
		{
			continue;
		}
		const FVector& A = Data.Vertices3d[T.A].Vertex;
		const FVector& B = Data.Vertices3d[T.B].Vertex;
		const FVector& C = Data.Vertices3d[T.C].Vertex;

		const FVector N = FVector::CrossProduct(B - A, C - A);
		const double Len = N.Length();
		if (Len <= UE_DOUBLE_SMALL_NUMBER)
		{
			continue; // degenerate in 3D: there is no normal to have an opinion about
		}

		const double TiltDeg = FMath::RadiansToDegrees(
			FMath::Acos(FMath::Clamp(FMath::Abs(N.Z) / Len, 0.0, 1.0)));

		if (TiltDeg > WorstTiltDeg)
		{
			WorstTiltDeg = TiltDeg;
			WorstAt = (A + B + C) / 3.0;
		}
		if (TiltDeg > SteepDeg)
		{
			++Steep;
		}
	}

	// The WORLD POSITION is the half that makes this actionable: "there is a wall somewhere" is a puzzle,
	// "there is a wall at these coordinates" is a place to put the camera.
	//
	// Two spellings rather than a computed verbosity, because UE_LOG needs that as a compile-time constant.
	const FString Line = FString::Printf(
		TEXT("MetaRoad build: surface tilt -- worst face %.1f deg from horizontal at %.0f %.0f %.0f, ")
		TEXT("%d face(s) steeper than %.0f deg (of %d)"),
		WorstTiltDeg, WorstAt.X, WorstAt.Y, WorstAt.Z, Steep, SteepDeg, Data.Triangles.Num());

	if (Steep > 0)
	{
		UE_LOG(LogMetaRoad, Warning, TEXT("%s"), *Line);
	}
	else
	{
		UE_LOG(LogMetaRoad, Log, TEXT("%s"), *Line);
	}
}

/**
 * The one height a vertex gets, out of the several its polygons give it.
 *
 * `max` alone (or `min`) is TWO rules wearing one hat: a priority rule -- the upper road wins where two roads
 * genuinely occupy the same ground -- and, by accident, a geometry rule, because the maximum of two surfaces
 * IS a ridge. The second one manufactures a crease that the passes after it then spend themselves removing.
 *
 * Measured on a real junction before this existed: 526 vertices shared by two splines, `max` sitting an
 * AVERAGE of 29.2 cm above the mean of the surfaces meeting there (worst 227.9 cm), with the smoothing that
 * followed moving heights by up to 2.6 m. On simple fixtures -- roads exactly co-planar, or deliberately one
 * above the other -- the same measurement reads 0.0 cm, which is why this was nearly dismissed.
 *
 * So the two rules are separated, WITHOUT a classification step. Each contributor is weighted by how far it
 * sits from the extreme, `w = exp(-(delta/BlendHeight)^2)`:
 *   - contributors that agree to within the blend height are averaged -- they are trying to be one surface,
 *     and the mean is what one surface means;
 *   - a contributor far below (a road under a bridge) gets a weight of essentially zero, so the extreme wins
 *     outright and the priority rule is intact;
 *   - a ramp leaving the ground is handled along its whole length by the same expression, with no threshold
 *     anywhere: it blends where it is still flush and stops blending as it climbs away.
 *
 * `BlendHeight = 0` reproduces plain `max` exactly, which is the escape hatch and the definition of the
 * limit -- not a mode, and not the default.
 */
double ResolveOverlappingHeights(TConstArrayView<double> Heights, bool bMax, double BlendHeightCm)
{
	if (Heights.IsEmpty())
	{
		return 0.0;
	}

	double Extreme = Heights[0];
	for (double Height : Heights)
	{
		Extreme = bMax ? FMath::Max(Extreme, Height) : FMath::Min(Extreme, Height);
	}

	if (Heights.Num() == 1 || BlendHeightCm <= 0.0)
	{
		return Extreme;
	}

	// The extreme itself always weighs 1, so the sum can never be zero and the result can never leave the
	// range of the inputs -- this is a convex combination, and a height pass must not invent a height.
	double SumWeight = 0.0;
	double SumWeighted = 0.0;
	for (double Height : Heights)
	{
		const double Delta = FMath::Abs(Height - Extreme) / BlendHeightCm;
		const double Weight = FMath::Exp(-Delta * Delta);
		SumWeight += Weight;
		SumWeighted += Weight * Height;
	}

	return SumWeighted / SumWeight;
}

} // namespace

namespace MetaRoad::BuildStages
{

bool Initialize(FRoadTriangulationData& Data, FProgressCancel* Progress)
{
	Data.Bounds = {};
	for (auto& Spline : Data.Inputs.Splines)
	{
		auto Bound = Spline->CalcBounds(FTransform::Identity);
		Data.Bounds.Contain(-Bound.BoxExtent);
		Data.Bounds.Contain(Bound.BoxExtent);
	}
	// The gathered fills become the build's working list. Lane constructors append their PRO-derived polygons to
	// it during AddLanePolygons, i.e. after this and before AddSimplePolygons consumes it -- so the order stays
	// exactly what it was when both lived in Inputs: gathered, then derived in lane order.
	Data.SurfacePolygons = Data.Inputs.SimplePolygons;

	// The arrangement itself is created by FRoadArrangementBuilder, whose lifetime IS the open phase.
	// Data.Bounds above is its bounds hint, which is why that has to be final by the end of this stage.

	ROADBUILD_BAIL_IF_CANCELLED();

	// The flattened 2D copy every polygon ctor samples through UpRayIntersection.
	for (auto& Spline : Data.Inputs.Splines)
	{
		Spline->UpdateSplinesCurves2d();
	}

	return true;
}

bool AddLanePolygons(FRoadTriangulationData& Data, FRoadArrangementBuilder& Builder, const FRoadBuildSettings& Settings, FProgressCancel* Progress)
{
	for (int SplineIndex = 0; SplineIndex < Data.Inputs.Splines.Num(); ++SplineIndex)
	{
		auto& Spline = *Data.Inputs.Splines[SplineIndex];
		if (Spline.bSkipProceduralGeneration)
		{
			continue;
		}

		for (int SectionIndex = 0; SectionIndex < Spline.RoadLayout.Sections.Num(); ++SectionIndex)
		{
			auto& Section = Spline.RoadLayout.Sections[SectionIndex];
			for (int LaneIndex = -Section.Left.Num(); LaneIndex <= Section.Right.Num(); ++LaneIndex)
			{
				if (LaneIndex != MetaRoad::ZeroLaneIndex && Section.GetLaneByIndex(LaneIndex).bSkipProceduralGeneration)
				{
					continue;
				}

				auto Poly = MakeUnique<FProceduralPolygon_RoadLane>(Data, Builder, SplineIndex, SectionIndex, LaneIndex,
					Data.Params.ChordToleranceSq, Settings.SidewalkCapToleranceSq, Data.Params.MinSegmentLength);
				if (!Poly->GetResult().HasResult())
				{
					DrainPolygonDiagnostics(Data, *Poly);
					Data.ResultInfo.SetFailed(LOCTEXT("CalculateResultFail_LanePoly", "FRoadTriangulationData: Can't make the lane polygone"));
					return false;
				}
				Data.Polygons.Add(MoveTemp(Poly));
				ROADBUILD_BAIL_IF_CANCELLED();
			}
		}
	}
	return true;
}

bool AddLoopPolygons(FRoadTriangulationData& Data, FRoadArrangementBuilder& Builder, FProgressCancel* Progress)
{
	int32 NumLoopsAskingForOverlay = 0;

	for (int SplineIndex = 0; SplineIndex < Data.Inputs.Splines.Num(); ++SplineIndex)
	{
		auto& Spline = *Data.Inputs.Splines[SplineIndex];
		if (Spline.bSkipProceduralGeneration)
		{
			continue;
		}

		if (Spline.IsClosedLoop() && Spline.RoadLayout.LoopedRoadZone.IsValid())
		{
			NumLoopsAskingForOverlay +=
				(Spline.RoadLayout.LoopedSurfaceMode == ERoadSurfaceMode::Overlay) ? 1 : 0;

			auto Poly = MakeUnique<FProceduralPolygon_RoadLoop>(Data, Builder, SplineIndex,
				Data.Params.ChordToleranceSq, Data.Params.MinSegmentLength);
			if (!Poly->GetResult().HasResult())
			{
				DrainPolygonDiagnostics(Data, *Poly);
				Data.ResultInfo.SetFailed(LOCTEXT("CalculateResultFail_SimplePoly", "FRoadTriangulationData: Can't make the simple polygone"));
				return false;
			}
			Data.Polygons.Add(MoveTemp(Poly));
			ROADBUILD_BAIL_IF_CANCELLED();
		}
	}

	// A mode that quietly means something else is exactly the kind of silence this pipeline is worst at, so
	// the clamp in FProceduralPolygon_RoadLoop::GetSurfaceMode is said out loud -- once per build, not once
	// per spline. See that function for why the looped host cannot be stamped yet.
	if (NumLoopsAskingForOverlay > 0)
	{
		Data.ResultInfo.AddWarning({ 0, FText::Format(
			LOCTEXT("CalculateResultWarning_LoopedOverlayClamped",
				"{0} looped road zone(s) are set to Overlay, which the looped host does not support yet -- they "
				"are built as Inlay instead: still flush with the road and still out of the height solve, but "
				"part of the road surface rather than a separate stamped layer."),
			FText::AsNumber(NumLoopsAskingForOverlay)) });
	}

	return true;
}

bool AddSimplePolygons(FRoadTriangulationData& Data, FRoadArrangementBuilder& Builder, FProgressCancel* Progress)
{
	// AN OVERLAY NEEDS A ROAD TO LIE ON, AND IN THIS SCOPE THERE MAY NOT BE ONE.
	//
	// A generation scope is one (actor, sub-group) pair, and a feature component can legitimately sit in a
	// sub-group of its own -- Content/MetaRoad/Tests/PCG/TM_Features does exactly that, with its mark spline
	// in "Marks" while the road spline is in the default group. Such a scope has no road spline at all, so it
	// builds no surface, so a stamp has nothing to be cut out of.
	//
	// While those fills were ordinary arrangement polygons they simply made a little surface of their own
	// there. Skipping them would delete that silently -- the scope would build nothing, the snapshot commit
	// would decline, and the markings would just be gone. So they fall back to Inlay, which is what they
	// effectively were, and the fallback is announced.
	bool bScopeHasRoad = false;
	for (const auto& Spline : Data.Inputs.Splines)
	{
		if (Spline && !Spline->bSkipProceduralGeneration)
		{
			bScopeHasRoad = true;
			break;
		}
	}

	int32 NumFellBackToInlay = 0;

	for (int i = 0; i < Data.SurfacePolygons.Num(); ++i)
	{
		// THE OVERLAY FORK, and it is the whole of ERoadSurfaceMode::Overlay's effect on the base mesh: no
		// polygon is made, so nothing is inserted, nothing is claimed, and no vertex of this fill exists in
		// the arrangement to be owned, split against or refined around. FOverlaysOp reads the entry straight
		// out of SurfacePolygons afterwards and stamps it onto the finished surface instead.
		//
		// The entry STAYS in SurfacePolygons and the loop index is unchanged: FProceduralPolygon_Simple stores
		// its SimplePolygonIndex, so skipping one renumbers nothing.
		if (Data.SurfacePolygons[i].SurfaceMode == ERoadSurfaceMode::Overlay)
		{
			if (bScopeHasRoad)
			{
				continue;
			}
			++NumFellBackToInlay;
		}
		Data.Polygons.Add(MakeUnique<FProceduralPolygon_Simple>(Data, Builder, i));
		ROADBUILD_BAIL_IF_CANCELLED();
	}

	if (NumFellBackToInlay > 0)
	{
		// THE SIGNAL FOverlaysOp GATES ON. Without it the op finds a scope that does have a surface (these
		// fills ARE it now) and stamps them onto themselves.
		Data.bOverlaysFellBackToInlay = true;

		Data.ResultInfo.AddWarning({ 0, FText::Format(
			LOCTEXT("CalculateResultWarning_OverlayWithoutRoad",
				"{0} overlay fill(s) are in a sub-group with no road spline, so there is no road surface to "
				"stamp them onto -- they are built as Inlay instead, exactly as they were before Overlay "
				"existed. Put them in the same sub-group as the road to get the stamped layer."),
			FText::AsNumber(NumFellBackToInlay)) });
	}

	return true;
}

bool InsertWeldedFeatureLines(FRoadTriangulationData& Data, FRoadArrangementBuilder& Builder, FProgressCancel* Progress)
{
	// OPT-IN (HugMode == Weld). Inserted LAST so a welded line can cross lanes/loops/simple (already in the graph);
	// the crossing splits both edges and creates a shared vertex, exactly like the existing later-insert-splits-
	// earlier cases. OPEN and CLOSED lines are both inserted (a closed contour -- e.g. a box-junction MarkProfile
	// border -- welds its full ring); the polygon stays a non-filling polyline either way (IsPolyline()==true). Both
	// publish an exact VID chain (FeatureLineWeldedPaths, in the completion stage) that the sweep ops walk mode-blind.
	for (int i = 0; i < Data.Inputs.FeatureLines.Num(); ++i)
	{
		const FRoadFeatureLine& Line = Data.Inputs.FeatureLines[i];
		if (Line.HugMode != EFeatureHugMode::Weld || Line.Vertices.Num() < 2)
		{
			continue;
		}
		auto Poly = MakeUnique<FProceduralPolygon_FeatureLine>(Data, Builder, i);
		if (!Poly->GetResult().HasResult())
		{
			// A welded line that cannot be inserted is a warning, not a hard failure: the sweep op still drapes it.
			DrainPolygonDiagnostics(Data, *Poly);
			continue;
		}
		Data.Polygons.Add(MoveTemp(Poly)); // OnCompleteArrangement runs in the completion stage
		ROADBUILD_BAIL_IF_CANCELLED();
	}
	return true;
}

bool MatchMagnetizedFeatureLines(FRoadTriangulationData& Data, FRoadArrangementBuilder& Builder, FProgressCancel* Progress)
{
	// SECOND pass, AFTER all weld inserts: a magnetized line inserts NOTHING (it tags existing edges), so matching it
	// against the now-FINAL graph pins its endpoints and routes against every lane/loop/simple/weld already present --
	// no later insert can split its matched edges (its OnCompleteArrangement re-validation is then a no-op). Open lines
	// only (a closed magnetize line is left to drape). Like a welded line it publishes an exact VID chain into
	// FeatureLineWeldedPaths for the sweep ops -- so Magnetize and Weld share one mode-blind sweep.
	for (int i = 0; i < Data.Inputs.FeatureLines.Num(); ++i)
	{
		const FRoadFeatureLine& Line = Data.Inputs.FeatureLines[i];
		if (Line.HugMode != EFeatureHugMode::Magnetize || Line.bClosed || Line.Vertices.Num() < 2)
		{
			continue;
		}
		auto Poly = MakeUnique<FProceduralPolygon_FeatureLine>(Data, Builder, i);
		if (!Poly->GetResult().HasResult())
		{
			// Cannot pin/match -> the sweep op drapes it. An unanchored endpoint fails SILENTLY (opt-in magnetism, no
			// warnings); only a pinned-but-unroutable line carries a warning.
			DrainPolygonDiagnostics(Data, *Poly);
			continue;
		}
		Data.Polygons.Add(MoveTemp(Poly)); // OnCompleteArrangement tags + recovers in the completion stage
		ROADBUILD_BAIL_IF_CANCELLED();
	}
	return true;
}

bool CompleteArrangement(FRoadTriangulationData& Data, FProgressCancel* Progress)
{
	// THE HUG CONTRACT is already established: FRoadArrangementBuilder::Close() sized Vertices3d from the graph,
	// which is what ENDS the open phase. This stage runs after it by construction -- the builder's lexical scope
	// in CalculateResult closes before this call -- so there is nothing left here that could insert.
	checkf(Data.Vertices3d.MatchesGraph(Data.GetGraph()),
		TEXT("CompleteArrangement: vertex table (%d) does not match the graph (%d) -- the arrangement phase was not closed"),
		Data.Vertices3d.Num(), Data.GetGraph().MaxVertexID());

	// Sized before the completion loop: FProceduralPolygon_FeatureLine publishes each welded OR magnetized line's
	// recovered VID chain here (by FeatureLine index) for the sweep ops to walk.
	Data.FeatureLineWeldedPaths.SetNum(Data.Inputs.FeatureLines.Num());

	// The two things a polygon may still write, and nothing else: the 3D lift and the published chains.
	FRoadCompletionSink Sink(Data);

	for (auto& Poly : Data.Polygons)
	{
		Poly->OnCompleteArrangement(Sink);
		DrainPolygonDiagnostics(Data, *Poly);
	}

	ROADBUILD_BAIL_IF_CANCELLED();
	return true;
}

bool ConditionBoundaries(FRoadTriangulationData& Data, FRoadArrangementBuilder& Builder, FProgressCancel* Progress)
{
	const FRoadDensityParams Density = FRoadDensityParams::FromSettings(Data.Params);
	if (!Density.IsActive())
	{
		return true;
	}

	// The conditioner's coarse end is Density.H -- the GRID PITCH, which in Aligned is the shrunken row pitch --
	// and NOT the user's TargetEdgeLength the refiner works in. Handing either one the other's number is the
	// mistake this subsystem already pays for once; each asks for its own.
	FRoadSizingField Sizing;
	SizingField::BuildForScope(Sizing, Data, Density, Density.H);

	// ===== The caps this scope shares with a neighbouring one =====
	// Both sides of a joint divide the SAME cap edge, each by its own H, so a mismatch leaves two different
	// vertex rows on one edge -- invisible while the row is straight, a crack the moment anything bends it.
	// FRoadExternalSeamDensity carries the length they agreed on; this turns it into the edges that carry it.
	//
	// UNIFORM ON THOSE EDGES, EVEN WHEN THIS SCOPE IS GRADED. A graded size is measured from THIS scope's own
	// attractors, so two graded neighbours disagree just as surely as a graded and a flat one; reproducing the
	// neighbour's field would need the neighbour's arrangement, which is the "A waits for B" the whole channel
	// family refuses. A cap attracts no density by design anyway (FRoadSizingField), so a uniform cap costs
	// nothing that was intended.
	int32 MissedAtSplineEnd = 0;
	const TMap<int32, double> SeamCapPIDs = RegionUtils::GatherSeamCapPIDs(Data, MissedAtSplineEnd);

	const FDynamicGraph2d& Graph = Data.GetGraph();
	auto SeamLimitAt = [&SeamCapPIDs, &Graph](int32 EID) -> double
	{
		if (SeamCapPIDs.IsEmpty())
		{
			return 0.0; // the ordinary build: no joint, no override, and the same branch as before this existed
		}
		for (const TPair<int32, double>& It : SeamCapPIDs)
		{
			if (Graph.HasPolylineID(EID, It.Key))
			{
				return It.Value;
			}
		}
		return 0.0;
	};

	const int32 Inserted = Sizing.IsGraded()
		? Builder.ConditionBoundaries([&Sizing](const FVector2d& P) { return Sizing.At(P); }, SeamLimitAt,
			Density.MaxNewVertices)
		: Builder.ConditionBoundaries([&Density](const FVector2d&) { return Density.H; }, SeamLimitAt,
			Density.MaxNewVertices);

	if (!SeamCapPIDs.IsEmpty())
	{
		UE_LOG(LogMetaRoad, Log,
			TEXT("MetaRoad build: %d shared end cap(s) conditioned at the length agreed with the neighbouring ")
			TEXT("scope, so both sides put the same vertices on the row."), SeamCapPIDs.Num());
	}
	if (MissedAtSplineEnd > 0)
	{
		// At a spline END this scope really should own a cap, so finding none means the record and the polygons
		// disagree about where the road ends -- and the row silently stays torn. Mid-spline joints are excluded
		// upstream; they legitimately have no cap.
		Data.ResultInfo.AddWarning({ 0, FText::Format(LOCTEXT("CalculateResult_SeamCapMissing",
			"FRoadTriangulationData: {0} seam joint(s) at a spline end matched no lane end cap, so the shared edge was left at this road's own density. The seam there may not line up."),
			FText::AsNumber(MissedAtSplineEnd)) });
	}

	if (Inserted >= Density.MaxNewVertices)
	{
		// Never truncate silently -- the rest of the road would just look like it kept the old density.
		Data.ResultInfo.AddWarning({ 0, FText::Format(LOCTEXT("CalculateResult_ConditionBudget",
			"FRoadTriangulationData: boundary conditioning stopped after {0} vertices -- Triangle Size is too small for this road. The remaining boundaries were left at their original density."),
			FText::AsNumber(Inserted)) });
	}

	ROADBUILD_BAIL_IF_CANCELLED();
	return true;
}

bool RefineSurfaces(FRoadTriangulationData& Data, FProgressCancel* Progress)
{
	const FRoadDensityParams Density = FRoadDensityParams::FromSettings(Data.Params);
	if (!Density.IsActive())
	{
		return true; // feature off -> bit-identical to before it existed
	}

	const SurfaceDensify::FResult R = SurfaceDensify::Run(Data, Density, Progress);

	// The refine number is split by phase on purpose. A healthy build is nearly all SEED: the lattice is finer
	// than the size criterion, so the repair rounds are left with the fringe where it meets a boundary. Repair
	// coming out comparable to (or larger than) seed, or rounds pinned at the maximum on an ordinary fill, is
	// the signature of triangles that keep coming back over RTarget -- which is what an input sitting exactly ON
	// the threshold looks like from here, and it draws stripes. See FRoadSurfaceRefineParams::From.
	// A CANCELLED build reaches this line: the bail is below, so the numbers get logged either way. That is
	// deliberate -- partial numbers are worth having, and a suppressed line would be indistinguishable from a
	// stage that never ran, which this file's own diagnostics table already lists as a failure mode. But a
	// cancel MUST NOT be read as a finished build, and its shape is treacherous: SeedLattice has no cancel
	// check, so the seed always completes and only the rounds are cut. What that prints is
	// "repair 0 in 0 round(s)" -- byte for byte what a perfectly converged build prints.
	const bool bCancelled = Progress && Progress->Cancelled();

	// The size RANGE is logged, not just the coarse end, because with grading on there is no single "H" any
	// more and reading the vertex counts against one number is how the next person misdiagnoses this.
	//
	// The COARSE end printed here is UserTargetEdgeLength, not H, because R.bGraded describes the field
	// SurfaceDensify built -- and that one is built with CoarseH = UserTargetEdgeLength (the conditioner's is a
	// different field, in pitch units). Printing H put the Aligned factor on one end of the range and not the
	// other, so at EdgeTriangleSize 120 / TriangleSize 150 the line read "h=[120..116]" -- a range whose top is
	// below its bottom, describing no field that ever existed.
	const FString SizeText = R.bGraded
		? FString::Printf(TEXT("h=[%.0f..%.0f] K=%.2f"),
			Density.EdgeH, Density.UserTargetEdgeLength, Density.GradingSlope)
		: FString::Printf(TEXT("H=%.1f"), Density.H);

	UE_LOG(LogMetaRoad, Log,
		TEXT("MetaRoad build: density mode=%s %s -> %d vertices (rows %d, refine %d = seed %d + repair %d in %d round(s)%s)%s; ")
		TEXT("graph now %d vertices, %d edges"),
		Density.Mode == ESurfaceDensityMode::Aligned ? TEXT("Aligned") : TEXT("Refined"),
		*SizeText, R.Total(), R.Rows.Inserted, R.Refine.Total(),
		R.Refine.SeedInserted, R.Refine.RepairInserted, R.Refine.Rounds,
		R.Refine.bRoundsExhausted ? TEXT(", CAPPED") : TEXT(""),
		bCancelled ? TEXT(" -- CANCELLED, numbers are partial") : TEXT(""),
		Data.GetGraph().VertexCount(), Data.GetGraph().EdgeCount());


	// A lane that produced no rows is the single most useful signal this feature has: it falls through to the
	// refiner, so it still gets vertices, but the aligned grid did not reach it -- which on screen is the
	// difference between "tidy" and "why does this stretch look different from that one".
	//
	// The breakdown matters because the three causes need three different fixes and look identical in the
	// viewport: a half-recovered lane, a lane with no usable stations, and a lane whose points were all refused
	// by the sink. bStoppedOnBudget is different again -- it means everything after some point in polygon order
	// (spline, then section, then lane) got nothing, which is exactly what a hard left/right split looks like.
	if (Density.Mode == ESurfaceDensityMode::Aligned && (R.Rows.LanesWithoutRows > 0 || R.Rows.bStoppedOnBudget))
	{
		// Every cause is printed, including "too narrow", so the four ALWAYS add up to LanesWithoutRows. They
		// did not: a lane thinner than one interval incremented only the total, and a warning that reports 12
		// lanes and explains none of them reads as a broken counter rather than as a Triangle Size too coarse
		// for those lanes.
		UE_LOG(LogMetaRoad, Warning,
			TEXT("MetaRoad build: aligned rows -- %d lane(s) filled, %d without rows ")
			TEXT("(degenerate %d, no stations %d, all rejected %d, too narrow %d); proposed %d, placed %d; ")
			TEXT("stopped on budget: %s"),
			R.Rows.LanesFilled, R.Rows.LanesWithoutRows,
			R.Rows.LanesSkippedDegenerate, R.Rows.LanesWithoutStations, R.Rows.LanesAllRejected,
			R.Rows.LanesTooNarrow, R.Rows.Proposed, R.Rows.Inserted,
			R.Rows.bStoppedOnBudget ? TEXT("YES") : TEXT("no"));
	}

	if (R.bBudgetExhausted)
	{
		// Never truncate silently -- the rest of the road would just look like it kept the old density.
		Data.ResultInfo.AddWarning({ 0, FText::Format(LOCTEXT("CalculateResult_DensityBudget",
			"FRoadTriangulationData: surface densification stopped after {0} vertices -- Triangle Size is too small for this road. The remaining surfaces were left at the boundary-only density."),
			FText::AsNumber(R.Total())) });
	}

	ROADBUILD_BAIL_IF_CANCELLED();
	return true;
}

bool FindBoundaries(FRoadTriangulationData& Data, FProgressCancel* Progress)
{
	// Walk every edge EXCEPT one that is PURELY the reference line. Equality is deliberate and must NOT be
	// "fixed" into a bitmask test: because GIDs are OR-combined, `== CenterLine` means "the centre line and
	// nothing else lies on this edge" -- a bare construction line, which is not real geometry and must not bound
	// anything. Where the reference line COINCIDES with actual geometry the edge reads CenterLine|DrivingSurface,
	// and then it IS a boundary and has to be walked.
	//
	// The single-lane road is the case that proves it: its inner lane edge sits exactly on the reference line, so
	// masking on the CenterLine bit drops that edge, leaves the loop open, and fails the whole mesh with
	// "Can't find boundaries". (The "a GID can only EXCLUDE, never identify" rule in ProceduralPolygon.h forbids
	// asking "is this driving surface?" from a combined GID -- it does not forbid this exact-value test.)
	OpUtils::FindBoundaries(Data.GetGraph(), {}, Data.Boundaries,
		[](int GID) { return GID != GUIFlags::CenterLine; });

	if (!Data.Boundaries.Num())
	{
		Data.ResultInfo.SetFailed(LOCTEXT("CalculateResultFail_Boundaries", "FRoadTriangulationData: Can't find boundaries"));
		return false;
	}

	// Boundaries are final from here on; summarise them once. BlendOverlaps asks IsBoundaryVertex for every
	// neighbour of every vertex, and FDriveSurfaceOp asks it once per vertex -- both used to pay a scan of
	// every boundary edge for every question.
	Data.BuildBoundaryVertexIndex();

	ROADBUILD_BAIL_IF_CANCELLED();
	return true;
}

bool Triangulate(FRoadTriangulationData& Data, FDelaunay2& OutDelaunay, FProgressCancel* Progress)
{
	{
		TArray<int32> SkippedEdges;
		if (!MakeDelaunay2(Data.GetGraph(), OutDelaunay, &SkippedEdges))
		{
			Data.ResultInfo.SetFailed(LOCTEXT("CalculateResultFail_Triangulate", "FRoadTriangulationData: Can't triangulate"));
			return false;
		}

		// A constrained edge that did not survive is not cosmetic: the winding-number fill leaks across the gap,
		// so whole regions come out with the wrong winding and simply vanish from the mesh. This used to be
		// collected and thrown away, which made the failure mode invisible -- and it is the ONLY signal that
		// something has corrupted the arrangement, because FDelaunay2 refuses such an edge silently. It earned
		// its keep the day BoundaryConditioner shipped with a bad edge-id walk: nothing else in the build said
		// a word, and the only symptom was a road full of holes.
		if (SkippedEdges.Num() > 0)
		{
			UE_LOG(LogMetaRoad, Warning, TEXT("MetaRoad build: %d of %d constrained edges were NOT inserted"),
				SkippedEdges.Num(), Data.GetGraph().EdgeCount());
			Data.ResultInfo.AddWarning({ 0, FText::Format(LOCTEXT("CalculateResult_SkippedEdges",
				"FRoadTriangulationData: {0} constrained edges could not be inserted into the triangulation -- expect holes in the surface."),
				FText::AsNumber(SkippedEdges.Num())) });
		}
	}

	ROADBUILD_BAIL_IF_CANCELLED();

	Data.Triangles = OutDelaunay.GetFilledTriangles(OpUtils::MergeBoundaries(Data.Boundaries), FDelaunay2::EFillMode::NonZeroWinding);
	if (Data.Triangles.Num() == 0)
	{
		Data.ResultInfo.SetFailed(LOCTEXT("CalculateResultFail_NoTriangles", "FRoadTriangulationData: No triangles"));
		return false;
	}

	for (FIndex3i& T : Data.Triangles)
	{
		T = FIndex3i(T.C, T.B, T.A);
	}

	LogMinAngleHistogram(Data);

	ROADBUILD_BAIL_IF_CANCELLED();
	return true;
}

bool ClaimTriangles(FRoadTriangulationData& Data, FDelaunay2& Delaunay, FProgressCancel* Progress)
{
	// The hug contract, asserted rather than assumed. Every claimed triangle below is addressed by a raw VID
	// triple; a table shorter than the graph reads out of bounds here, several stages after the mistake was
	// made, and a longer one used to be caught by nothing at all.
	checkf(Data.Vertices3d.MatchesGraph(Data.GetGraph()),
		TEXT("ClaimTriangles: vertex table (%d) does not match the graph (%d)"),
		Data.Vertices3d.Num(), Data.GetGraph().MaxVertexID());

	// Triangle -> TID, built once. This lookup used to be TArray::Find, i.e. a linear scan of every triangle
	// for every triangle of every polygon -- Theta(P * T^2). Invisible at a few thousand triangles and minutes
	// once the surface is refined. The key is the EXACT winding-flipped triple, exactly as the scan matched.
	TMap<FIndex3i, int32> TriangleToID;
	TriangleToID.Reserve(Data.Triangles.Num());
	for (int32 TID = 0; TID < Data.Triangles.Num(); ++TID)
	{
		TriangleToID.Add(Data.Triangles[TID], TID);
	}

	int32 NumClaimed = 0;
	int32 NumUnmatched = 0;

	// THE FILLS RUN IN PARALLEL; THE APPLY STAYS ORDERED.
	//
	// Each GetFilledTriangles call is Theta(T) in the WHOLE triangulation, not in the polygon: in every
	// non-Solid fill mode the walk pushes the neighbour across any edge unconditionally, so the only thing that
	// ever stops it is the visited set, and its Windings map ends up holding every triangle on every call
	// (Delaunay2.cpp:264-306). The loop is therefore Theta(P*T) -- quadratic in paved area -- and about 98% of
	// that is the walk, so trimming anything around it buys nothing.
	//
	// Parallelising is safe and, unlike a smarter fill, gives back a BYTE-IDENTICAL result: the call is const
	// on FDelaunay2 and on its Pimpl (Delaunay2.cpp:196), and everything it touches per call -- EdgeDelta,
	// Windings, ToWalk -- is a local. What may NOT move is the apply: AddVertexInfo writes into
	// Vertices3d[VID].Infos maps that neighbouring polygons share, and the order it runs in is what fixes
	// TrianglesIDs order, material-slot assignment order and colour-element numbering.
	//
	// This does not change the asymptotics; it divides them by the core count. Removing the T term needs a
	// bounded winding flood over a prebuilt adjacency, which is a much larger and much subtler change -- see
	// the note in CLAUDE.md before attempting it.
	TArray<TArray<FIndex3i>> Fills;
	Fills.SetNum(Data.Polygons.Num());
	ParallelFor(Data.Polygons.Num(), [&Data, &Delaunay, &Fills](int32 Index)
	{
		const FProceduralPolygon& Poly = *Data.Polygons[Index];
		if (Poly.IsPolyline())
		{
			return;
		}
		Delaunay.GetFilledTriangles(Fills[Index], OpUtils::MergeBoundaries({ Poly.Boundary }, Poly.Holes),
			FDelaunay2::EFillMode::NonZeroWinding);
	});

	ROADBUILD_BAIL_IF_CANCELLED();

	for (int32 PolyIndex = 0; PolyIndex < Data.Polygons.Num(); ++PolyIndex)
	{
		const TUniquePtr<FProceduralPolygon>& Poly = Data.Polygons[PolyIndex];
		if (Poly->IsPolyline())
		{
			continue;
		}

		const TArray<FIndex3i>& Triangles = Fills[PolyIndex];
		if (Triangles.Num() == 0)
		{
			Data.ResultInfo.AddWarning({ 0, FText::Format(LOCTEXT("CalculateResultFail_PolyTry", "FRoadTriangulationData: Can't get filled triangles for {0}"), Poly->GetDescription()) });
			continue;
		}
		for (const FIndex3i& T : Triangles)
		{
			const int32* Found = TriangleToID.Find(FIndex3i(T.C, T.B, T.A));
			const int TID = Found ? *Found : INDEX_NONE;
			if (TID != INDEX_NONE)
			{
				Poly->TrianglesIDs.Add(TID);
				++NumClaimed;
			}
			else
			{
				++NumUnmatched;
			}

			Poly->AddVertexInfo(Data.Vertices3d, T.A, /*bLoopSeam*/ false);
			Poly->AddVertexInfo(Data.Vertices3d, T.B, /*bLoopSeam*/ false);
			Poly->AddVertexInfo(Data.Vertices3d, T.C, /*bLoopSeam*/ false);
		}
		ROADBUILD_BAIL_IF_CANCELLED();
	}

	// A densified interior vertex passed Poly2d.Contains() before it was inserted, so the claim above has
	// just given it an Info. This is the belt-and-braces pass that makes it STRUCTURALLY impossible for the
	// feature to fail a build with "Mesh is broken" -- e.g. if a polygon's own boundary could not be filled at
	// all and its claim was skipped with a warning.
	for (auto& Poly : Data.Polygons)
	{
		for (int VID : Poly->InteriorSampleVIDs)
		{
			if (Data.Vertices3d[VID].Infos.IsEmpty())
			{
				Poly->AddVertexInfo(Data.Vertices3d, VID, /*bLoopSeam*/ false);
			}
		}
	}

	// Claims are final from here on. RegionUtils::GetFilledIslandTriangles used to answer "did anyone claim
	// this?" by scanning every polygon's TrianglesIDs for every triangle -- quadratic, and run twice per build.
	Data.BuildClaimedTriangleIndex();

	int32 NumUnclaimed = 0;
	for (int32 TID = 0; TID < Data.Triangles.Num(); ++TID)
	{
		NumUnclaimed += Data.IsTriangleClaimed(TID) ? 0 : 1;
	}
	UE_LOG(LogMetaRoad, Log, TEXT("MetaRoad build: %d triangles, %d claims, %d unmatched, %d unclaimed triangles"),
		Data.Triangles.Num(), NumClaimed, NumUnmatched, NumUnclaimed);

	ROADBUILD_BAIL_IF_CANCELLED();
	return true;
}

bool ApplyCurbCuts(FRoadTriangulationData& Data, FProgressCancel* Progress)
{
	if (Data.CurbCutSites.Num() == 0)
	{
		return true; // bit-for-bit the build before the feature
	}

	checkf(Data.Vertices3d.MatchesGraph(Data.GetGraph()),
		TEXT("ApplyCurbCuts: vertex table (%d) does not match the graph (%d)"),
		Data.Vertices3d.Num(), Data.GetGraph().MaxVertexID());

	const FDynamicGraph2d& Graph = Data.GetGraph();

	int32 NumTouched = 0;
	double DeepestScale = 1.0;

	for (int32 VID = 0; VID < Data.Vertices3d.Num(); ++VID)
	{
		if (!Graph.IsVertex(VID))
		{
			continue;
		}

		const FVector2d V2d = Graph.GetVertex(VID);
		const FVector2D Query(V2d.X, V2d.Y);
		const double ScaleBefore = Data.Vertices3d[VID].HeightScale;

		for (const FRoadCurbCutSite& Site : Data.CurbCutSites)
		{
			// The cheap reject first — most vertices are nowhere near any cut, and the projection below is the
			// only part that costs anything.
			if (!Site.Influence.IsInside(Query))
			{
				continue;
			}

			double Arc = 0.0;
			double Distance = 0.0;
			MetaRoad::CurbCutRing::ProjectOnChain(Site.Chain, Site.Arcs, Query, Arc, Distance);

			// UNSIGNED, deliberately: the ramp is symmetric about the ring, so it carries across into whatever
			// abuts it. A neighbouring sidewalk lane ramps with the fill instead of standing a centimetre away at
			// full height; a driving lane is untouched anyway, because this scales a lift that is already 0.
			const double Progress01 = Distance / Site.Cut.Depth;
			const double Scale = Site.Cut.ApplyHeight(Site.ArcOffset, Arc, Progress01, 1.0, Site.RingLength);
			if (Scale < 1.0)
			{
				Data.Vertices3d[VID].ApplyHeightScale(Scale);
			}
		}

		const double ScaleAfter = Data.Vertices3d[VID].HeightScale;
		if (ScaleAfter < ScaleBefore)
		{
			++NumTouched;
			DeepestScale = FMath::Min(DeepestScale, ScaleAfter);
		}
	}

	// This stage is invisible when it does nothing, and "nothing" has several silent causes: no site registered,
	// every site out of reach, or a neighbour whose lift is 0 so the multiplier cannot show. A ramp that looks
	// coarse is also read here: the count is the number of vertices the cut had to work with, so a count near the
	// profile's own sample count means nothing off the ring existed to bend over.
	UE_LOG(LogMetaRoad, Log, TEXT("MetaRoad build: %d curb cut site(s) -> %d vertices scaled, deepest %.3f"),
		Data.CurbCutSites.Num(), NumTouched, DeepestScale);

	ROADBUILD_BAIL_IF_CANCELLED();
	return true;
}

bool ResolveHeight(FRoadTriangulationData& Data, const FRoadBuildSettings& Settings,
                   TArray<bool>& OutHasSurfaceInfo, FProgressCancel* Progress)
{
	// The hug contract again, at the second stage a mis-size corrupts rather than crashes: this walks every VID
	// in the table and reads the graph at the same index.
	checkf(Data.Vertices3d.MatchesGraph(Data.GetGraph()),
		TEXT("ResolveHeight: vertex table (%d) does not match the graph (%d)"),
		Data.Vertices3d.Num(), Data.GetGraph().MaxVertexID());

	// Set max or min z value for all Vertices3d.
	// OutHasSurfaceInfo[VID]: the vertex is covered by at least one polygon that AUTHORS the surface here
	// (ERoadSurfaceMode::Surface -- a lane, or a loop/simple fill that is ground rather than paint). A vertex
	// with only Inlay/Overlay Infos is off the real surface -- a welded feature line poking past the mesh edge,
	// or a floating stamp. Its Z is the authored fallback, which must NOT drive real surface height in the
	// OverlapRadius smoothing below (else a high marking pulls the mesh-edge vertices up toward it).
	OutHasSurfaceInfo.Init(false, Data.Vertices3d.Num());

	// Measurement accumulators -- see the block at the end of the loop.
	int32 NumSharedVertices = 0;
	double TotalResidual = 0.0;
	double WorstResidual = 0.0;
	double TotalMoved = 0.0;
	double WorstMoved = 0.0;

	for (int VID = 0; VID < Data.Vertices3d.Num(); ++VID)
	{
		auto& Vertex3d = Data.Vertices3d[VID];
		if (!ensure(Vertex3d.Infos.Num()))
		{
			Data.ResultInfo.SetFailed({ LOCTEXT("CalculateResultFail_MeshBroken", "FRoadTriangulationData: Mesh is broken") });
			return false;
		}

		//  Here we are only interested in the X, Y coordinates. Z needs to be calculated below.
		Vertex3d.Vertex = Vertex3d.Infos.begin()->Value.Pos.Location;

		// THE TWO SETS ARE NOT "with" AND "without" DECALS, whatever the old names said. One is every polygon
		// at this vertex, the other only the polygons that AUTHOR the surface here; the first is the fallback
		// used when there are none at all (a welded feature line poking past the mesh edge, a floating stamp).
		TArray<double, TInlineAllocator<4>> HeightsAnyPolygon;
		TArray<double, TInlineAllocator<4>> HeightsSurfaceOnly;

		for (auto& [Poly, Info] : Vertex3d.Infos)
		{
			// One question, asked of the POLYGON (ERoadSurfaceMode::Surface) -- not of its zone type at this
			// vertex's S. That older spelling looked the zone type up in the project's config map and read a
			// MISS as "decal", so an unregistered type name dropped its surface out of the solve in silence;
			// and being per-vertex it needed a caveat about which S a closed lane's seam vertex resolves to.
			// Neither exists now: a polygon either defines the road here or rides on it, for its whole area.
			HeightsAnyPolygon.Add(Info.Pos.Location.Z);
			if (Poly->AuthorsSurfaceHeight())
			{
				HeightsSurfaceOnly.Add(Info.Pos.Location.Z);
			}
		}

		// SnapToGround uses this only as a fallback -- per-vertex Z is replaced by the game-thread line trace,
		// and what is computed here survives only where that trace misses.
		const bool bMax = Settings.OverlapStrategy != ERoadOverlapStrategy::UseMinZ;
		const bool bZWasSet = !HeightsSurfaceOnly.IsEmpty();
		Vertex3d.Vertex.Z = ResolveOverlappingHeights(
			bZWasSet ? HeightsSurfaceOnly : HeightsAnyPolygon, bMax, Settings.OverlapBlendHeight);

		OutHasSurfaceInfo[VID] = bZWasSet;

		// ---- WHAT THE HEIGHT REDUCTION DID HERE ----
		//
		// Two numbers, because one of them alone has already been misread. The first is how far the RESOLVED
		// height still sits from the mean of the surfaces meeting at this vertex -- the residual ridge. The
		// second is how far blending moved the answer off plain `max`, which is the only figure that says
		// whether the blend is doing anything at all.
		//
		// A diagnostic must name the quantity it computes: this line once said "`max` sits above their mean",
		// which stopped being true the moment OverlapBlendHeight existed and was read as evidence anyway.
		//
		// Only vertices where TWO DIFFERENT SPLINES meet count: two lanes of one spline agree there by
		// construction. The mean is taken over the SAME set the reduction used, or the two would not be
		// comparable -- surface polygons when there are any, every polygon otherwise.
		if (Vertex3d.Infos.Num() > 1)
		{
			int32 FirstSpline = INDEX_NONE;
			bool bTwoSplines = false;
			for (const auto& [Poly, Info] : Vertex3d.Infos)
			{
				const int32 SplineIndex = Poly ? Poly->GetSplineIndexOrNone() : INDEX_NONE;
				if (SplineIndex == INDEX_NONE)
				{
					continue;
				}
				bTwoSplines |= (FirstSpline != INDEX_NONE && SplineIndex != FirstSpline);
				FirstSpline = (FirstSpline == INDEX_NONE) ? SplineIndex : FirstSpline;
			}

			const TArray<double, TInlineAllocator<4>>& Used = bZWasSet ? HeightsSurfaceOnly : HeightsAnyPolygon;
			if (bTwoSplines && Used.Num() > 1)
			{
				double Sum = 0.0;
				double Extreme = Used[0];
				for (double Height : Used)
				{
					Sum += Height;
					Extreme = bMax ? FMath::Max(Extreme, Height) : FMath::Min(Extreme, Height);
				}

				++NumSharedVertices;
				const double Residual = FMath::Abs(Vertex3d.Vertex.Z - Sum / Used.Num());
				TotalResidual += Residual;
				WorstResidual = FMath::Max(WorstResidual, Residual);

				const double Moved = FMath::Abs(Vertex3d.Vertex.Z - Extreme);
				TotalMoved += Moved;
				WorstMoved = FMath::Max(WorstMoved, Moved);
			}
		}
	}

	// A LARGE RESIDUAL IS NOT AUTOMATICALLY A DEFECT: where two roads are at genuinely different levels the
	// reduction is SUPPOSED to keep the extreme, and the residual is then half the level difference. Read the
	// two together -- "blend moved" near zero with a large residual means the disagreements in this scope are
	// real level changes, and no blend height would or should touch them.
	if (NumSharedVertices > 0)
	{
		UE_LOG(LogMetaRoad, Log,
			TEXT("MetaRoad build: %d vertices shared by two splines; resolved height sits %.1f cm from their ")
			TEXT("mean on average (worst %.1f), blend moved it %.1f cm off the extreme on average (worst %.1f)."),
			NumSharedVertices,
			TotalResidual / NumSharedVertices, WorstResidual,
			TotalMoved / NumSharedVertices, WorstMoved);
	}

	ROADBUILD_BAIL_IF_CANCELLED();
	return true;
}

bool BlendOverlaps(FRoadTriangulationData& Data, const FRoadBuildSettings& Settings,
                   const TArray<bool>& HasSurfaceInfo, FProgressCancel* Progress)
{
	// Skipped for SnapToGround: per-vertex Z is replaced by the line-trace pass, so cross-spline
	// overlap blending here would be wasted work.
	if (Settings.OverlapStrategy == ERoadOverlapStrategy::SnapToGround || Settings.OverlapRadius <= KINDA_SMALL_NUMBER)
	{
		return true;
	}

	const auto& Graph = Data.GetGraph();

	// ---- A SURFACE MAY NOT PULL ITSELF ----
	//
	// This kernel is CROSS-SPLINE blending -- its own name, and the only thing it is for: where two roads
	// overlap at different heights, ramp between them instead of leaving the cliff `max` produced. It was
	// implemented over ALL vertex pairs in the radius, so a single road pulled itself, and on any road that
	// gains height faster than the radius it does so violently.
	//
	// The arithmetic, on a road climbing 600 cm with OverlapRadius = 500: a vertex 300 cm downhill sits at
	// Alpha = 0.6, and CubicInterp with zero tangents gives h00 = 0.352, so its floor becomes
	// 0.352*600 + 0.648*100 = 276 cm. It was authored at 0. The zero tangent is what makes it brutal -- the
	// floor leaves the source almost FLAT, so "within the radius" is close to "at the source's height".
	//
	// And because boundary vertices are skipped as TARGETS below, the outline stays where it was authored
	// while the interior lifts -- which is the vertical curtain along a steep road, reported as the mesh
	// "stretching upwards" at sharp bends.
	//
	// So the pair is skipped when the two vertices belong to the same surface: any shared spline, or any
	// shared polygon (which also covers a feature fill, whose vertices name no spline). A road's own profile
	// is continuous by construction and has no cliff to ramp.
	//
	// KNOWN AND LEFT: a spline that CROSSES ITSELF at two heights is now un-ramped. That case is already
	// meaningless one stage earlier -- the arrangement is planar, so both decks share vertices and `max`
	// replaces the lower one outright -- and smearing a ramp over that is not a behaviour to protect.
	const RegionUtils::FSurfaceIdentity SurfaceIdentity(Data);

	int32 NumPulled = 0;
	double DeepestPull = 0.0;

	for (int VID = 0; VID < Data.Vertices3d.Num(); ++VID)
	{
		// A vertex no polygon AUTHORS (a welded feature line past the mesh edge, or a floating stamp) holds an
		// authored fallback Z, not a real surface height -- it must not raise/lower nearby surface vertices
		// toward itself.
		if (!HasSurfaceInfo[VID])
		{
			continue;
		}
		auto& Vertex3d = Data.Vertices3d[VID];
		auto DistanceSqFunc = [VID_A = VID, &Graph](int VID_B)
		{
			return DistanceSquared(Graph.GetVertex(VID_A), Graph.GetVertex(VID_B));
		};
		auto IgnoreFunc = [&Data, &SurfaceIdentity, CurVID = VID](const int& VID)
		{
			if (CurVID == VID)
			{
				return true;
			}
			if (Data.IsBoundaryVertex(VID))
			{
				return true;
			}
			if (SurfaceIdentity.AreSameSurface(CurVID, VID))
			{
				return true;
			}
			return false;
		};
		auto Points = Data.GetArrangement().PointHash.FindAllInRadius(Graph.GetVertex(VID), Settings.OverlapRadius, DistanceSqFunc, IgnoreFunc);
		for (auto& [NearVID, DistSq] : Points)
		{
			double Alpha = FMath::Sqrt(DistSq) / Settings.OverlapRadius;
			double& Z = Data.Vertices3d[NearVID].Vertex.Z;
			const double Before = Z;
			if (Settings.OverlapStrategy == ERoadOverlapStrategy::UseMaxZ)
			{
				double MinZ = FMath::CubicInterp(Vertex3d.Vertex.Z, 0.0, Vertex3d.Vertex.Z - Settings.OverlapRadius, 0.0, Alpha);
				Z = FMath::Max(Z, MinZ);
			}
			else // OverlapStrategy == ERoadOverlapStrategy::UseMinZ
			{
				double MaxZ = FMath::CubicInterp(Vertex3d.Vertex.Z, 0.0, Vertex3d.Vertex.Z + Settings.OverlapRadius, 0.0, Alpha);
				Z = FMath::Min(Z, MaxZ);
			}
			if (Z != Before)
			{
				++NumPulled;
				DeepestPull = FMath::Max(DeepestPull, FMath::Abs(Z - Before));
			}
		}

		ROADBUILD_BAIL_IF_CANCELLED();
	}

	// This kernel moves vertices by METRES when it misfires and says nothing, which is how it took a
	// screenshot to find. One line, in the same shape as the curb-cut and density stages.
	if (NumPulled > 0)
	{
		UE_LOG(LogMetaRoad, Log, TEXT("MetaRoad build: overlap blending moved %d vertices, deepest %.1f cm."),
			NumPulled, DeepestPull);
	}

	ROADBUILD_BAIL_IF_CANCELLED();
	return true;
}

bool ApplyEdgeProfile(FRoadTriangulationData& Data, FProgressCancel* Progress)
{
	// AFTER BlendOverlaps on purpose. That kernel works IN-PLACE and is order-dependent, and it skips
	// silhouette vertices as targets (IsBoundaryVertex) -- so an edge that IS the silhouette and an edge
	// with a sidewalk beyond it would be treated differently if the profile went in first. Running after also
	// means the Finalize below rebuilds normals AND Spatial from the profiled surface, which is what FMarksOp
	// re-drapes its stripes against.
	//
	// The drop is kept in ProfileDrop as well as applied, because Snap to Ground overwrites Z outright and
	// re-applies it from there (FRoadComputePipeline::ApplyGroundSnap).
	if (!Data.Params.bEdgeProfile)
	{
		return true;
	}

	FText EdgeProfileWarning;
	if (EdgeProfile::Build(Data, EdgeProfileWarning))
	{
		for (FArrangementVertex3d& Vertex3d : Data.Vertices3d)
		{
			Vertex3d.Vertex.Z -= Vertex3d.ProfileDrop;
		}
	}
	else if (!EdgeProfileWarning.IsEmpty())
	{
		Data.ResultInfo.AddWarning({ 0, EdgeProfileWarning });
	}

	ROADBUILD_BAIL_IF_CANCELLED();
	return true;
}

bool ApplySurfaceNoise(FRoadTriangulationData& Data, FProgressCancel* Progress)
{
	// Amplitude 0 is an honest flat, not a hidden mode: nothing to add, and skipping keeps NoiseOffset at 0 so
	// every re-application downstream (smoothing, ground snap) is a no-op too.
	if (!Data.Params.bSurfaceNoise || Data.Params.SurfaceNoiseAmplitude <= 0.0)
	{
		return true;
	}

	const FRoadSurfaceNoiseField& Field = Data.Params.SurfaceNoiseField;
	const double Amplitude = Data.Params.SurfaceNoiseAmplitude;
	const double FinestWavelength = Field.FinestWavelength();

	// ---- THREE WAYS THIS PRODUCES NOTHING, OR NONSENSE, WITHOUT SAYING SO ----

	// A lane with no interior vertices has only its two edges, so "roughening the surface" moves the kerbs and
	// leaves the carriageway a ruled surface between them -- long folds running with the road, which look like
	// a triangulation bug rather than a missing setting.
	if (Data.Params.SurfaceDensityMode == ESurfaceDensityMode::None)
	{
		Data.ResultInfo.AddWarning({ 0, LOCTEXT("SurfaceNoise_NoDensity",
			"Surface Noise is on but Surface Density Mode is None, so the surface has no interior vertices to "
			"displace -- only the road edges move. Set Surface Density Mode to Refined or Aligned.") });
	}
	// Below two samples per wavelength the mesh cannot represent the finest octave at all: what reaches the
	// surface is an alias of it, which is a DIFFERENT, coarser and denser-looking pattern that changes whenever
	// the triangle size does. Silent, and indistinguishable from "the noise settings do not do what they say".
	else if (Data.Params.TargetEdgeLength > 0.0 && FinestWavelength < 2.0 * Data.Params.TargetEdgeLength)
	{
		Data.ResultInfo.AddWarning({ 0, FText::Format(LOCTEXT("SurfaceNoise_Undersampled",
			"Surface Noise's finest detail is {0} cm across but the mesh resolves about {1} cm, so that detail "
			"is aliased rather than built. Lower Triangle Size, or reduce Octaves / raise Scale."),
			FText::AsNumber(FMath::RoundToInt(FinestWavelength)),
			FText::AsNumber(FMath::RoundToInt(Data.Params.TargetEdgeLength))) });
	}

	// THE ONE SILENT DEFECT OF THE FEATURE: a per-road field override. Two roads sharing the world field meet
	// exactly, so the joint is never examined; override one and the joint cracks on the NEIGHBOUR, looking like
	// a mesh defect and invisible from the road that carries the override.
	for (const FString& Neighbour : Data.Inputs.SurfaceNoiseFieldMismatches)
	{
		Data.ResultInfo.AddWarning({ 0, FText::Format(LOCTEXT("SurfaceNoise_FieldMismatch",
			"This road is connected to '{0}', which uses a DIFFERENT surface noise field, so the two will not "
			"line up where they meet. Clear Override Surface Noise Field on one of them."),
			FText::FromString(Neighbour)) });
	}

	// ---- THE PASS ITSELF ----
	int32 NumMoved = 0;
	double MaxAbs = 0.0;
	//~ The density-mismatch warning is NOT here -- it belongs to the seam, not to the noise, and is raised in
	//~ Finalize so it appears whether or not this feature is on. Noise is only the cheapest thing that makes
	//~ it visible.
	for (FArrangementVertex3d& Vertex3d : Data.Vertices3d)
	{
		// WORLD XY, and nothing else. This is the entire cross-actor guarantee: the neighbouring scope's
		// coincident vertex feeds the same two doubles into the same pure function.
		Vertex3d.NoiseOffset = Amplitude * Field.Eval(FVector2D(Vertex3d.Vertex.X, Vertex3d.Vertex.Y));
		Vertex3d.Vertex.Z += Vertex3d.NoiseOffset;

		if (Vertex3d.NoiseOffset != 0.0)
		{
			++NumMoved;
			MaxAbs = FMath::Max(MaxAbs, FMath::Abs(Vertex3d.NoiseOffset));
		}
	}

	// UNCONDITIONAL, like the overlap and curb-cut stages beside it. A pass that moves geometry and says
	// nothing is one that costs a debugging session the first time it misbehaves, and the numbers here are
	// exactly the ones a wrong result is diagnosed from: an amplitude that did not arrive, or a peak far under
	// the amplitude, means the mesh is too coarse for the field rather than the field being wrong.
	UE_LOG(LogMetaRoad, Log,
		TEXT("MetaRoad build: surface noise moved %d of %d vertices, peak %.2f cm ")
		TEXT("(amplitude %.2f, wavelengths %.0f..%.0f cm)."),
		NumMoved, Data.Vertices3d.Num(), MaxAbs, Amplitude, Field.Scale, FinestWavelength);

	ROADBUILD_BAIL_IF_CANCELLED();
	return true;
}

bool Finalize(FRoadTriangulationData& Data, const FRoadBuildSettings& Settings, FProgressCancel* Progress)
{
	// THE SEAM CHANNEL NOW AGREES ON ONE POSITION -- the end-cap row -- AND STILL NOT ON THE REST.
	// FRoadExternalSeamDensity gives both scopes one length to divide the shared cap by, so the vertices there
	// are one set. What it does not touch: the gutter's distance field is measured from each scope's own
	// contour, ground snap is a per-actor flag with a per-actor offset, and the noise AMPLITUDE is deliberately
	// free to differ. The statement is narrower than it was, not false.
	//
	// TWO WARNINGS, because the two states need different actions from the user.
	const bool bHarmonisedTheCap = !Data.Inputs.ExternalSeamDensities.IsEmpty();
	for (const FString& Neighbour : Data.Inputs.SurfaceDensityMismatches)
	{
		if (bHarmonisedTheCap)
		{
			// HARMONISED, WITH A COST WORTH NAMING. The shared edge is built at the FINER of the two, so the
			// surfaces meet -- but the coarse road now carries a row denser than its own target, and the
			// triangles just behind it are thinner than its Triangle Size promises. SurfaceRefine will not
			// repair them: a sliver has a SMALL circumradius, so it never trips the refinement criterion. The
			// old advice still removes them, for a new reason.
			Data.ResultInfo.AddWarning({ 0, FText::Format(LOCTEXT("Seam_DensityHarmonised",
				"This road is connected to '{0}', which builds its surface at a DIFFERENT density. The edge they "
				"share is built at the finer of the two targets, so the two surfaces do meet -- but the coarser "
				"road's triangles at that joint are thinner than its own Triangle Size asks for. Give both roads "
				"the same Triangle Size to remove them."),
				FText::FromString(Neighbour)) });
		}
		else
		{
			// COULD NOT HARMONISE. Either a participant has Surface Density Mode = None -- its conditioner never
			// runs, so its cap is a single edge no agreed length can subdivide -- or the gather was incomplete.
			// This is the one that still means the seam is torn, and it is the louder of the two on purpose.
			Data.ResultInfo.AddWarning({ 0, FText::Format(LOCTEXT("Seam_DensityMismatch",
				"This road is connected to '{0}', which builds its surface at a DIFFERENT density, and the two "
				"could NOT be brought to one row -- one of them has Surface Density Mode set to None, or a road "
				"at that joint could not be reached. They put different vertices along the edge they share. "
				"Harmless while that edge is flat; wherever it is not (surface noise, a gutter, ground snap, "
				"crossfall) the two surfaces part by the difference between their chords. Give both roads the "
				"same Triangle Size."),
				FText::FromString(Neighbour)) });
		}
	}

	// A TICKED CHECKBOX THAT DOES NOTHING, AND USED TO SAY NOTHING. `bSmooth` defaults ON, and this gate
	// silently turns it off for every single-spline road -- the pass exists to remove the creases where
	// splines MEET, so with one spline there is nothing for it to do. The behaviour is right; the silence was
	// not, and it reads from the outside as a broken setting.
	//
	// Log, not a ResultInfo warning: this is the normal state of every single-spline road in every project,
	// and a warning row on all of them would be noise rather than information.
	const bool bHasSeamCandidates = Data.Inputs.Splines.Num() > 1;
	if (Settings.bSmooth && !bHasSeamCandidates)
	{
		UE_LOG(LogMetaRoad, Log,
			TEXT("MetaRoad build: Smooth is on but this scope holds one spline, so nothing is smoothed -- the ")
			TEXT("pass only removes the creases where splines meet."));
	}

	// Shared with the game-thread Snap to Ground pass (FRoadComputePipeline::ApplyGroundSnap).
	Data.FinalizeVertexGeometry(bHasSeamCandidates && Settings.bSmooth, Settings.SmoothSpeed,
	                            Settings.Smoothness, Settings.SeamSmoothing, /*bRebuildSpatial*/ true, Progress);
	ROADBUILD_BAIL_IF_CANCELLED();

	// AFTER the smoothing, not before: this describes the surface that ships, and smoothing is the last pass
	// here that moves Z. (Snap to Ground runs later still, on the game thread, and is not covered.)
	LogSurfaceTilt(Data);

	// Alpha0 is fixed long before this -- it is written in AddVertexInfo -- so the position is arbitrary. It
	// sits beside the tilt line so the two "is the surface sane" reports arrive together.
	LogLaneAlphaRange(Data);

	if (Settings.bDrawBoundaries)
	{
		for (auto& It : Data.Boundaries)
		{
			Data.AddDebugLines(It, FColor::Blue, 4.0);
		}
	}

	return true;
}

} // namespace MetaRoad::BuildStages

//----------------------------------------------------------------------------------------------------------------------
// FinalizeVertexGeometry -- the FINALIZE stage, and why it is here rather than in RoadBaseOp.cpp.
//
// It is declared on FRoadTriangulationData, so it used to sit beside that struct's other methods. But the split
// in this module is by what a function DOES, not by which struct owns it, and this is stage work: heights,
// cotan smoothing, the shared seam frame, normals, the AABB tree. RoadBaseOp.cpp holds the ORDER and says so in
// its own docblock -- 54% of it was this one body. Everything else FRoadTriangulationData declares lives in
// Private/MetaRoadMeshBuild/RoadTriangulationData.cpp, beside its header.
//
// Two callers: BuildStages::Finalize above, and FRoadComputePipeline -- the Snap to Ground pass re-finalizes on
// the game thread after overriding Z, which is why FSpatialQuery::Build is written to be idempotent.
//----------------------------------------------------------------------------------------------------------------------

//------------------------------------------------------------------------------------------------------------------------------------------------------

namespace
{
	/**
	 * A per-vertex smoothing weight that is 1 on a seam and falls to 0 at RadiusCm away from every seam.
	 *
	 * Read by FCotanSmoothingOp as UsePower = Lerp(WeightMapMinMultiplier * SmoothPower, SmoothPower, t) with
	 * the multiplier at 0, so t = 1 is the smoothing the build has always done and t = 0 becomes UsePower = 0,
	 * which the op turns into the solver's own pinned constraint weight (999999) -- i.e. that vertex keeps its
	 * authored height exactly. Away from a seam the road is therefore left alone rather than smoothed weakly,
	 * which is the difference between "a gentler version of the bug" and "not the bug".
	 *
	 * NOTE THIS IS THE INTERIOR ONLY, and that is not a limitation: the solver never solves for boundary
	 * vertices, so a weight on one is discarded before it reaches the matrix (the whole reason a "Fix
	 * Boundary" option was impossible). Vertex heights on the outline are already exactly as authored.
	 *
	 * Distance is EUCLIDEAN, measured out of the arrangement's own PointHash -- the same idiom and the same
	 * index BlendOverlaps already uses for its OverlapRadius kernel, so the two agree about what "near" means.
	 * Geodesic distance would be better where two roads pass close without touching, and needs a graph walk;
	 * not worth it until something shows the difference.
	 */
	TSharedPtr<FIndexedWeightMap1f> BuildSeamWeightMap(const FRoadTriangulationData& Data, double RadiusCm,
	                                                   const TArray<int32>& SeamVIDs)
	{
		const int32 NumVerts = Data.Vertices3d.Num();
		const auto& Graph = Data.GetGraph();

		TSharedPtr<FIndexedWeightMap1f> Weights = MakeShared<FIndexedWeightMap1f>();
		Weights->DefaultValue = 0.0f;
		Weights->Values.Init(0.0f, NumVerts);

		for (int32 SeamVID : SeamVIDs)
		{
			Weights->Values[SeamVID] = 1.0f;

			auto DistanceSqFunc = [SeamVID, &Graph](int VID_B)
			{
				return DistanceSquared(Graph.GetVertex(SeamVID), Graph.GetVertex(VID_B));
			};
			auto Near = Data.GetArrangement().PointHash.FindAllInRadius(Graph.GetVertex(SeamVID), RadiusCm, DistanceSqFunc);
			for (const auto& [NearVID, DistSq] : Near)
			{
				if (!Weights->Values.IsValidIndex(NearVID))
				{
					continue;
				}
				// Cubic shoulder rather than a linear ramp: the weight becomes the constraint strength, and a
				// kink in it puts a crease of its own in the surface at exactly RadiusCm from the seam.
				const float T = 1.0f - (float)FMath::SmoothStep(0.0, RadiusCm, FMath::Sqrt(DistSq));
				Weights->Values[NearVID] = FMath::Max(Weights->Values[NearVID], T);
			}
		}

		return Weights;
	}
}

void FRoadTriangulationData::FinalizeVertexGeometry(bool bCotanSmoothZ, float SmoothSpeed, float Smoothness,
                                                    const FRoadSeamSmoothing& SeamSmoothing,
                                                    bool bRebuildSpatial, FProgressCancel* Progress)
{

	const int32 NumVerts = Vertices3d.Num();

	// ========================== Create DynamicMesh and Compute normals ==========================
	// THE MESH IS BUILT WITHOUT THE EDGE PROFILE -- Z + ProfileDrop is the surface exactly as it was before
	// ApplyEdgeProfile subtracted the gutter, and the drop is put back after the smoothing below.
	//
	// The cotan pass is a low-pass filter over Z, and the gutter is precisely the kind of sharp, deliberately
	// authored Z field it erases: the kerb sits at full depth, the end caps carry no drop at all (being exempt
	// from the distance measurement), and the filter drags everything between them together. The carriageway
	// therefore sags towards gutter depth mid-road and stays up near the caps, which reads as the cross-section
	// varying ALONG S. And because Finalize only asks for smoothing when the scope holds MORE THAN ONE spline,
	// the symptom appeared to be "a second, attribute-less road bends its neighbour's profile" -- the
	// neighbour's geometry, attributes and connections never entered into it.
	//
	// ProfileDrop is 0 on every vertex whenever the feature is off, so this path stays bit-identical there.
	//
	// THE SURFACE NOISE IS TAKEN OFF HERE FOR THE SAME REASON AND PUT BACK THE SAME WAY. It is the sharpest
	// authored Z field this pipeline has -- deliberately high-frequency -- so a low-pass filter over Z is
	// precisely what erases it. Left in, the solve would return a road that is smooth where it has neighbours
	// and rough where it does not, i.e. the feature working on single-spline scopes and quietly failing on the
	// junctions that need it most (smoothing runs only when the scope holds more than one spline).
	bool bZWillChange = false;
	FDynamicMesh3 DynamicMesh(true, false, false, false);
	for (int VID = 0; VID < NumVerts; ++VID)
	{
		const FArrangementVertex3d& V = Vertices3d[VID];
		bZWillChange |= (V.ProfileDrop != 0.0) || (V.NoiseOffset != 0.0);
		int32 NewVID = DynamicMesh.AppendVertex(
			FVector3d(V.Vertex.X, V.Vertex.Y, V.Vertex.Z + V.ProfileDrop - V.NoiseOffset));
		check(NewVID == VID);
	}
	// A REFUSED TRIANGLE IS A HOLE IN EVERYTHING DOWNSTREAM, and the return code was being dropped.
	//
	// InsertTriangle refuses a triangle that would make an edge non-manifold, which is not exotic here --
	// overlapping splines produce exactly that, and it is a supported input. What follows then reads the
	// damage without being able to see it: the missing triangles leave a hole, the hole's rim becomes MESH
	// BOUNDARY, and the solver freezes that rim instead of smoothing across it. So the one place a crease is
	// most likely is also the one place the pass silently stops working, and the only outward sign is a
	// surface that "did not smooth much there".
	//
	// Reported through ResultInfo rather than the log alone: this describes the build's own result, and the
	// preview surfaces those warnings where a user will see them.
	int32 NumRefusedTriangles = 0;
	for (int TID = 0; TID < Triangles.Num(); ++TID)
	{
		if (DynamicMesh.InsertTriangle(TID, Triangles[TID]) != EMeshResult::Ok)
		{
			++NumRefusedTriangles;
		}
	}
	if (NumRefusedTriangles > 0)
	{
		ResultInfo.AddWarning({ 0, FText::Format(
			LOCTEXT("SmoothingMeshNonManifold",
				"FRoadTriangulationData: {0} of {1} triangles could not be inserted for the smoothing pass "
				"(non-manifold surface, usually overlapping splines). Height smoothing and normals are "
				"degraded around them."),
			NumRefusedTriangles, Triangles.Num()) });
	}

	FMeshNormals::QuickComputeVertexNormals(DynamicMesh);
	ROADOP_BAIL_IF_CANCELLED();

	// ========================== CotanSmoothingOp ==========================
	// ---- WHERE THE SEAMS ARE, and whether there are any at all ----
	// Gathered before the op is even built, because an EMPTY set means the pass has nothing to do: no crease
	// exists anywhere, so the honest answer is the authored surface rather than a solve that recomputes it.
	// That is the case the user hit -- two roads in one actor that never touch -- and it is the whole reason
	// `Splines.Num() > 1` was not a good enough test for "is there a seam".
	bool bWillSmooth = bCotanSmoothZ;
	TArray<int32> SeamVIDs;
	if (bWillSmooth && SeamSmoothing.bEnabled)
	{
		if (HasArrangement())
		{
			SeamVIDs = RegionUtils::FSurfaceIdentity(*this).GetSeamVertices();
		}
		if (SeamVIDs.IsEmpty())
		{
			UE_LOG(LogMetaRoad, Log,
				TEXT("MetaRoad build: Limit Smoothing To Seams is on and this scope has no spline-to-spline ")
				TEXT("seam, so smoothing is skipped and the surface keeps its authored profile."));
			bWillSmooth = false;
		}
	}

	if (bWillSmooth)
	{
		FSmoothingOpBase::FOptions SmoothingOptions;
		SmoothingOptions.SmoothAlpha = SmoothSpeed;
		double NonlinearT = FMathd::Pow(Smoothness, 2.0);
		// this is an empirically-determined hack that seems to work OK to normalize the smoothing result for variable vertex count...
		double ScaledPower = (NonlinearT / 50.0) * NumVerts;
		SmoothingOptions.SmoothPower = ScaledPower;
		SmoothingOptions.bUniform = false;
		SmoothingOptions.bUseImplicit = true;
		SmoothingOptions.NormalOffset = 0.0f;

		// ---- THE SILHOUETTE IS ALREADY FIXED, AND THERE IS NO KNOB FOR IT ----
		//
		// FOptions::BoundarySmoothAlpha and bSmoothBoundary look like they control this and are DEAD here:
		// FCotanSmoothingOp::Smooth reads SmoothPower, bUniform, NormalOffset and the weight map, nothing else.
		// (FIterativeSmoothingOp is the one that honours them.) A `BoundarySmoothAlpha = 0` line lived here for
		// years and did nothing -- do not put it back, and do not reason from it.
		//
		// It did nothing because the pin it was asking for is UNCONDITIONAL one layer down.
		// ConstructConstrainedMeshSmoother returns FBiHarmonicMeshSmoother ("Boundary vertices are fixed to
		// their input positions"), whose FVertexLinearization splits the mesh on Mesh.IsBoundaryVertex and
		// solves ONLY for the interior; AddConstraint drops anything outside that range outright --
		//     "Only add the constraint if the vertex is actually in the interior."
		// -- and CopyBoundaryPositions writes the rim back from the input verbatim. All three branches of
		// Smooth() go through it, so the road outline cannot move whatever is passed in.
		//
		// A weight map over the boundary was tried as a "Fix Boundary" option and is a no-op for exactly that
		// reason: those constraints are discarded before they reach the matrix. What is NOT available is the
		// opposite -- letting the outline move with the interior -- which needs a different smoother.
		//
		// The weight map DOES reach every interior vertex, which is what the seam limiting below rides on.

		// ---- SMOOTH THE SEAMS, NOT THE ROAD ----
		if (!SeamVIDs.IsEmpty())
		{
			SmoothingOptions.WeightMap = BuildSeamWeightMap(*this, SeamSmoothing.RadiusCm, SeamVIDs);
			SmoothingOptions.bUseWeightMap = true;
			SmoothingOptions.WeightMapMinMultiplier = 0.0f;

			// Above 10000 the op stops adding per-vertex constraints at all and runs an unconstrained deform,
			// which would drop the weight map -- and therefore the whole seam limiting -- SILENTLY, and only
			// on dense meshes, since the power scales with the vertex count. At that power a constraint is
			// worth 1e-4 anyway, so clamping to the threshold is the same smoothing with the limit intact.
			SmoothingOptions.SmoothPower = FMath::Min(ScaledPower, 10000.0);

			// HOW MUCH OF THE ROAD THE LIMIT ACTUALLY LEAVES ALONE -- without this the setting is a number with
			// no feedback, and the default (1000 cm) was picked by guesswork. Measured on a real junction it
			// covered essentially the whole scope: 526 seams with a 10 m halo over a 2882-vertex mesh leaves
			// nothing pinned, so "limited to the seams" was limiting nothing and the log said so in a way
			// nobody could read. Coverage is the number to tune against.
			int32 NumPinned = 0;
			int32 NumFullStrength = 0;
			for (float Value : SmoothingOptions.WeightMap->Values)
			{
				NumPinned += (Value <= 0.0f) ? 1 : 0;
				NumFullStrength += (Value >= 0.999f) ? 1 : 0;
			}
			UE_LOG(LogMetaRoad, Log,
				TEXT("MetaRoad build: smoothing limited to %d seam(s) + %.0f cm -- reaches %d of %d vertices ")
				TEXT("(%d at full strength, %d left exactly as authored)."),
				SeamVIDs.Num(), SeamSmoothing.RadiusCm, NumVerts - NumPinned, NumVerts, NumFullStrength, NumPinned);
			ROADOP_BAIL_IF_CANCELLED();
		}

		// Direct sparse LU. Measured, so nobody has to guess again: 0.1 ms at 57 vertices, 4.6 ms at 728,
		// 116.8 ms at 11633 -- superlinear, noticeable in a live preview on a big scope, and not a hot path.
		// Making it cheaper means another IMPLICIT solver (an iterative PCG biharmonic); an explicit filter
		// costs (R/h_min)^2 and cannot hold a uniform reach on a graded mesh, which is why one was reverted.
		const double SolveStartSeconds = FPlatformTime::Seconds();

		FCotanSmoothingOp SmoothingOp(&DynamicMesh, SmoothingOptions);
		SmoothingOp.CalculateResult(Progress);
		const double SolveMilliseconds = (FPlatformTime::Seconds() - SolveStartSeconds) * 1000.0;
		ROADOP_BAIL_IF_CANCELLED();

		auto SmoothedMesh = SmoothingOp.ExtractResult();
		if (SmoothedMesh && SmoothedMesh->VertexCount() == DynamicMesh.VertexCount())
		{
			// ---- WHAT THE SMOOTHING ACTUALLY MOVED, split by boundary vs interior ----
			//
			// DynamicMesh still holds the PRE-smoothing heights (FSmoothingOpBase works on its own copy and
			// never writes back), so the two are directly comparable here and nowhere else.
			//
			// The boundary figure must be ZERO: the solver assembles its matrix over interior vertices only
			// and copies the rim back from its input. It is measured rather than assumed because a non-zero
			// number would mean the road edge a user sees is NOT the mesh boundary -- a different bug from
			// the one it would look like.
			double MaxBoundaryDelta = 0.0;
			double MaxInteriorDelta = 0.0;
			int32 NumBoundary = 0;
			for (int VID = 0; VID < NumVerts; ++VID)
			{
				const double Delta = FMath::Abs(SmoothedMesh->GetVertexRef(VID).Z - DynamicMesh.GetVertex(VID).Z);
				if (DynamicMesh.IsBoundaryVertex(VID))
				{
					++NumBoundary;
					MaxBoundaryDelta = FMath::Max(MaxBoundaryDelta, Delta);
				}
				else
				{
					MaxInteriorDelta = FMath::Max(MaxInteriorDelta, Delta);
				}
			}
			UE_LOG(LogMetaRoad, Log,
				TEXT("MetaRoad build: smoothing moved interior Z by up to %.3f cm, outline Z by up to %.3f cm ")
				TEXT("(%d outline of %d vertices) in %.1f ms"),
				MaxInteriorDelta, MaxBoundaryDelta, NumBoundary, NumVerts, SolveMilliseconds);
			if (MaxBoundaryDelta > 0.01)
			{
				UE_LOG(LogMetaRoad, Warning,
					TEXT("MetaRoad build: the cotan solver moved an OUTLINE vertex by %.3f cm, which it is not ")
					TEXT("supposed to be able to do. Please report this."), MaxBoundaryDelta);
			}

			// Smoothed height, MINUS the gutter and PLUS the noise: both are authored on top of the resolved
			// surface, so they survive the filter instead of being averaged away by it. The two signs differ
			// because the fields do -- a gutter only lowers, noise goes both ways.
			for (int VID = 0; VID < NumVerts; ++VID)
			{
				Vertices3d[VID].Vertex.Z = SmoothedMesh->GetVertexRef(VID).Z
					- Vertices3d[VID].ProfileDrop + Vertices3d[VID].NoiseOffset;
			}
			bZWillChange = true;
			ROADOP_BAIL_IF_CANCELLED();
		}
		else
		{
			ResultInfo.AddWarning({ 0, LOCTEXT("CalculateResultFail_Smoothing", "FRoadTriangulationData: Can't smooth mesh") });
		}
	}

	// ========================== Set vertex normals ==========================
	// Normals come from the FINAL surface -- smoothing AND the edge profile. The mesh still holds the heights it
	// was built from: FSmoothingOpBase works on its own copy and never writes back, so the second
	// QuickComputeVertexNormals call this replaces was re-deriving the same normals from the unsmoothed mesh.
	if (bZWillChange)
	{
		for (int VID = 0; VID < NumVerts; ++VID)
		{
			DynamicMesh.SetVertex(VID, Vertices3d[VID].Vertex);
		}
		FMeshNormals::QuickComputeVertexNormals(DynamicMesh);
		ROADOP_BAIL_IF_CANCELLED();
	}

	for (int VID = 0; VID < NumVerts; ++VID)
	{
		auto Normal = DynamicMesh.GetVertexNormal(VID);
		Vertices3d[VID].Normal = FVector{ Normal.X, Normal.Y, Normal.Z };
	}
	ROADOP_BAIL_IF_CANCELLED();

	// ========================== Seam normals ==========================
	// The one place a scope boundary is still visible. Everything above computes a normal from THIS scope's
	// triangles, so a vertex on a joint with a road in another scope sees half the surface that is actually
	// there -- and the neighbour, computing the same way, sees the other half. Measured on a flat road meeting
	// a 10% grade: 5.7106 degrees apart, the whole grade change, with no averaging whatsoever.
	//
	// The fix is not a shared vertex -- the two vertices already stand at the same place to 0.000000 cm -- it
	// is a shared ANSWER, agreed on the game thread where both roads are reachable (FRoadExternalSeamFrame).
	//
	// A LIMIT WORTH KNOWING: the shared frame is one vector, sampled on the reference line, so it flattens
	// whatever CROSSFALL the cross-section gives the seam row. Making it vary across R would mean carrying
	// both roads' cross-sections through the joint, which is a much larger channel for a much smaller effect
	// -- a crossfall is a few degrees, and it is one vertex row before the normals interpolate back.
	SeamNormals.Reset();
	if (!Inputs.ExternalSeamFrames.IsEmpty())
	{
		for (const FRoadExternalSeamFrame& Frame : Inputs.ExternalSeamFrames)
		{
			const FVector3f SharedNormal(Frame.SharedUp);
			for (int VID = 0; VID < NumVerts; ++VID)
			{
				// BOUNDARY ONLY. A joint at the END of a spline puts the whole cross-section on the outline,
				// which is exactly the row whose shading breaks. A joint MID-spline (a lane ending at a
				// section boundary) has an interior row at that station, and forcing a normal along it would
				// paint a band across the middle of a road that has no seam there.
				if (!IsBoundaryVertex(VID))
				{
					continue;
				}
				bool bOnJoint = false;
				for (const TPair<const FProceduralPolygon*, FRoadVertexInfo>& It : Vertices3d[VID].Infos)
				{
					if (It.Key && It.Key->GetSplineIndexOrNone() == Frame.SplineIndex
						&& FMath::Abs(It.Value.Pos.SOffset - Frame.SOffset) <= SeamStationTolerance)
					{
						bOnJoint = true;
						break;
					}
				}
				if (bOnJoint)
				{
					SeamNormals.Add(VID, SharedNormal);
					Vertices3d[VID].Normal = Frame.SharedUp;
				}
			}
		}

		UE_LOG(LogMetaRoad, Log,
			TEXT("MetaRoad build: %d external seam joint(s) forced a shared normal on %d of %d vertices."),
			Inputs.ExternalSeamFrames.Num(), SeamNormals.Num(), NumVerts);
	}
	ROADOP_BAIL_IF_CANCELLED();

	// ========================== AABBTree ==========================
	if (bRebuildSpatial)
	{
		Spatial.Build(Vertices3d.View(), Triangles);
		ROADOP_BAIL_IF_CANCELLED();
	}

}

#undef LOCTEXT_NAMESPACE

