
/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Copyright Epic Games, Inc. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "BackgroundModelingComputeSource.h"
#include "MeshOpPreviewHelpers.h"
#include "MetaRoadMeshBuild/IRoadOpCompute.h"
#include "InteractiveTool.h"
#include "UObject/WeakInterfacePtr.h"
#include "MetaRoadMeshBuild/IRoadMeshBuildHost.h"
#include "RoadMeshOpHelper.generated.h"

namespace MetaRoad
{
	class FRoadComputePipeline;
}


/**
 * URoadMeshOpPreviewWithBackgroundCompute
 *
 * UObject wrapper around UMeshOpPreviewWithBackgroundCompute that implements IRoadOpCompute,
 * enabling polymorphic ownership inside FRoadComputePipeline::LayerComputes[].
 *
 * Owns an FLambdaOperatorFactory internally — callers provide a MakeOp closure and never
 * interact with IDynamicMeshOperatorFactory directly.
 */
UCLASS(Transient)
class METAROADMESHBUILD_API URoadMeshOpPreviewWithBackgroundCompute
	: public UObject
	, public IRoadOpCompute
{
	GENERATED_BODY()

public:
	/**
	 * Initialize the compute. Creates an internal FLambdaOperatorFactory that calls MakeOp each time a
	 * recompute is needed.
	 *
	 * @param Host            The build host. Used as outer for NewObject calls and for world access.
	 * @param RoadComputePipeline Weak pointer to the pipeline; passed to completion callbacks.
	 * @param MakeOp          Factory closure — called ON THE GAME THREAD (StartNewCompute builds the operator
	 *                        before it starts the background task), so it may touch UObjects freely. Only the
	 *                        operator's CalculateResult runs on a worker.
	 *                        Return MakeUnique<FDynamicMeshOperatorDummy>() to produce an empty result.
	 */
	void Setup(IRoadMeshBuildHost* Host, TWeakPtr<MetaRoad::FRoadComputePipeline> RoadComputePipeline,
	           TFunction<TUniquePtr<UE::Geometry::FDynamicMeshOperator>()> MakeOp);
	virtual bool ShutdownAndGenerateAssets(AActor* TargetActor, const FTransform3d& ActorToWorld) override;
	virtual void InvalidateResult() override { BackgroundCompute->InvalidateResult(); }
	virtual void CancelCompute() override { BackgroundCompute->CancelCompute(); }
	virtual void Tick(float DeltaTime) override { BackgroundCompute->Tick(DeltaTime); };
	virtual void ComputeSynchronous() override;
	virtual void EnableWireframe(bool bEnable) override { BackgroundCompute->PreviewMesh->EnableWireframe(bEnable); }
	virtual void Cancel() override { BackgroundCompute->Cancel(); PreviewActorKeepAlive = nullptr; }
	virtual bool HaveValidNonEmptyResult() const override { return bSyncResultValid || BackgroundCompute->HaveValidNonEmptyResult(); }
	virtual UE::Geometry::EBackgroundComputeTaskStatus GetLastComputeStatus() const override;
	virtual int GetNumVertices() const;
	virtual int GetNumTriangles() const;
	virtual UObject* AsObject() override { return Cast<UObject>(this); }
	virtual TSet<FName>& GetRebuildTags() override { return RebuildTags; }
	virtual const TSet<FName>& GetRebuildTags() const { return RebuildTags; }

	/** Set by ComputeSynchronous() when a non-empty mesh was produced on the calling thread (Bake path):
	 *  the inner async result flag is never set there, so HaveValidNonEmptyResult()/asset generation rely on this. */
	bool bSyncResultValid = false;

	/** Inner UE compute object that owns the preview mesh and background threading. */
	UPROPERTY()
	TObjectPtr<UMeshOpPreviewWithBackgroundCompute> BackgroundCompute;

	/** The engine's UPreviewMesh holds its spawned APreviewMeshActor (and that actor's component) through
	 *  RAW pointers, and the level's actor list is the only tracked reference to it. An undo restores
	 *  ULevel::Actors to before the spawn — SpawnActor calls ModifyLevel() inside an open transaction — so
	 *  without a reference of our own the actor is collected and UPreviewMesh::Disconnect() then unregisters
	 *  freed memory. Same crash USplineMeshPreview had; there the fix is in our own field, here it can only
	 *  be a keep-alive. Cleared on Cancel/Shutdown, and nulled by GC if the actor is destroyed elsewhere. */
	UPROPERTY()
	TObjectPtr<AActor> PreviewActorKeepAlive;

	/** Base name for the generated static mesh asset (without SubGroup suffix). */
	UPROPERTY()
	FString BaseAssetName;

	/** This layer's factory key ("RoadSurface", "RoadDecals", ...) — the lookup key into
	 *  FRoadLayerParams::LayerMaterialsMaps for resolving unset result material slots. */
	UPROPERTY()
	FName LayerFactoryKey;

	/** Material slots produced by the last completed operator, forwarded to the static mesh on Accept. */
	TArray<TPair<FName, TWeakObjectPtr<UMaterialInterface>>> ResultMaterialSlots;

	/** Weak interface reference to the build host (tool / preview builder). Weak by design: the host
	 *  owns this compute through the pipeline, so a strong reference would form a GC cycle. */
	TWeakInterfacePtr<IRoadMeshBuildHost> Host;

	/** Tags that trigger recompute of this specific operator (matched against Property meta tags). */
	TSet<FName> RebuildTags;

private:
	/** Apply a finished operator's result info + resolved materials. Shared by the async OnOpCompleted
	 *  callback and the synchronous ComputeSynchronous() path. */
	void ApplyOperatorResult(const UE::Geometry::FDynamicMeshOperator* Op);

	/** Wraps the MakeOp closure passed to Setup(). Owned here so BackgroundCompute's raw pointer stays valid. */
	TUniquePtr<UE::Geometry::IDynamicMeshOperatorFactory> OwnedFactory;

	/** Owning pipeline (set in Setup) — used to aggregate result info. */
	TWeakPtr<MetaRoad::FRoadComputePipeline> OwningPipeline;
};
