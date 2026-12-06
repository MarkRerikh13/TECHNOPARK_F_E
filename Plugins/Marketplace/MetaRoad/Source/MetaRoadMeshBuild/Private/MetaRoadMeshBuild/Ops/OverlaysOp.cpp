/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "RoadLayerOps.h"

#include "DynamicMesh/DynamicMesh3.h"
#include "DynamicMesh/DynamicMeshAttributeSet.h"

#include "MetaRoadMeshBuild/Utils/MeshUtils.h"
#include "MetaRoadMeshBuild/Utils/OpUtils.h"
#include "MetaRoadMeshBuild/RoadBuildCancel.h"
#include "MetaRoadMeshBuild/Polygon/RoadPolygonCommon.h" // FDensityUVFrame, ResolveUVDensity, WritePlanarDensityUVLayers
#include "RoadTriangulationSurfaceSource.h"
#include "Utils/RoadSurfaceStamp.h"
#include "MetaRoadModule.h"

#include "Algo/Reverse.h"

#define LOCTEXT_NAMESPACE "MetaRoadOverlaysOp"

namespace MetaRoad
{

namespace
{
	TArray<FVector2D> ToRing2D(const TArray<FVector>& Source)
	{
		TArray<FVector2D> Ring;
		Ring.Reserve(Source.Num());
		for (const FVector& P : Source)
		{
			Ring.Add(FVector2D(P));
		}
		return Ring;
	}

