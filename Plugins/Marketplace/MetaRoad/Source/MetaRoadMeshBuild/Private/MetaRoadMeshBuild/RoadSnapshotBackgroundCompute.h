/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "BackgroundModelingComputeSource.h"
#include "ModelingOperators.h"
#include "RoadSnapshot.h"
#include "MetaRoadMeshBuild/IRoadOpCompute.h"
#include "MetaRoadMeshBuild/RoadComputePipeline.h"
#include "MetaRoadMeshBuild/IRoadMeshBuildHost.h"
#include "UObject/WeakInterfacePtr.h"
#include "RoadSnapshotBackgroundCompute.generated.h"

/**
 * URoadSnapshotBackgroundCompute
 *
 * UObject IRoadOpCompute implementation for the road-snapshot data operator: produces an
 * FRoadSnapshotScope (lane polylines, outer contours, optional landscape mesh) rather than a preview mesh.
 * Every finished result — async (UpdateResults) or synchronous (ComputeSynchronous) — is offered to
 * the source AMetaRoad via IRoadMeshBuildHost::TryCommitRoadSnapshot, which is what keeps
 * AMetaRoad::RoadSnapshot current during live preview, bake and one-shot builds alike.
 *
 * Created with NewObject and held as TStrongScriptInterface<IRoadOpCompute> inside
 * FRoadComputePipeline::LayerComputes[] — GC-rooted, no manual lifetime management.
 *
 * Use SetupWithOwnedFactory(): it takes a TUniquePtr<FactoryType>, stores it in OwnedFactory, then
 * calls Setup() with the raw pointer — guaranteeing the factory outlives the compute source.
 */
UCLASS(Transient)
class METAROADMESHBUILD_API URoadSnapshotBackgroundCompute : public UObject, public IRoadOpCompute
{
	GENERATED_BODY()

public:
	using OperatorType      = UE::Geometry::TGenericDataOperator<FRoadSnapshotScope>;
	using FactoryType       = UE::Geometry::IGenericDataOperatorFactory<FRoadSnapshotScope>;
	using ComputeSourceType = UE::Geometry::TBackgroundModelingComputeSource<OperatorType, FactoryType>;

	/** Low-level setup — caller must ensure OpGenerator outlives this object. Prefer SetupWithOwnedFactory(). */
	void Setup(IRoadMeshBuildHost* InHost, FactoryType* OpGenerator, TWeakPtr<MetaRoad::FRoadComputePipeline> InRoadComputePipeline)
	{
		check(InHost);
		check(OpGenerator != nullptr);
		check(InRoadComputePipeline != nullptr);

		Host = InHost;
		RoadComputePipeline = InRoadComputePipeline;
		BackgroundCompute = MakeUnique<ComputeSourceType>(OpGenerator);
		bResultValid = false;
	}

	/** Preferred setup path. Takes ownership of InFactory and keeps the raw pointer valid for the compute source. */
	void SetupWithOwnedFactory(IRoadMeshBuildHost* InHost, TUniquePtr<FactoryType>&& InFactory, TWeakPtr<MetaRoad::FRoadComputePipeline> InRoadComputePipeline)
	{
		OwnedFactory = MoveTemp(InFactory);
		Setup(InHost, OwnedFactory.Get(), InRoadComputePipeline);
	}

	virtual bool ShutdownAndGenerateAssets(AActor* TargetActor, const FTransform3d& ActorToWorld) override
	{
		// Nothing to write onto the OUTPUT actor: the snapshot lives on the SOURCE AMetaRoad and was
		// already committed when the result arrived (see TryCommitToSourceActor).
		BackgroundCompute->CancelActiveCompute();
		return true;
	}

	virtual void InvalidateResult() override
	{
		check(BackgroundCompute);
		if (BackgroundCompute)
		{
			BackgroundCompute->NotifyActiveComputeInvalidated();
		}
		bResultValid = false;
	}

	virtual void CancelCompute() override
	{
		if (BackgroundCompute)
		{
			BackgroundCompute->CancelActiveCompute();
		}
	}

	virtual void Tick(float DeltaTime) override
	{
		if (BackgroundCompute)
		{
			BackgroundCompute->Tick(DeltaTime);
		}
		UpdateResults();
	}

