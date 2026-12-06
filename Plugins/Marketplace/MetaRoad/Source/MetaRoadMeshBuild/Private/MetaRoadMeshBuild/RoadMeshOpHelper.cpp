
/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Copyright Epic Games, Inc. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */


#include "MetaRoadMeshBuild/RoadMeshOpHelper.h"
#include "MetaRoadMeshBuild/RoadLayerMeshResult.h"
#include "MetaRoadMeshBuild/RoadComputePipeline.h"
#include "MetaRoadMeshBuild/IRoadMeshBuildHost.h"
#include "MetaRoadMeshBuild/RoadBuildFingerprint.h"
#include "MetaRoadMeshBuild/Ops/RoadLayerOps.h"
#include "ToolSetupUtil.h"
#include "MetaRoadModule.h"
#include "MetaRoadActor.h"
#include "DynamicMesh/MeshTransforms.h"
#include "DynamicSubmesh3.h"
#include "Algo/Transform.h"

using namespace UE::Geometry;

namespace
{
	class FLambdaOperatorFactory : public UE::Geometry::IDynamicMeshOperatorFactory
	{
		TFunction<TUniquePtr<UE::Geometry::FDynamicMeshOperator>()> Fn;
	public:
		FLambdaOperatorFactory(TFunction<TUniquePtr<UE::Geometry::FDynamicMeshOperator>()> InFn)
			: Fn(MoveTemp(InFn)) {}
		TUniquePtr<UE::Geometry::FDynamicMeshOperator> MakeNewOperator() override { return Fn(); }
	};

	class UMeshOpPreviewWithBackgroundCompute_Private : public UMeshOpPreviewWithBackgroundCompute
	{
	public:
		UE::Geometry::EBackgroundComputeTaskStatus GetLastComputeStatus() const { return this->BackgroundCompute->CheckStatus().TaskStatus; }
		void OnlyInvalidateResult() { bResultValid = false; }
	};

	//~ The group split, moved here from the editor asset writer (stage A4): which PIECES a layer becomes is
	//~ decided by the mesh's own triangle groups (bSplitBySections), not by where the pieces are written —
	//~ so it runs once in the core and every host receives ready pieces.

	int32 FillComponentTriIndicesFromTriIDs(const FDynamicMesh3& SourceMesh, TFunctionRef<int32(int32)> TIDtoID, TArray<TArray<int32>>& ComponentTriIndices)
	{
		TMap<int32, int32> ComponentIDMap;
		for (int32 TID : SourceMesh.TriangleIndicesItr())
		{
			int32 CompID = TIDtoID(TID);
			int32* FoundIdx = ComponentIDMap.Find(CompID);
			int32 UseIdx = -1;
			if (FoundIdx)
			{
				UseIdx = *FoundIdx;
			}
			else
			{
				UseIdx = ComponentTriIndices.AddDefaulted();
				ComponentIDMap.Add(CompID, UseIdx);
			}
			ComponentTriIndices[UseIdx].Add(TID);
		}
		return ComponentTriIndices.Num();
	};

