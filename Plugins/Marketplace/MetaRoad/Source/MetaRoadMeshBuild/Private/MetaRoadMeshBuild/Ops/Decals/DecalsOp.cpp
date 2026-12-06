/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "MetaRoadMeshBuild/Ops/RoadLayerOps.h"
#include "Materials/MaterialInterface.h"
#include "MetaRoadMeshBuild/RoadBuildCancel.h"
#include "DecalClaimTable.h"
#include "DecalColorField.h"
#include "DecalCutSelection.h"
#include "DecalEndKinship.h"
#include "DecalOverlapStats.h"
#include "DecalReport.h"
#include "MetaRoadMeshBuild/Ops/RoadRegionUtils.h"
#include "MetaRoadMeshBuild/ProceduralPolygon.h"
#include "Algo/AnyOf.h"
#include "DynamicMesh/MeshNormals.h"
#include "MetaRoadModule.h" // LogMetaRoad -- the overdraw report
#include "MetaRoadSettings.h"
#include "MetaRoadMeshBuild/Utils/MeshUtils.h"

#define LOCTEXT_NAMESPACE "DecalsOp"

using namespace MetaRoad;


namespace
{
/**
 * One submesh over the junction interior -- the filled gaps no polygon claims -- lifted like every other decal.
 *
 * Vertices are appended on demand, as in the per-polygon submeshes: a vertex no triangle references stays live
 * through CompactInPlace and AppendMesh, so only the vertices of emitted triangles enter the mesh. [D17]
 *
 * @return false when nothing was emitted, so the caller can skip appending an empty mesh
 */
bool BuildInteriorSubmesh(FDynamicMesh3& OutMesh, const FRoadTriangulationData& Data, const TArray<int>& IslandTIDs,
                          const FTransformSRT3d& ResultTransform, double DecalOffset, int32 MaterialSlot,
                          const FRoadZoneType& ZoneType, TFunctionRef<FVector4f(const FProceduralPolygon*, int32, int32)> ColorFn)
{
	MeshUtils::EnableDefaultAttributes(OutMesh, true, true, true, true, 2);

	TMap<int32, int32> VIDToLocal;
	VIDToLocal.Reserve(IslandTIDs.Num() * 2);
	auto LocalVertex = [&](int32 VID)
	{
		if (const int32* Found = VIDToLocal.Find(VID))
		{
			return *Found;
		}
		const FArrangementVertex3d& Vertex3d = Data.Vertices3d[VID];
		const int32 NewVID = OutMesh.AppendVertex(
			ResultTransform.InverseTransformPosition(Vertex3d.Vertex + Vertex3d.Normal * DecalOffset));
		VIDToLocal.Add(VID, NewVID);
		return NewVID;
	};

	auto* MaterialID = OutMesh.Attributes()->GetMaterialID();
	auto* ColorOverlay = OutMesh.Attributes()->PrimaryColors();

	for (int32 TID : IslandTIDs)
	{
		const FIndex3i& T = Data.Triangles[TID];
		const EMeshResult Res = OutMesh.InsertTriangle(TID, FIndex3i(LocalVertex(T.A), LocalVertex(T.B), LocalVertex(T.C)));
		check(Res == EMeshResult::Ok);

		MaterialID->SetValue(TID, MaterialSlot);

		// The same mask the lane submeshes carry, through the same writer: a share of 1 at every corner. [D12]
		ColorOverlay->SetTriangle(TID, FIndex3i{
			ColorOverlay->AppendElement(ColorFn(nullptr, TID, T.A)),
			ColorOverlay->AppendElement(ColorFn(nullptr, TID, T.B)),
			ColorOverlay->AppendElement(ColorFn(nullptr, TID, T.C))
		});
	}

	if (OutMesh.TriangleCount() == 0)
	{
		return false;
	}

	// The one mapping, shared with the drive surface: both layers emit these same triangles, and a second
	// spelling here would texture one junction two ways. Before CompactInPlace, which renumbers the TIDs it keys on.
	RegionUtils::WriteIslandUVs(OutMesh, Data, IslandTIDs, ZoneType);

	OutMesh.CompactInPlace();
	MeshUtils::RecomputeNormals(OutMesh);
	return true;
}
}