	/**
	 * THE ADAPTER'S REAL JOB, and forgetting it shipped stencils that came out solid.
	 *
	 * FRoadPolygonData's rings are winding-AGNOSTIC by documented design: in the arrangement they are nothing
	 * but constraints, and a hole's orientation is recovered topologically downstream, so no producer
	 * normalises one. FRoadCurvePolygon::SampleHoles2D hands back whatever the author drew on the canvas.
	 *
	 * FRoadSurfaceRegion is the opposite: outer counter-clockwise, holes clockwise, enforced by
	 * FGeneralPolygon2d::AddHole(bCheckOrientation = true). A same-wound hole there is REFUSED -- the polygon
	 * comes out solid exactly where the author drew a void, and the only trace is NumRefusedHoles, which is
	 * why it is reported below rather than dropped.
	 *
	 * The PCG node never had to do this: it forwards snapshot contours, which already carry that winding.
	 * This layer is the first caller to bridge the two conventions, so the bridge lives here.
	 */
	void EnsureWinding(TArray<FVector2D>& Ring, bool bCounterClockwise)
	{
		double Twice = 0.0;
		for (int32 i = 0, n = Ring.Num(); i < n; ++i)
		{
			const FVector2D& A = Ring[i];
			const FVector2D& B = Ring[(i + 1) % n];
			Twice += (A.X * B.Y) - (B.X * A.Y);
		}
		// A degenerate ring has no orientation to fix; the stamp rejects it on its own terms.
		if (Twice != 0.0 && ((Twice > 0.0) != bCounterClockwise))
		{
			Algo::Reverse(Ring);
		}
	}
}

void FOverlaysOp::CalculateResult(FProgressCancel* Progress)
{
	// EVERY EXIT BELOW SETS ResultInfo, and that is not bookkeeping. An op that returns with it still
	// InProgress has not FAILED -- so nothing is logged -- but it has no result either, so the layer never
	// completes and the whole build never publishes: on the first road that reached this op with nothing to
	// do, the road built fine and its snapshot was silently never committed.
	ResultInfo.Result = UE::Geometry::EGeometryResultType::InProgress;

	if (!BaseData.IsValid() || BaseData->ResultInfo.HasFailed())
	{
		ResultInfo.SetFailed(LOCTEXT("OverlayInputFailed", "FOverlaysOp: input data is failed"));
		return;
	}
	ROADOP_BAIL_IF_CANCELLED();

	// The build already decided this scope has no road to lay an overlay on and built those fills as Inlay
	// instead. They ARE the surface here, so every gate below would pass and stamp them onto themselves.
	if (BaseData->bOverlaysFellBackToInlay)
	{
		ResultInfo.SetSuccess();
		return;
	}

	// ---------------------------------------------------------------------------------------------------
	// The input: fills that were deliberately kept OUT of the arrangement.
	//
	// Read from SurfacePolygons and not from Polygons, because there IS no FProceduralPolygon for these --
	// that is the whole of what Overlay means. SurfacePolygons is the working list, so it carries the
	// Polygon lane attribute's derived fills too, not only the gathered ones.
	// ---------------------------------------------------------------------------------------------------
	TArray<int32> FillIndices;
	TArray<FRoadSurfaceRegion> Regions;

	for (int32 Index = 0; Index < BaseData->SurfacePolygons.Num(); ++Index)
	{
		const FRoadPolygonData& Fill = BaseData->SurfacePolygons[Index];
		if (Fill.SurfaceMode != ERoadSurfaceMode::Overlay || Fill.Vertices.Num() < 3)
		{
			continue;
		}

		FRoadSurfaceRegion Region;
		Region.Outer = ToRing2D(Fill.Vertices);
		EnsureWinding(Region.Outer, /*bCounterClockwise=*/true);

		for (const FRoadPolygonRing& Hole : Fill.Holes)
		{
			if (Hole.Vertices.Num() < 3)
			{
				continue;
			}
			TArray<FVector2D>& Ring = Region.Holes.AddDefaulted_GetRef();
			Ring = ToRing2D(Hole.Vertices);
			EnsureWinding(Ring, /*bCounterClockwise=*/false);
		}

		FillIndices.Add(Index);
		Regions.Add(MoveTemp(Region));
	}

	ResultNumRegions = Regions.Num();
	if (Regions.IsEmpty())
	{
		// The ordinary case on most roads: nothing is authored as an overlay, so the layer is empty and that
		// is a SUCCESS, not an absence of an answer.
		ResultInfo.SetSuccess();
		return;
	}
	ROADOP_BAIL_IF_CANCELLED();

	// MagneticSpans are meaningless in this mode and must not be silently ignored: a span asks the build to
	// follow real arrangement geometry, and an Overlay fill never enters the arrangement to find any. Said
	// once per build rather than per fill.
	{
		int32 NumWithSpans = 0;
		for (const int32 Index : FillIndices)
		{
			NumWithSpans += BaseData->SurfacePolygons[Index].MagneticSpans.IsEmpty() ? 0 : 1;
		}
		if (NumWithSpans > 0)
		{
			ResultInfo.AddWarning({ 0, FText::Format(
				LOCTEXT("OverlayMagneticSpansIgnored",
					"{0} overlay fill(s) carry magnetic spans, which do nothing in Overlay mode -- the fill is "
					"stamped onto the finished surface and never enters the arrangement there is anything to "
					"magnetize to. Set Surface Mode to Inlay on those fills if the exact follow matters."),
				FText::AsNumber(NumWithSpans)) });
		}
	}

	const FRoadTriangulationSurfaceSource Surface(*BaseData, Params.IslandZoneType);
	if (!Surface.HasSurface())
	{
		ResultInfo.AddWarning({ 0, LOCTEXT("OverlayNoSurface",
			"The road has no rendered surface, so overlay fills have nothing to be stamped onto and none were "
			"built.") });
		ResultInfo.SetSuccess();
		return;
	}
	ROADOP_BAIL_IF_CANCELLED();

	FRoadSurfaceStampOptions Options;
	Options.OverlapMode = Params.OverlapMode;
	Options.ZOffsetCm = Params.ZOffset;
	Options.ZoneTypeFilter = Params.ZoneTypeFilter;
	// The deck gate is the PROJECTOR's problem, not this one: inside a build every triangle belongs to this
	// scope, and a scope is a single road network the author chose to build together. A multi-level crossing
	// is split into sub-groups (the product says so), which makes it two builds and two surfaces.
	Options.bUseReferenceZ = false;

	FRoadSurfacePatchMesh Patch;
	MetaRoad::StampRegionsOnRoadSurface(Surface, Regions, Options, Patch);

	ResultRequestedAreaCm2 = Patch.RequestedAreaCm2;
	ResultAreaCm2 = Patch.AreaCm2;

	// Winding is normalised above, so a refusal left here is a hole the stamp could not use for a reason of
	// its own -- not contained by its outer ring, or degenerate. It must not be silent either way: the fill
	// is then SOLID where the author drew a void, and nothing else in the mesh says so.
	if (Patch.NumRefusedHoles > 0)
	{
		ResultInfo.AddWarning({ 0, FText::Format(
			LOCTEXT("OverlayHolesRefused",
				"{0} hole(s) in overlay fills could not be cut and those fills are solid there. A hole must lie "
				"entirely inside its own outline and have at least three distinct points."),
			FText::AsNumber(Patch.NumRefusedHoles)) });
	}

	if (Patch.IsEmpty())
	{
		// Not an error: a road whose markings all sit off the paved area is a road the author has to look at,
		// and the count is what says so. Silence here reads as the layer being broken.
		ResultInfo.AddWarning({ 0, FText::Format(
			LOCTEXT("OverlayNothingLanded",
				"None of the {0} overlay fill(s) landed on the road surface. They are probably off the paved "
				"area, or the Zone Type Filter excludes the ground under them."),
			FText::AsNumber(ResultNumRegions)) });
		ResultInfo.SetSuccess();
		return;
	}
	ROADOP_BAIL_IF_CANCELLED();

	// ---------------------------------------------------------------------------------------------------
	// The mesh.
	//
	// THREE UV LAYERS and the fills' own planar density mapping, deliberately: an Overlay fill must look
	// EXACTLY as it did while it was part of the road surface, and WritePlanarDensityUVLayers is the same
	// call FProceduralPolygon_Simple::SetUVLayers makes. Anything cleverer here -- the stamp also hands back
	// a 0..1 patch UV and a distance to the fill's own border -- would change the appearance of every
	// existing marking on the day this shipped, so those channels are left for a feature that asks for them.
	// ---------------------------------------------------------------------------------------------------
	FDynamicMesh3& Mesh = *ResultMesh;
	MeshUtils::EnableDefaultAttributes(Mesh, /*normals*/true, /*colors*/true, /*matIDs*/true,
		/*triangleGroups*/false, /*NumUVs*/3);

	OpUtils::FMaterialSlotMap MaterialSlotMap{};

	// Under Union the stamp MERGES overlapping regions, so a triangle no longer belongs to one input fill and
	// TriangleRegion indexes the merged list instead. There is then no per-fill zone to resolve; the first
	// Overlay fill's is used for all of them, and said out loud rather than discovered by looking at a mesh
	// painted with somebody else's material.
	const bool bRegionsAreInputs = (Params.OverlapMode != ERoadSurfaceOverlapMode::Union);
	if (!bRegionsAreInputs && FillIndices.Num() > 1)
	{
		ResultInfo.AddWarning({ 0, LOCTEXT("OverlayUnionSharesOneMaterial",
			"Overlap Mode is Union, which merges overlapping overlays into one piece -- so they cannot keep "
			"separate materials. Every overlay takes the first fill's Road Zone. Use Cut to keep them apart.") });
	}

	auto FillFor = [this, &FillIndices, bRegionsAreInputs](int32 RegionIndex) -> const FRoadPolygonData&
	{
		const int32 Which = (bRegionsAreInputs && FillIndices.IsValidIndex(RegionIndex)) ? FillIndices[RegionIndex] : FillIndices[0];
		return BaseData->SurfacePolygons[Which];
	};

	// One UV frame per FILL, built exactly as the fill polygon built its own: the shape's own 2D centre and
	// the density its zone resolves. Cached because it is per fill, not per triangle.
	TArray<FDensityUVFrame> Frames;
	Frames.Reserve(FillIndices.Num());
	for (const int32 Index : FillIndices)
	{
		const FRoadPolygonData& Fill = BaseData->SurfacePolygons[Index];

		FBox2D Bounds(ForceInit);
		for (const FVector& P : Fill.Vertices)
		{
			Bounds += FVector2D(P);
		}
		const FVector2D Centre = Bounds.bIsValid ? Bounds.GetCenter() : FVector2D::ZeroVector;

		Frames.Emplace(Fill.Texture,
			ResolveUVDensity(Fill.RoadZone, BaseData->Params.DefaultUVDensity),
			UE::Math::TVector2<double>(Centre.X, Centre.Y));
	}

	TArray<int32> VertexMap;
	VertexMap.Init(INDEX_NONE, Patch.Positions.Num());

	TSet<int32> LandedRegions;

	for (int32 t = 0; t < Patch.Triangles.Num(); ++t)
	{
		const FIntVector& Tri = Patch.Triangles[t];
		const int32 RegionIndex = Patch.TriangleRegion.IsValidIndex(t) ? Patch.TriangleRegion[t] : 0;

		int32 Local[3];
		for (int32 k = 0; k < 3; ++k)
		{
			const int32 SourceIndex = Tri[k];
			if (!Patch.Positions.IsValidIndex(SourceIndex))
			{
				Local[k] = INDEX_NONE;
				break;
			}
			if (VertexMap[SourceIndex] == INDEX_NONE)
			{
				VertexMap[SourceIndex] = Mesh.AppendVertex(
					ResultTransform.InverseTransformPosition(Patch.Positions[SourceIndex]));
			}
			Local[k] = VertexMap[SourceIndex];
		}
		if (Local[0] == INDEX_NONE || Local[1] == INDEX_NONE || Local[2] == INDEX_NONE)
		{
			continue;
		}

		const int32 TID = Mesh.AppendTriangle(Local[0], Local[1], Local[2]);
		if (TID < 0)
		{
			continue;
		}

		const FRoadPolygonData& Fill = FillFor(RegionIndex);
		LandedRegions.Add(RegionIndex);

		Mesh.Attributes()->GetMaterialID()->SetValue(TID, MaterialSlotMap.AddMaterial(Fill.RoadZone));

		// The SAME mapping the fill had as part of the surface — see the note above.
		const int32 FrameIndex = (bRegionsAreInputs && Frames.IsValidIndex(RegionIndex)) ? RegionIndex : 0;
		WritePlanarDensityUVLayers(Mesh, TID, Frames[FrameIndex],
			Patch.Positions[Tri[0]], Patch.Positions[Tri[1]], Patch.Positions[Tri[2]]);
	}

	ResultNumRegionsLanded = LandedRegions.Num();

	ROADOP_BAIL_IF_CANCELLED();

	MeshUtils::RecomputeNormals(Mesh);

	ResultMaterialSlots = MaterialSlotMap.GetSlots();

	UE_LOG(LogMetaRoad, Verbose,
		TEXT("MetaRoad build: overlays -- %d fill(s), %d landed, %.0f of %.0f cm2 laid, %d verts / %d tris"),
		ResultNumRegions, ResultNumRegionsLanded, ResultAreaCm2, ResultRequestedAreaCm2,
		Mesh.VertexCount(), Mesh.TriangleCount());

	ResultInfo.SetSuccess();
}

} // namespace MetaRoad

#undef LOCTEXT_NAMESPACE