	/** Split SourceMesh into one FRoadLayerMeshResult per triangle group, remapping materials/slots to each
	 *  piece's own subset and centering each piece's pivot. Returns false (and appends nothing) when the mesh
	 *  holds fewer than two groups — the caller then emits the whole mesh as a single piece. */
	bool SplitMeshesByGroupID(
		const FDynamicMesh3& SourceMesh,
		const TArray<TObjectPtr<UMaterialInterface>>& Materials,
		const TArray<FName>& MaterialSlots,
		TArray<MetaRoad::FRoadLayerMeshResult>& OutPieces)
	{
		check(Materials.Num() == MaterialSlots.Num());

		TArray<TArray<int32>> ComponentTriIndices;
		int32 NumComponents = FillComponentTriIndicesFromTriIDs(SourceMesh, [SourceMesh](int32 TID) { return SourceMesh.GetTriangleGroup(TID); }, ComponentTriIndices);

		if (NumComponents < 2)
		{
			return false;
		}

		OutPieces.SetNum(NumComponents);

		for (int32 k = 0; k < NumComponents; ++k)
		{
			FDynamicSubmesh3 SubmeshCalc;

			// if statement should always be true- components should always have been calculated & populated when there's no geometry selection
			if (ensure(!ComponentTriIndices.IsEmpty()))
			{
				SubmeshCalc = FDynamicSubmesh3(&SourceMesh, ComponentTriIndices[k]);
			}

			FDynamicMesh3& Submesh = SubmeshCalc.GetSubmesh();
			TArray<TObjectPtr<UMaterialInterface>> NewMaterials;
			TArray<FName> NewMaterialSlots;

			// remap materials
			FDynamicMeshMaterialAttribute* MaterialIDs = Submesh.HasAttributes() ? Submesh.Attributes()->GetMaterialID() : nullptr;
			if (MaterialIDs)
			{
				TArray<int32> UniqueIDs;
				for (int32 tid : Submesh.TriangleIndicesItr())
				{
					int32 MaterialID = MaterialIDs->GetValue(tid);
					int32 Index = UniqueIDs.IndexOfByKey(MaterialID);
					if (Index == INDEX_NONE)
					{
						int32 NewMaterialID = UniqueIDs.Num();
						UniqueIDs.Add(MaterialID);
						NewMaterials.Add(Materials[MaterialID]);
						NewMaterialSlots.Add(MaterialSlots[MaterialID]);
						MaterialIDs->SetValue(tid, NewMaterialID);
					}
					else
					{
						MaterialIDs->SetValue(tid, Index);
					}
				}
			}

			// reposition mesh so each piece pivots at its own bounds centre
			FAxisAlignedBox3d Bounds = Submesh.GetBounds();
			const FVector3d Origin = Bounds.Center();
			MeshTransforms::Translate(Submesh, -Origin);

			OutPieces[k].Mesh = MoveTemp(Submesh);
			OutPieces[k].Materials = MoveTemp(NewMaterials);
			OutPieces[k].MaterialSlotNames = MoveTemp(NewMaterialSlots);
			OutPieces[k].PivotOffset = Origin;
		}

		return true;
	}
}

UE::Geometry::EBackgroundComputeTaskStatus URoadMeshOpPreviewWithBackgroundCompute::GetLastComputeStatus() const
{
	return static_cast<UMeshOpPreviewWithBackgroundCompute_Private*>(BackgroundCompute)->GetLastComputeStatus();
}

void URoadMeshOpPreviewWithBackgroundCompute::Setup(IRoadMeshBuildHost* InHost, TWeakPtr<MetaRoad::FRoadComputePipeline> RoadComputePipeline, TFunction<TUniquePtr<UE::Geometry::FDynamicMeshOperator>()> MakeOp)
{
	Host = InHost;
	OwningPipeline = RoadComputePipeline;

	OwnedFactory = MakeUnique<FLambdaOperatorFactory>(MoveTemp(MakeOp));
	BackgroundCompute = NewObject<UMeshOpPreviewWithBackgroundCompute>(this);
	BackgroundCompute->Setup(Host->GetTargetWorld(), OwnedFactory.Get());
	BackgroundCompute->PreviewMesh->EnableWireframe(Host->IsPreviewWireframeEnabled());
	BackgroundCompute->PreviewMesh->SetTangentsMode(EDynamicMeshComponentTangentsMode::AutoCalculated);
	// See PreviewActorKeepAlive: the engine holds this actor by a raw pointer and an undo can drop it out of
	// the level's actor list, which is otherwise its only tracked reference.
	PreviewActorKeepAlive = BackgroundCompute->PreviewMesh->GetActor();
	ToolSetupUtil::ApplyRenderingConfigurationToPreview(BackgroundCompute->PreviewMesh, nullptr);

	BackgroundCompute->OnOpCompleted.AddLambda(
		[this](const FDynamicMeshOperator* Op)
		{
			ApplyOperatorResult(Op);
		}
	);
	BackgroundCompute->OnMeshUpdated.AddLambda(
		[this](const UMeshOpPreviewWithBackgroundCompute* UpdatedPreview)
		{
			if (Host.IsValid())
			{
				Host->NotifyMeshUpdated();
			}
		}
	);
}

