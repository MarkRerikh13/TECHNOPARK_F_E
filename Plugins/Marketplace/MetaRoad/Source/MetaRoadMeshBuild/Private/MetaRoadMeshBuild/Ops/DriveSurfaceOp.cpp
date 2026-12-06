/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "RoadLayerOps.h"
#include "MetaRoadMeshBuild/RoadBuildCancel.h"
#include "RoadSurfaceAssembly.h"
#include "DynamicMesh/MeshNormals.h"
#include "MetaRoadMeshBuild/Utils/MeshUtils.h"
#include "RoadRegionUtils.h"    // the surface-region selection rule, shared with the edge-profile builder
#include "RoadVertexMaskField.h" // the two vertex-colour masks


#define LOCTEXT_NAMESPACE "DriveSurfaceOp"

using namespace MetaRoad;

// --------------------------------------------------------------------------------------------------------------------------------
void FDriveSurfaceOp::CalculateResult(FProgressCancel* Progress)
{

	ResultInfo.Result = EGeometryResultType::InProgress;

	if (!BaseData || BaseData->ResultInfo.HasFailed())
	{
		ResultInfo.SetFailed(LOCTEXT("CalculateResultFail_Input", "FDriveSurfaceOp: input data is failed"));
		return;
	}

	bool bSurfaceIsPresent = false;
	for (auto& Poly : BaseData->Polygons)
	{
		if (Poly->GetRoadZone().GetPtr<FRoadZoneDriving>())
		{
			bSurfaceIsPresent = true;
			break;
		}
	}

	if (!bSurfaceIsPresent)
	{
		ResultInfo.SetSuccess();
		return;
	}

	//~ The graph is no longer read here: the colour masks walk TRIANGLE edges, not graph edges (an interior
	//~ Delaunay edge exists only in Data.Triangles, and a refinement vertex has no graph edges at all).
	MeshUtils::EnableDefaultAttributes(*ResultMesh, true, true, true, true, 3);

	// ========================== GetFilledsIslandTri ==========================
	TArray<int> FilledsIslandTri = RegionUtils::GetFilledIslandTriangles(*BaseData, FRoadZoneDriving::StaticStruct());
	ROADOP_BAIL_IF_CANCELLED();

	// ========================== Copy all vertices from Graph to DynamicMesh ==========================
	SurfaceAssembly::AppendBaseVertices(*ResultMesh, *BaseData, ResultTransform);

	ROADOP_BAIL_IF_CANCELLED();

	

	// ========================== Create sorted LanesPoly by MaterialPriority ==========================
	// Shared with the edge-profile builder: if the two ever selected different polygons, the profile would
	// lower edges this surface does not have. (The old inline version also down-cast every match to
	// FProceduralPolygon_RoadLane, which is wrong for a loop island or a Simple fill carrying a driving zone;
	// nothing read the result as a lane, so it was benign, but the helper does not do it.)
	TArray<const FProceduralPolygon*> LanesPolySorted = RegionUtils::GatherSurfacePolygonsSorted<FRoadZoneDriving>(*BaseData);

	// ========================== The two vertex-colour masks ==========================
	//
	// Both are GEODESIC DISTANCE FIELDS over the surface, seeded where the generated UVs actually stop being
	// continuous -- see Ops/RoadVertexMaskField.h for the seed sets and for what this replaced.
	//
	// The rut mask (UV0) and the patch mask (UV1) subscribe to different sources and fade over different
	// distances, because the two UV channels break in different places: UV0 restarts per LANE and is replaced
	// wholesale inside every planar fill, while UV1 runs across the whole road and restarts per SPLINE.

	TArray<double> RutMask;
	TArray<double> PatchMask;
	RutMask.Init(0.0, BaseData->Vertices3d.Num());
	PatchMask.Init(0.0, BaseData->Vertices3d.Num());

	if (Rut.bCompute || Patch.bCompute)
	{
		// Built once and asked twice: the seeds are shared, only the source subscription and the fade distance
		// differ between the two masks.
		FRoadVertexMaskField::FSeedParams SeedParams;
		SeedParams.LaneWidthMin = Rut.LaneWidthMin;
		SeedParams.LaneWidthMax = Rut.LaneWidthMax;
		SeedParams.LaneWidthFalloff = Rut.LaneWidthFalloff;
		SeedParams.SeamExtent = Rut.SeamExtent;
		const FRoadVertexMaskField Field(*BaseData, LanesPolySorted, FilledsIslandTri, SeedParams);
		ROADOP_BAIL_IF_CANCELLED();

		FRoadVertexMaskField::FSourceStrengths Strengths;
		Strengths.RoadEdge = Rut.RoadEdgeStrength;
		Strengths.PlanarFill = PlanarFillMaskStrength;
		// The flag is what turns the source on; the strength only says how deep. Collapsed to a weight HERE, at
		// the boundary with the field, so the rule unit still sees one number and knows nothing of the switch.
		Strengths.JunctionInterior = Rut.bMaskJunctionInterior ? Rut.JunctionInteriorStrength : 0.0f;
		Strengths.SeamIgnoreBelow = Rut.SeamIgnoreBelow;
		Strengths.SeamFullAbove = Rut.SeamFullAbove;

		// FMath::Max(1.0, ...) is what retires the old radius's `> KINDA_SMALL_NUMBER` magic zero with no
		// migration: a road saved at 0 gets a 1 cm fade, i.e. a hard mask -- exactly what 0 used to mean.
		if (Rut.bCompute)
		{
			Field.ComputeMask(RutMaskSources, FMath::Max(1.0, Rut.SmoothRadius), Strengths, RutMask);
			ROADOP_BAIL_IF_CANCELLED();

			// The junction interior lands in the SAME mask and is asked for separately, because it fades over a
			// radius of its own -- see ERoadMaskSource::JunctionInterior for why that is exact rather than an
			// approximation: the mask is a max over seeds, so max-of-two-fields IS one field with per-seed radii.
			//
			// Skipped entirely while the source is off, which is the default, so a road that does not use this
			// pays nothing and hashes byte for byte as before.
			if (Rut.bMaskJunctionInterior)
			{
				TArray<double> IslandMask;
				Field.ComputeMask(ERoadMaskSource::JunctionInterior,
					FMath::Max(1.0, Rut.JunctionInteriorFadeRadius), Strengths, IslandMask);
				ROADOP_BAIL_IF_CANCELLED();

				for (int32 VID = 0; VID < RutMask.Num(); ++VID)
				{
					RutMask[VID] = FMath::Max(RutMask[VID], IslandMask[VID]);
				}
			}
		}
		if (Patch.bCompute)
		{
			// RoadEdge is not in PatchMaskSources at all -- a repair belongs AT the kerb -- so its strength is
			// inert here and passing the same struct cannot leak it in.
			Field.ComputeMask(PatchMaskSources, FMath::Max(1.0, Patch.SmoothRadius), Strengths, PatchMask);
			ROADOP_BAIL_IF_CANCELLED();
		}
	}


	// ========================== Create Mesh ==========================
	auto* ColorOverlay = ResultMesh->Attributes()->PrimaryColors();

	OpUtils::FMaterialSlotMap MaterialSlotMap{};
	// FIRST, and that is load-bearing: island triangles below never call SetValue, so they inherit the overlay's
	// default material id of 0 -- which is this one only because nothing else has been added yet. Moving this
	// line below the main loop repaints every island.
	//
	// AND ONLY WHEN THERE ARE ISLANDS. It used to be unconditional, which was free while IslandZoneType
	// defaulted to Driving -- the lanes claimed that same slot a moment later. Now that the interior has a type
	// of its own (Undirected), an unconditional add gives every island-free road an extra, empty slot.
	if (!FilledsIslandTri.IsEmpty())
	{
		MaterialSlotMap.AddMaterial(IslandZoneType);

		// The type can be cleared in Project Settings after a road was authored against it, and a slot with no
		// material is a junction interior that renders as the default grey -- plausible enough to be blamed on
		// the material rather than on the setting. Say so once. (Same shape as FCurbsOp's null-profile warning.)
		if (!IslandZoneType.IsValid())
		{
			ResultInfo.AddWarning({ 0, FText::Format(
				LOCTEXT("CalculateResultWarning_IslandZoneType",
					"The junction interior names Road Zone Type '{0}', which is not registered in Project Settings -- it will render with no material."),
				FText::FromName(IslandZoneType.GetName())) });
		}
	}

	const int32 RutComponent = static_cast<int32>(Rut.Component);
	const int32 PatchComponent = static_cast<int32>(Patch.Component);

	// ONE spelling of the colour, used by the claimed-triangle loop AND by the island loop below.
	//
	// The islands used to write the raw alpha as greyscale (a,a,a,1) instead of going through the palette. Under
	// the old White/Black pair that was INVERTED against the lanes -- Lerp(1,0,a) = 1-a -- and agreed with them
	// only at the single value 0.5 that islands happened to seed at, which is the only reason it was never
	// noticed. That loop also sat OUTSIDE the mask block, so switching the mask off painted every junction eye
	// pure BLACK while the lanes around it went white, flatly contradicting the property's own tooltip.
	//
	// NO CONVERSION ANYWHERE: every value here is already linear. The mesh converter's linear-to-sRGB and the
	// static-mesh builder's sRGB-to-linear cancel, so what is written is what the material reads. That is why
	// the mask values are floats and the base is an FLinearColor -- routing either through an FColor would
	// sRGB-decode it (128 arriving as 0.216 instead of 0.502), which is exactly what the old two-colour pair did.
	//
	// The two masks are applied AFTER the base and in a fixed order, so they cannot both own a component --
	// URoadSurfaceToolProperties::PostEditChangeProperty is what keeps them apart in the first place.
	auto MakeVertexColor = [&](int VID) -> FVector4f
	{
		FLinearColor C = BaseVertexColor;
		if (Rut.bCompute)
		{
			C.Component(RutComponent) =
				FMath::Lerp(Rut.Value, Rut.AtSeam, static_cast<float>(RutMask[VID]));
		}
		if (Patch.bCompute)
		{
			C.Component(PatchComponent) =
				FMath::Lerp(Patch.Value, Patch.AtSeam, static_cast<float>(PatchMask[VID]));
		}
		return FVector4f(C.R, C.G, C.B, C.A);
	};

	const int MAX_SECTIONS = 1024;
	const int MAX_SPLINES = 1024;

	for (auto& Poly : LanesPolySorted)
	{
		for (int TID : Poly->TrianglesIDs)
		{
			if (!SurfaceAssembly::InsertClaimedTriangle(*ResultMesh, *BaseData, *Poly, TID, MaterialSlotMap))
			{
				continue; // a higher-priority region already owns it
			}

			const FIndex3i& T = BaseData->Triangles[TID];

			ColorOverlay->SetTriangle(TID, FIndex3i{
				ColorOverlay->AppendElement(MakeVertexColor(T.A)),
				ColorOverlay->AppendElement(MakeVertexColor(T.B)),
				ColorOverlay->AppendElement(MakeVertexColor(T.C)),
			});

			if (BaseData->Params.bSplitBySections)
			{
				int GroupID = Poly->GetObjectIndex() * MAX_SECTIONS;
				if (Poly->GetType() == ERoadPolygonType::RoadLane)
				{
					auto* LanePoly = static_cast<const FProceduralPolygon_RoadLane*>(Poly);
					GroupID += LanePoly->GetSectionIndex();
				}
				ResultMesh->SetTriangleGroup(TID, GroupID);
			}
		}

		ROADOP_BAIL_IF_CANCELLED();
	}

	// Resolve materials slot name
	ResultMaterialSlots = MaterialSlotMap.GetSlots();

	ROADOP_BAIL_IF_CANCELLED();

	// ========================== Fill the "islands" triangles ==========================
	
	for (int TID : FilledsIslandTri)
	{
		auto& T = BaseData->Triangles[TID];
		ResultMesh->InsertTriangle(TID, T);

		// THE SAME writer as the lanes above -- see MakeVertexColor for the two defects this closes. With both
		// masks off the lambda is a constant BaseVertexColor, which is what "the mask is flat" has always
		// claimed and never delivered here.
		ColorOverlay->SetTriangle(TID, FIndex3i{
			ColorOverlay->AppendElement(MakeVertexColor(T.A)),
			ColorOverlay->AppendElement(MakeVertexColor(T.B)),
			ColorOverlay->AppendElement(MakeVertexColor(T.C)),
		});
	}
	ROADOP_BAIL_IF_CANCELLED();

	// ========================== UVs for the "islands" ==========================
	// These triangles belong to NO polygon, so nothing wrote their UV layers at all and every island vertex came
	// out at (0,0): a single texel of the asphalt stretched across the whole gap.
	//
	// SHARED with FDecalsOp, which lifts a copy of these same triangles into the decal mesh -- see
	// RegionUtils::WriteIslandUVs for why the mapping lives there rather than here. The section decomposition
	// it computes is handed back because the group ids below number from it; it used to be computed here and
	// only under bSplitBySections.
	const TArray<int32> IslandSections =
		RegionUtils::WriteIslandUVs(*ResultMesh, *BaseData, FilledsIslandTri, IslandZoneType);
	ROADOP_BAIL_IF_CANCELLED();

	// ========================== Compute groups for Islands ==========================
	if (BaseData->Params.bSplitBySections)
	{
		for (int i = 0; i < FilledsIslandTri.Num(); ++i)
		{
			int TID = FilledsIslandTri[i];
			int GroupID = IslandSections[i] + MAX_SPLINES * MAX_SECTIONS + 1;
			ResultMesh->SetTriangleGroup(TID, GroupID);
		}
		ROADOP_BAIL_IF_CANCELLED();
	}

	// ========================== Split groups by mesh sections ==========================
	if (BaseData->Params.bSplitBySections)
	{
		MeshUtils::SplitMeshGroupsBySections(*ResultMesh);
		ROADOP_BAIL_IF_CANCELLED();
	}

	// ========================== Merge groups by arias ==========================
	if (BaseData->Params.bSplitBySections && BaseData->Params.MergeSectionsAreaThreshold > 0)
	{
		// TODO: instead of grouping "by area" make a grouping under the length of the common line
		MeshUtils::MergeGroupByArea(*ResultMesh, BaseData->Params.MergeSectionsAreaThreshold);
		ROADOP_BAIL_IF_CANCELLED();
	}

	// ========================== Compact mesh ==========================
	ResultMesh->CompactInPlace();
	ROADOP_BAIL_IF_CANCELLED();

	// ========================== Compute Normals ==========================
	// The seam map is safe here: this op inserts base triangles by their raw FIndex3i, so a mesh vertex id IS
	// an arrangement VID.
	MeshUtils::RecomputeNormals(*ResultMesh, &BaseData->SeamNormals);

	ResultInfo.SetSuccess();

}

#undef LOCTEXT_NAMESPACE