void FDecalsOp::CalculateResult(FProgressCancel* Progress)
{

	ResultInfo.Result = EGeometryResultType::InProgress;

	if (!BaseData || BaseData->ResultInfo.HasFailed())
	{
		ResultInfo.SetFailed(LOCTEXT("CalculateResultFail_Input", "FDecalsOp: input data is failed"));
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

	MeshUtils::EnableDefaultAttributes(*ResultMesh, true, true, true, true, 2);

	const TMap<FName, FRoadZoneTypeDetails>& RoadZoneTypes = GetDefault<UMetaRoadSettings>()->RoadZoneTypes;

	// ========================== Create Mesh ==========================

	OpUtils::FMaterialSlotMap MaterialSlotMap{};

	// Does this zone type contribute a decal at all? Asked per triangle -- the RoadZone attribute varies ZoneType
	// along S, so a lane may carry decals on only part of its length -- and by the junction interior, which has
	// a zone type and no FRoadZone, since it belongs to no polygon.
	auto HasDecalMaterial = [&RoadZoneTypes, this](const FRoadZoneType& Type)
	{
		if (Type.IsValid())
		{
#if WITH_EDITORONLY_DATA
			// Zone-type default materials are editor data; a cooked build only has the override map below.
			if (auto* Profile = RoadZoneTypes.Find(Type.GetName()))
			{
				if (IsValid(Profile->DecalMaterial))
				{
					return true;
				}
			}
#endif
		}
		return Params.OverrideMaterialZones.Contains(Type);
	};

	auto ResolveDecalProfile = [&HasDecalMaterial](const TInstancedStruct<FRoadZone>& Zone) -> FRoadZoneType
	{
		const FRoadZone* ZonePtr = Zone.GetPtr<FRoadZone>();
		if (!ZonePtr)
		{
			return FRoadZoneType{};
		}
		return HasDecalMaterial(ZonePtr->ZoneType) ? ZonePtr->ZoneType : FRoadZoneType{};
	};

	TArray<const TInstancedStruct<FRoadZone>*> DistinctZones;

	// ========================== The overlap share ==========================
	//
	// Each decal draws 1/N of its strength where N decals cover the same ground, so N coincident copies composite
	// back to one decal. What counts towards N -- rut coincidence, the cut, kinship at the ends -- is the rule
	// FDecalColorField::Share (DecalColorField.h); MetaRoad.Decal.OverlapBudget pins it.




	// The share's rut-coincidence rule, shared with the cut so both judge "one rut or two" the same way -- see
	// FDecalRutCoincidenceRule (DecalCutSelection.h).
	const FDecalRutCoincidenceRule CoincidenceRule{ Params.bRutCoincidenceByTrackWidth, Params.RutTrackWidth, Params.bRutCoincidenceByAngle, Params.RutCrossingAngle };

	// THE CLAIMS. Which decal polygons want each triangle, under the two gates the mesh writer applies -- see
	// BuildDecalClaimTable. A claim is per triangle, never per vertex: two abutting lanes both hold an Info at
	// every vertex of their shared line while each triangle there belongs to exactly one of them. Built whether
	// or not the mask is wanted: it is also the only measurement of how many decal layers a pixel pays for.
	FDecalClaimTable Table = BuildDecalClaimTable(*BaseData,
		[&](const FProceduralPolygon& Poly)
		{
			if (!RegionUtils::IsSurfacePolygon<FRoadZoneDriving>(Poly))
			{
				return false;
			}
			Poly.GetDistinctRoadZones(DistinctZones);
			return Algo::AnyOf(DistinctZones, [&ResolveDecalProfile](const TInstancedStruct<FRoadZone>* Zone) { return ResolveDecalProfile(*Zone).IsValid(); });
		},
		[&](const FProceduralPolygon& Poly, int32 TID)
		{
			return ResolveDecalProfile(Poly.GetRoadZoneForTri(TID)).IsValid();
		});
	ROADOP_BAIL_IF_CANCELLED();

	// Measured before the budget runs: the histogram describes the road, not the setting, and is the number a
	// cap is chosen from (MetaRoad.Decal.OverlapHistogram). [D11]
	ResultOverlapStats = MeasureDecalOverlap(Table.CoverCount);

	// ========================== The overlap budget ==========================
	//
	// At most N decals are emitted over one triangle; the rest are not laid out. Nothing is cut geometrically --
	// "cut a piece out of a decal" is "do not emit this triangle" -- so a cut's edge runs along base-mesh edges,
	// where the vertices are and the fade can be painted. Lanes are placed in priority order, each taking the
	// room still free, every piece kept however short -- see PlanDecalCut (MetaRoad.Decal.OverlapBudget). [D1]
	//
	// The cut prunes the list the share reads from, so re-normalising over the survivors is structural: with the
	// dropped lanes left in, the survivors sum to less than one. A zone every one of whose triangles is dropped
	// contributes no material slot, so the budget can shorten the decal mesh's slot list.
	// Which lane ends are one joint, and who may divide whose strength at a decal's end -- see FDecalEndKinship
	// (DecalEndKinship.h). Built from the polygons alone, before the cut: the tails ask it which ends are one
	// joint [D26], the colour field asks it who is kin. A lane the budget dropped weighs nothing because the
	// share iterates the pruned cover list, not because kinship knows of the cut.
	const FDecalEndKinship Kinship = BuildDecalEndKinship(*BaseData, Table.Polys, Params.EndKinshipRadius);

	FDecalCutPlan CutPlan;

	// Tails and whole width are cap-1 rules: at one decal per triangle a fork's loser keeps nothing at the joint
	// and a partial strip beside a sister reads as a step; at two and more the road stays as it is
	// (MetaRoad.Decal.TailsAtJoints, MetaRoad.Decal.CapOneSeams). [D5] [D6]
	const bool bTails = Params.bKeepTailsAtJoints && Params.MaxOverlappingDecals == 1;
	const bool bWholeWidth = Params.bWholeWidthOnly && Params.MaxOverlappingDecals == 1;
	if (Params.bLimitOverlappingDecals)
	{
		CutPlan = PlanDecalCut(*BaseData, Table,
		                       Params.MaxOverlappingDecals, Params.CutFadeRadius, Kinship,
		                       Params.bRestoreShortCuts ? TOptional<double>(Params.MinCutLength) : TOptional<double>(),
		                       CoincidenceRule,
		                       bTails ? TOptional<double>(Params.TailLength) : TOptional<double>(),
		                       bWholeWidth);
		ROADOP_BAIL_IF_CANCELLED();
	}
	ResultCut = CutPlan.Report;

	// The overdraw report, beside `surface tilt` and `lane Alpha0`: the road's own distribution, then what the
	// budget actually did to it. Always logged -- see DescribeDecalOverlap on why silence is not a reading.
	{
		const FDecalCutReportSettings ReportSettings{ Params.bLimitOverlappingDecals, Params.MaxOverlappingDecals,
			Params.bRestoreShortCuts, Params.MinCutLength, bTails, Params.TailLength, bWholeWidth, Params.RutTrackWidth };
		UE_LOG(LogMetaRoad, Log, TEXT("%s"), *DescribeDecalCut(*BaseData, ResultOverlapStats, Table, ResultCut, ReportSettings));
		if (!ResultCut.CutSites.IsEmpty())
		{
			DumpDecalSeams(Table, ResultCut);
			UE_LOG(LogMetaRoad, Log, TEXT("%s"), *DescribeDecalCutSites(*BaseData, Table, ResultCut, CoincidenceRule));
		}
	}


	// The colour field: the share, the width band and the cut fade at every corner, resolved per vertex -- see
	// FDecalColorField (DecalColorField.h). The mesh writer and every probe ask this one object; no probe
	// re-derives a rule. [D10]
	const FDecalColorRules ColorRules{ Params.bDimOnOverlap, Params.bDimOnKinOverlap, Params.bDimOnStrangerOverlap, Params.bKinshipAtEnds, Params.bDimAtCuts,
		Params.bDimOnLaneWidth, Params.bAverageAcrossTriangles,
		Params.OverlapLaneWidthMin, Params.OverlapLaneWidthMax, Params.OverlapLaneWidthFalloff, CoincidenceRule };
	FDecalColorField Field(*BaseData, Table, CutPlan, Kinship, ColorRules);
	if (Params.bComputeOverlapVertexColor)
	{
		Field.Build();
		ROADOP_BAIL_IF_CANCELLED();
	}

	// The mask probe -- ProbeDecalMask (DecalReport.h). Nothing to measure without the colour field: ResultMask
	// stays at zero then, rather than reporting a broken mask on a mesh painted white.
	if (Params.bComputeOverlapVertexColor)
	{
		ResultMask = ProbeDecalMask(*BaseData, Table, CutPlan, Field, Params.CutFadeRadius);
	}

	// One writer for the per-polygon submeshes and the junction interior, so the two cannot disagree about a
	// vertex they both emit. The interior belongs to no polygon and nothing is stacked on it: it passes a null
	// polygon and takes a share of 1, the OverlapVertexColorDefault a lone lane writes. [D12]
	auto MakeDecalColor = [&](const FProceduralPolygon* Poly, int32 TID, int32 VID) -> FVector4f
	{
		FLinearColor C = FLinearColor::White;
		if (Params.bComputeOverlapVertexColor)
		{
			const float Weakest = Poly ? Field.Resolve(Poly, TID, VID) : 0.0f;

			C.Component(static_cast<int32>(Params.OverlapVertexColorComponent)) =
				FMath::Lerp(Params.OverlapVertexColorDefault, Params.OverlapVertexColorAtSeam, Weakest);
		}
		return FVector4f(C.R, C.G, C.B, C.A);
	};

	for (auto& Poly : BaseData->Polygons)
	{
		// A polygon takes part when the claim table admitted it: the same two gates, applied once, up front. The
		// subtype gate is per polygon (the RoadZone attribute never changes it) and is not re-spelled here. [D16]
		const int32 MySlot = Table.Slot(Poly.Get());
		if (MySlot == INDEX_NONE)
		{
			continue;
		}

		FDynamicMesh3 DynamicMesh;
		MeshUtils::EnableDefaultAttributes(DynamicMesh, true, true, true, true, 2);

		// Vertices are appended on demand, only for the triangles this submesh keeps. This is a mesh per polygon,
		// not the one whole-graph mesh the Pattern-A ops build: a vertex no triangle references stays live through
		// CompactInPlace and AppendMesh, so copying every graph vertex in would multiply the graph by the lane
		// count. A local vertex id therefore differs from its arrangement VID; nothing here needs them equal --
		// InsertTriangle, SetUVLayers and the material lookup all resolve through the base mesh's TID. [D17]
		TMap<int32, int32> VIDToLocal;
		VIDToLocal.Reserve(Poly->TrianglesIDs.Num() * 2);
		auto LocalVertex = [&](int32 VID)
		{
			if (const int32* Found = VIDToLocal.Find(VID))
			{
				return *Found;
			}
			const auto& Vertex3d = BaseData->Vertices3d[VID];
			const int32 NewVID = DynamicMesh.AppendVertex(
				ResultTransform.InverseTransformPosition(Vertex3d.Vertex + Vertex3d.Normal * Params.DecalOffset));
			VIDToLocal.Add(VID, NewVID);
			return NewVID;
		};

		ROADOP_BAIL_IF_CANCELLED();

		auto* MaterialID = DynamicMesh.Attributes()->GetMaterialID();
		auto* ColorOverlay = DynamicMesh.Attributes()->PrimaryColors();

		// Create triangles
		for (auto& TID : Poly->TrianglesIDs)
		{
			// THE BUDGET, and this continue is the entire cut: a claim the table dropped -- or never made, a zone
			// with no decal along this stretch -- is simply not emitted, and brings no vertex in. Nothing is
			// carved: a decal faded to nothing is still a drawn triangle, so the only saving there is a triangle
			// that never reaches the mesh.
			if (!Table.IsKept(TID, MySlot))
			{
				continue;
			}
			const TInstancedStruct<FRoadZone>& TriZone = Poly->GetRoadZoneForTri(TID);

			auto& T = BaseData->Triangles[TID];
			EMeshResult Res = DynamicMesh.InsertTriangle(TID, FIndex3i(LocalVertex(T.A), LocalVertex(T.B), LocalVertex(T.C)));
			check(Res == EMeshResult::Ok);

			MaterialID->SetValue(TID, MaterialSlotMap.AddMaterial(TriZone));

			Poly->SetUVLayers(DynamicMesh, TID);
			ColorOverlay->SetTriangle(TID, FIndex3i{
				ColorOverlay->AppendElement(MakeDecalColor(Poly.Get(), TID, T.A)),
				ColorOverlay->AppendElement(MakeDecalColor(Poly.Get(), TID, T.B)),
				ColorOverlay->AppendElement(MakeDecalColor(Poly.Get(), TID, T.C))
			});

			if (BaseData->Params.bSplitBySections && BaseData->Inputs.Splines.Num() == 1 && Poly->GetType() == ERoadPolygonType::RoadLane)
			{
				auto* LanePoly = static_cast<FProceduralPolygon_RoadLane*>(Poly.Get());
				DynamicMesh.SetTriangleGroup(TID, LanePoly->GetSectionIndex());
			}
		}


		ROADOP_BAIL_IF_CANCELLED()

		// Nothing kept: reachable because the polygon gate admits a lane whose zone wants a decal somewhere along
		// it, while a RoadZone span may replace that zone over every triangle. Skip the attribute work below.
		if (DynamicMesh.TriangleCount() == 0)
		{
			continue;
		}

		// Compact mesh
		DynamicMesh.CompactInPlace();

		ROADOP_BAIL_IF_CANCELLED()

		// Compute Normals
		MeshUtils::RecomputeNormals(DynamicMesh);

		ROADOP_BAIL_IF_CANCELLED();

		// Append DynamicMesh to ResultMesh
		MeshUtils::AppendMesh(*ResultMesh, DynamicMesh);

		
	}

	ROADOP_BAIL_IF_CANCELLED();

	// ========================== The junction interior ==========================
	// The filled gaps no polygon claims. FDriveSurfaceOp inserts them into the road surface itself; opting in
	// here lifts a second copy of the same triangles into the decal mesh, so a junction can carry a decal at
	// all -- there is no polygon to hang one off, which is why this is a switch rather than a zone setting.
	if (Params.bIncludeJunctionInterior)
	{
		// The same region rule the drive surface uses, so the two layers agree on what the road is.
		const TArray<int> IslandTIDs =
			RegionUtils::GetFilledIslandTriangles(*BaseData, FRoadZoneDriving::StaticStruct());
		if (!IslandTIDs.IsEmpty())
		{
			// The interior takes the decal material of the zone type the surface paints it with, and by default
			// that type carries none -- so the switch alone builds nothing. Warned once, because an empty decal
			// layer is indistinguishable from a layer that was never asked for.
			if (!HasDecalMaterial(Params.IslandZoneType))
			{
				ResultInfo.AddWarning({ 0, FText::Format(
					LOCTEXT("CalculateResultWarning_NoInteriorDecal",
						"Junction interior decals are on, but Road Zone Type '{0}' names no Decal Material -- nothing is built. Set one in Project Settings, or add an Override Material for it."),
					FText::FromName(Params.IslandZoneType.GetName())) });
			}
			else
			{
				FDynamicMesh3 InteriorMesh;
				if (BuildInteriorSubmesh(InteriorMesh, *BaseData, IslandTIDs, ResultTransform, Params.DecalOffset,
				                         MaterialSlotMap.AddMaterial(Params.IslandZoneType), Params.IslandZoneType, MakeDecalColor))
				{
					MeshUtils::AppendMesh(*ResultMesh, InteriorMesh);
				}
			}
		}
		ROADOP_BAIL_IF_CANCELLED();
	}

	// Resolve materials slot name
	ResultMaterialSlots = MaterialSlotMap.GetSlots();

	ResultInfo.SetSuccess();


}


#undef LOCTEXT_NAMESPACE