void URoadMeshOpPreviewWithBackgroundCompute::ApplyOperatorResult(const FDynamicMeshOperator* Op)
{
	if (!Op)
	{
		return;
	}

	if (TSharedPtr<MetaRoad::FRoadComputePipeline> Pipeline = OwningPipeline.Pin())
	{
		Pipeline->AppendResultInfo(Op->GetResultInfo());
	}

	if (!Op->GetResultInfo().HasResult())
	{
		return;
	}

	// Sound for every op that gets this far: this compute is only ever handed factories producing a
	// FDynamicMeshWithMaterialsOperator -- the cancelled-work dummy included, which is why that dummy
	// derives from it rather than from the engine base.
	const auto* OpWithMat = static_cast<const MetaRoad::FDynamicMeshWithMaterialsOperator*>(Op);

	// Before the materials are resolved, so what is hashed is what the OP produced rather than what the
	// project happened to have assigned. Reads the mesh in the window between broadcast and extraction.
	if (MetaRoad::BuildFingerprint::IsEnabled())
	{
		if (const FDynamicMesh3* ResultMesh = OpWithMat->PeekResultMesh())
		{
			MetaRoad::BuildFingerprint::LogLayerMesh(*BaseAssetName, *ResultMesh, OpWithMat->ResultMaterialSlots);
		}
	}

	// Materials-map resolution comes from the host's params bundle (the params cut), keyed by this layer's
	// factory key — the property set is no longer read here. Asked fresh per completion, same cadence the
	// interface read used to have.
	if (TSharedPtr<MetaRoad::FRoadComputePipeline> Pipeline = OwningPipeline.Pin())
	{
		const MetaRoad::FRoadLayerParams LayerParams = Pipeline->GetFreshBuildParams();
		if (const TMap<FName, TObjectPtr<UMaterialInterface>>* MaterialsMap = LayerParams.LayerMaterialsMaps.Find(LayerFactoryKey))
		{
			TArray<TObjectPtr<UMaterialInterface>> Materials;
			Materials.SetNum(OpWithMat->ResultMaterialSlots.Num());
			for (int i = 0; i < OpWithMat->ResultMaterialSlots.Num(); ++i)
			{
				auto& Slot = OpWithMat->ResultMaterialSlots[i];
				Materials[i] = Slot.Value.Get();
				if (!Materials[i] || LayerParams.bForceAssignMaterial)
				{
					if (const TObjectPtr<UMaterialInterface>* Mat = MaterialsMap->Find(Slot.Key))
					{
						Materials[i] = *Mat;
					}
				}
			}
			ResultMaterialSlots = OpWithMat->ResultMaterialSlots;
			BackgroundCompute->ConfigureMaterials(Materials, Host->GetWorkingMaterial());
		}
	}
}

void URoadMeshOpPreviewWithBackgroundCompute::ComputeSynchronous()
{
	bSyncResultValid = false;

	if (!OwnedFactory)
	{
		return;
	}

	// Run the operator on the calling thread (the MakeOp closure configures it exactly as the async path),
	// then apply materials and push the mesh straight into the preview — no background threading.
	TUniquePtr<FDynamicMeshOperator> Op = OwnedFactory->MakeNewOperator();
	if (!Op)
	{
		return;
	}
	Op->CalculateResult(nullptr);

	ApplyOperatorResult(Op.Get());

	if (!Op->GetResultInfo().HasResult())
	{
		return;
	}

	TUniquePtr<FDynamicMesh3> Mesh = Op->ExtractResult();
	// Mark the result valid for the synchronous (Bake) path — the inner UMeshOpPreviewWithBackgroundCompute
	// only sets its own flag from the async OnOpCompleted, which never fires here. ShutdownAndGenerateAssets
	// then extracts this mesh from the preview via Shutdown().
	bSyncResultValid = Mesh.IsValid() && Mesh->TriangleCount() > 0;
	BackgroundCompute->PreviewMesh->UpdatePreview(Mesh.Get());
	BackgroundCompute->PreviewMesh->SetTransform((FTransform)Op->GetResultTransform());
	BackgroundCompute->PreviewMesh->SetVisible(true);
}

