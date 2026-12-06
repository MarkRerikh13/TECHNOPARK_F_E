/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "RoadLayerOps.h"
#include "MetaRoadMeshBuild/RoadBuildCancel.h"
#include "RoadSurfaceAssembly.h"
#include "RoadRegionUtils.h"
#include "DynamicMesh/MeshNormals.h"
#include "MetaRoadMeshBuild/Utils/MeshUtils.h"

#define LOCTEXT_NAMESPACE "SidewalksOp"

using namespace MetaRoad;

void FSidewalksOp::CalculateResult(FProgressCancel* Progress)
{


	ResultInfo.Result = EGeometryResultType::InProgress;

	if (!BaseData || BaseData->ResultInfo.HasFailed())
	{
		ResultInfo.SetFailed(LOCTEXT("CalculateResultFail_Input", "FSidewalksOp: input data is failed"));
		return;
	}

	// The sidewalk regions, by the rule that lives in ONE place. FDriveSurfaceOp already read it from there;
	// this op used to re-implement the same predicate and sort inline.
	const TArray<const FProceduralPolygon*> LanesPolySorted =
		RegionUtils::GatherSurfacePolygonsSorted<FRoadZoneSidewalk>(*BaseData);

	// The early-out this op never had. Without a single sidewalk region there is nothing to insert, yet the
	// vertex copy below is over the DENSIFIED graph -- so the cost of producing an empty mesh grew with
	// TargetEdgeLength. (A commented-out block used to sit here attempting this, still testing FRoadZoneDriving
	// because it was copied from the drive-surface op; it was removed rather than corrected in place.)
	if (LanesPolySorted.IsEmpty())
	{
		ResultInfo.SetSuccess();
		return;
	}

	MeshUtils::EnableDefaultAttributes(*ResultMesh, true, true, true, true, 3);

	// ========================== Copy all vertices from Graph to DynamicMesh ==========================
	SurfaceAssembly::AppendBaseVertices(*ResultMesh, *BaseData, ResultTransform,
		[this](int32 VID) -> double
		{
			const FArrangementVertex3d& Vertex3d = BaseData->Vertices3d[VID];

			double HeightOffset = 0;
			for (auto& [Poly, Info] : Vertex3d.Infos)
			{
				HeightOffset = FMath::Max(HeightOffset, Info.HeightOffset);
			}
			// A closed-ring curb cut lives in the per-VERTEX HeightScale rather than in one polygon's
			// HeightOffset, precisely so this Max cannot cancel it where the ring coincides with another
			// sidewalk polygon at full height. 1.0 everywhere no ring cut applies (incl. the whole lane path).
			return HeightOffset * Vertex3d.HeightScale;
		});

	ROADOP_BAIL_IF_CANCELLED();

	// ========================== Create Mesh ==========================

	auto* ColorOverlay = ResultMesh->Attributes()->PrimaryColors();
	OpUtils::FMaterialSlotMap MaterialSlotMap{};

	for (auto& Poly : LanesPolySorted)
	{
		for (auto& TID : Poly->TrianglesIDs)
		{
			if (!SurfaceAssembly::InsertClaimedTriangle(*ResultMesh, *BaseData, *Poly, TID, MaterialSlotMap))
			{
				continue; // a higher-priority region already owns it
			}

			ColorOverlay->SetTriangle(TID, FIndex3i{
				ColorOverlay->AppendElement(FVector4f(1.0, 1.0, 1.0, 1.0)),
				ColorOverlay->AppendElement(FVector4f(1.0, 1.0, 1.0, 1.0)),
				ColorOverlay->AppendElement(FVector4f(1.0, 1.0, 1.0, 1.0))
			});

			if (BaseData->Params.bSplitBySections && BaseData->Inputs.Splines.Num() == 1 && Poly->GetType() == ERoadPolygonType::RoadLane)
			{
				const auto* LanePoly = static_cast<const FProceduralPolygon_RoadLane*>(Poly);
				ResultMesh->SetTriangleGroup(TID, LanePoly->GetSectionIndex());
			}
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

	// ========================== Resolve materials slot name ==========================
	ResultMaterialSlots = MaterialSlotMap.GetSlots();
	ROADOP_BAIL_IF_CANCELLED();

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