	// Synchronous build path (used by the one-shot hosts / thumbnail): run the operator on the calling
	// thread and store the result directly (the async Tick path is never driven there), then offer it
	// to the source actor exactly like the async completion does.
	virtual void ComputeSynchronous() override
	{
		if (!OwnedFactory)
		{
			return;
		}
		TUniquePtr<OperatorType> Op = OwnedFactory->MakeNewOperator();
		if (!Op)
		{
			return;
		}
		Op->CalculateResult(nullptr);
		CurrentResult = Op->ExtractResult();
		bResultValid = CurrentResult.IsValid();
		LastComputeStatus = UE::Geometry::EBackgroundComputeTaskStatus::ValidResultAvailable;

		TryCommitToSourceActor();
	}

	virtual void Cancel() override
	{
		BackgroundCompute->CancelActiveCompute();
	}

	virtual bool HaveValidNonEmptyResult() const override
	{
		return bResultValid;
	}

	virtual UE::Geometry::EBackgroundComputeTaskStatus GetLastComputeStatus() const override
	{
		return LastComputeStatus;
	}

	virtual void EnableWireframe(bool bEnable) override {}
	virtual int GetNumVertices() const override { return 0; }
	virtual int GetNumTriangles() const override { return 0; }
	virtual UObject* AsObject() override { return this; }
	virtual TSet<FName>& GetRebuildTags() override { return RebuildTags; }
	virtual const TSet<FName>& GetRebuildTags() const override { return RebuildTags; }

	/** The last finished scope, or null when the op produced nothing (failed / layer disabled). Read by
	 *  IRoadMeshBuildHost::TryCommitRoadSnapshot; check HaveValidNonEmptyResult() for freshness. */
	const FRoadSnapshotScope* PeekResult() const { return CurrentResult.Get(); }

protected:
	/** Weak interface reference to the build host (weak by design — the host owns this compute). */
	TWeakInterfacePtr<IRoadMeshBuildHost> Host;
	TWeakPtr<MetaRoad::FRoadComputePipeline> RoadComputePipeline;

	// state flag, if true then we have valid result
	bool bResultValid = false;

	// current result value
	TUniquePtr<FRoadSnapshotScope> CurrentResult;

	TUniquePtr<FactoryType> OwnedFactory;
	TUniquePtr<ComputeSourceType> BackgroundCompute;

	UE::Geometry::EBackgroundComputeTaskStatus LastComputeStatus = UE::Geometry::EBackgroundComputeTaskStatus::NotComputing;

	TSet<FName> RebuildTags;

	// update CurrentResult if a new result is available from BackgroundCompute, and fire relevant signals
	void UpdateResults()
	{
		if (BackgroundCompute == nullptr)
		{
			LastComputeStatus = UE::Geometry::EBackgroundComputeTaskStatus::NotComputing;
			return;
		}

		LastComputeStatus = BackgroundCompute->CheckStatus().TaskStatus;
		if (LastComputeStatus == UE::Geometry::EBackgroundComputeTaskStatus::ValidResultAvailable)
		{
			TUniquePtr<OperatorType> ResultOp = BackgroundCompute->ExtractResult();
			CurrentResult = ResultOp->ExtractResult();

			// The RESULT, not the task: a finished task and a produced scope are different facts, and the op
			// abandons itself (SetResult(nullptr)) whenever the triangulation it was handed had failed. Setting
			// this unconditionally made HaveValidNonEmptyResult() true with nothing behind it — so a multi-
			// sub-group actor whose SOUTH scope failed to build committed a set containing only NORTH, cleared
			// bStale and stamped the transform, i.e. declared a partial snapshot complete and fresh. The
			// synchronous path (ComputeSynchronous, above) always spelled it this way; the two had drifted.
			bResultValid = CurrentResult.IsValid();

			OnResultUpdated();
		}
	}

	void OnResultUpdated()
	{
		TryCommitToSourceActor();

		if (Host.IsValid())
		{
			Host->NotifyMeshUpdated();
		}
	}

	/** Offer the fresh result to the source AMetaRoad. Game thread only (UpdateResults runs from the
	 *  pipeline Tick; ComputeSynchronous from the sync hosts). The host refuses while any of the actor's
	 *  pipelines still has pending work, so a commit is always a complete, coherent per-actor set. */
	void TryCommitToSourceActor()
	{
		auto Pipeline = RoadComputePipeline.Pin();
		if (Host.IsValid() && Pipeline && Pipeline->GetTargetActor())
		{
			Host->TryCommitRoadSnapshot(Pipeline->GetTargetActor());
		}
	}
};