bool URoadMeshOpPreviewWithBackgroundCompute::ShutdownAndGenerateAssets(AActor* TargetActor, const FTransform3d& ActorToWorld)
{
	check(Host.IsValid());

	if (!HaveValidNonEmptyResult())
	{
		// Nothing to write (disabled/empty layer) — not an error.
		Cancel();
		return true;
	}

	// UNPACK ONCE, IN THE CORE: shutdown the compute, move the mesh into TargetActor space, split it into
	// pieces by triangle group, and hand each piece to the host as a ready FRoadLayerMeshResult. Where a
	// piece then GOES — content asset, transient static mesh, dynamic-mesh component, raw consumption —
	// is host policy (IRoadMeshBuildHost::WriteLayerMesh), and no writer re-derives the unpacking.
	auto OpResult = BackgroundCompute->Shutdown();
	PreviewActorKeepAlive = nullptr; // Shutdown() disconnected and destroyed the preview actor.
	if (!OpResult.Mesh.Get())
	{
		UE_LOG(LogMetaRoad, Error, TEXT("MetaRoad: layer \"%s\" had a valid result but produced no mesh for actor \"%s\""),
			*BaseAssetName, *TargetActor->GetActorNameOrLabel());
		BackgroundCompute = nullptr;
		return false;
	}

	MeshTransforms::ApplyTransform(*OpResult.Mesh, OpResult.Transform, true);
	MeshTransforms::ApplyTransformInverse(*OpResult.Mesh, ActorToWorld, true);

	TArray<FName> Slots;
	Algo::Transform(ResultMaterialSlots, Slots, [](const auto& In) { return In.Key; });

	TArray<MetaRoad::FRoadLayerMeshResult> Pieces;
	if (OpResult.Mesh->HasTriangleGroups())
	{
		SplitMeshesByGroupID(*OpResult.Mesh, BackgroundCompute->StandardMaterials, Slots, Pieces);
	}
	if (Pieces.Num() == 0)
	{
		MetaRoad::FRoadLayerMeshResult& Whole = Pieces.AddDefaulted_GetRef();
		Whole.Mesh = MoveTemp(*OpResult.Mesh);
		Whole.Materials = BackgroundCompute->StandardMaterials;
		Whole.MaterialSlotNames = MoveTemp(Slots);
	}

	TWeakObjectPtr<AMetaRoad> SourceActor;
	if (TSharedPtr<MetaRoad::FRoadComputePipeline> Pipeline = OwningPipeline.Pin())
	{
		SourceActor = Pipeline->GetTargetActor();
	}

	bool bAllWritesOk = true;
	for (int32 i = 0; i < Pieces.Num(); ++i)
	{
		Pieces[i].LayerKey = LayerFactoryKey;
		Pieces[i].BaseAssetName = BaseAssetName;
		Pieces[i].PieceIndex = i;
		Pieces[i].NumPieces = Pieces.Num();
		Pieces[i].SourceActor = SourceActor;
		bAllWritesOk &= Host->WriteLayerMesh(MoveTemp(Pieces[i]), TargetActor);
	}

	BackgroundCompute = nullptr;
	return bAllWritesOk;
}

int URoadMeshOpPreviewWithBackgroundCompute::GetNumVertices() const
{
	if (BackgroundCompute->HaveValidNonEmptyResult())
	{
		auto* DynamicMesh = BackgroundCompute->PreviewMesh->GetMesh();
		return DynamicMesh->VertexCount();
	}
	return 0;
}

int URoadMeshOpPreviewWithBackgroundCompute::GetNumTriangles() const
{
	if (BackgroundCompute->HaveValidNonEmptyResult())
	{
		auto* DynamicMesh = BackgroundCompute->PreviewMesh->GetMesh();
		return DynamicMesh->TriangleCount();
	}
	return 0;
}