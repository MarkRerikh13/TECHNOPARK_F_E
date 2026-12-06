/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "UObject/Object.h"
#include "MetaRoadMeshBuild/IRoadMeshBuildHost.h"
#include "Misc/AsyncTaskNotification.h"
#include "MetaRoadBakeHost.generated.h"

class UWorld;
class UMaterialInterface;
class AMetaRoad;
class AActor;

namespace MetaRoad
{
	/**
	 * Copy the World Partition placement of a source actor onto an actor generated from it.
	 *
	 * The bake spawns its _Gen actor from an empty-actor factory, which gives it the WORLD's defaults:
	 * the default runtime grid, no data layers, no HLOD layer. On a partitioned map that silently
	 * separates the output from its source — a road assigned to a data layer bakes a mesh outside it, and
	 * because the road still references the mesh, World Partition reports that as an ERROR rather than a
	 * mismatch to be tidied later ("references an actor in a different set of runtime data layers").
	 * Different runtime grids fail the same way, and a differing spatially-loaded flag forces both actors
	 * to always-loaded.
	 *
	 * Free function rather than a member so the rule can be tested on two bare actors, with no bake.
	 * A no-op outside World Partition: an unpartitioned world reports no data layers and the defaults
	 * already agree.
	 */
	METAROADEDITOR_API void CopyWorldPartitionPlacement(const AActor& Source, AActor& Target);
}

/**
 * UMetaRoadBakeHost
 *
 * IRoadMeshBuildHost used by the Bake action to (re)generate road mesh assets/actors from the actors'
 * per-actor build settings, mirroring the former UTriangulateRoadTool::Shutdown(Accept).
 *
 * ASYNCHRONOUS: BeginBakeAsync() kicks the background mesh build; the owner ticks TickBake() each frame
 * (it harvests the background compute, updates a cook-style FAsyncTaskNotification, and supports Cancel).
 * When the build finishes, asset generation runs synchronously in one game-thread step: replace-on-
 * regenerate cleanup (Phase 1) + create the generated _Gen output actor and GenerateAssets (Phase 2). It
 * always uses each actor's committed (real) settings — not the Preset working copies.
 */
UCLASS(Transient)
class UMetaRoadBakeHost : public UObject, public IRoadMeshBuildHost
{
	GENERATED_BODY()

public:
	/** Kick the asynchronous bake of the given AMetaRoad actors. Drive it with TickBake() until it returns false. */
	void BeginBakeAsync(UWorld* InWorld, const TArray<TWeakObjectPtr<AMetaRoad>>& Actors);

	/** Advance the async bake one frame. Returns true while still running; false when finished or cancelled
	 *  (the owner should then drop this host). */
	bool TickBake(float DeltaTime);

	bool IsBaking() const { return bBaking; }

	/** True once the most recent bake ran to completion (assets generated), as opposed to being cancelled or
	 *  aborted. Read by the owner after TickBake() returns false to decide whether to exit the mode. */
	bool DidComplete() const { return bCompleted; }

	/** Delete the generated _Gen actor(s) and their mesh assets for the given road actors (the cleanup the
	 *  Bake replace-on-regenerate step does), without generating anything. Always clears (ignores the
	 *  bReplaceOnRegenerate flag). Returns the number of actors cleared. */
	static int32 ClearGenerated(const TArray<TWeakObjectPtr<AMetaRoad>>& Actors);

	// IRoadMeshBuildHost
	virtual UWorld* GetTargetWorld() const override { return World.Get(); }
	virtual void NotifyMeshUpdated() override {}
	virtual UMaterialInterface* GetWorkingMaterial() override { return nullptr; }
	// The bake writes real content assets (AssetUtils::CreateMeshObject) — the shared editor writer.
	virtual bool WriteLayerMesh(MetaRoad::FRoadLayerMeshResult&& Result, AActor* TargetActor) override;
	virtual void OnRoadSnapshotCommitted(AMetaRoad* Actor) override;

private:
	// Phase 2: create the generated _Gen output actor(s) + assets. Returns the number of source actors
	// generated; adds any actor whose asset writes failed to OutWriteFailedActors.
	// (Phase 1 replace-on-regenerate cleanup is inlined in the bake step: assets are disposed per CleanStrategy
	// before the undo transaction, then the old _Gen actor is destroyed inside it — see the .cpp.)
	int32 GenerateOutputs(TSet<AMetaRoad*>& OutWriteFailedActors);
	// Common teardown after the async bake finishes or is cancelled.
	void Finish();

	UPROPERTY()
	TWeakObjectPtr<UWorld> World;

	TUniquePtr<FAsyncTaskNotification> Notification;
	TArray<TWeakObjectPtr<AMetaRoad>> BakeActorsList;
	bool bBaking = false;
	bool bRebuildKicked = false;
	bool bCompleted = false; // ran to completion (not cancelled/aborted); not reset by Finish()
};
