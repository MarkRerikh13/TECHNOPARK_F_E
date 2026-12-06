/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "UObject/Object.h"
#include "MetaRoadMeshBuild/IRoadMeshBuildHost.h"
#include "MetaRoadSnapshotBuildHost.generated.h"

class UWorld;
class UMaterialInterface;
class UMetaRoadBuildSettings;
class AMetaRoad;

/**
 * UMetaRoadSnapshotBuildHost
 *
 * One-shot synchronous IRoadMeshBuildHost behind the actor Details panel's "Update" road-data button:
 * rebuilds an AMetaRoad's stored FRoadSnapshot without the editor mode, a preview or a bake.
 *
 * The build is DATA-ONLY: GetBuildSettingsForActor returns a transient copy of the actor's settings
 * with every mesh layer's bBuild forced off and the snapshot layer forced on, so only the base
 * triangulation and FRoadSnapshotOp actually run (the mesh layers early-out to dummy ops and produce
 * no visible preview meshes). The snapshot lands on the actor through the ordinary commit channel
 * (URoadSnapshotBackgroundCompute::ComputeSynchronous → TryCommitRoadSnapshot).
 *
 * The caller owns the transaction: wrap UpdateRoadSnapshot in FScopedTransaction + Road->Modify()
 * to make the update undoable (the commit itself never calls Modify).
 */
UCLASS(Transient)
class UMetaRoadSnapshotBuildHost : public UObject, public IRoadMeshBuildHost
{
	GENERATED_BODY()

public:
	/** Synchronously rebuild and commit the road's snapshot. Returns true when a commit landed
	 *  (Revision changed); false on failure or when the road produced no data.
	 *
	 *  Exported (the class itself is not, matching the other hosts here) because it is the entry point the
	 *  MetaRoadTests module builds a real road through — the whole snapshot test tier is one call to this. */
	METAROADEDITOR_API bool UpdateRoadSnapshot(AMetaRoad* Road);

	// IRoadMeshBuildHost
	virtual UWorld* GetTargetWorld() const override { return World.Get(); }
	virtual void NotifyMeshUpdated() override {}
	virtual UMaterialInterface* GetWorkingMaterial() override { return nullptr; }
	virtual UMetaRoadBuildSettings* GetBuildSettingsForActor(AMetaRoad* Actor) const override;
	virtual void OnRoadSnapshotCommitted(AMetaRoad* Actor) override;

private:
	UPROPERTY()
	TWeakObjectPtr<UWorld> World;

	/** Transient data-only working copy of the target actor's build settings (mesh layers off,
	 *  snapshot layer on). UPROPERTY so the duplicated holder + its instanced property sets stay rooted
	 *  for the duration of the build. */
	UPROPERTY()
	TObjectPtr<UMetaRoadBuildSettings> DataOnlySettings;

	TWeakObjectPtr<AMetaRoad> SettingsActor;
};

namespace MetaRoad
{
	/**
	 * The EDITOR tail of a successful snapshot commit — the shared IRoadMeshBuildHost::TryCommitRoadSnapshot
	 * has already written the scopes and notified PCG; this flags the actor's package for save
	 * (MarkPackageDirty, deliberately NOT Modify(): derived data must not enter the undo buffer), kicks the
	 * level-wide out-of-date notice, and requests the GeneratedMesh landscape-fit update (PRO). The ONE
	 * implementation every committing editor host routes OnRoadSnapshotCommitted to, so the tails cannot
	 * drift apart.
	 */
	METAROADEDITOR_API void NotifyRoadSnapshotCommittedInEditor(AMetaRoad* Actor);

	/**
	 * Every road in the world whose stored FRoadSnapshot is out of date AND which RebuildRoadSnapshots could
	 * actually bring up to date. The gather half of the pair below — one predicate, so what a UI counts and
	 * what its button fixes cannot diverge.
	 *
	 * Excluded, each because it would otherwise pin a level-wide count at a number no button can bring down:
	 * an actor in a hidden or locked level; one with no URoadSplineComponent (born stale — bStale defaults to
	 * true — and unable to leave that state, since TryCommitRoadSnapshot declines with no pipeline); and one
	 * whose Road Snapshot layer the user switched off.
	 * `InRebuildPending` (optional) additionally excludes roads the preview is about to rebuild or is
	 * rebuilding. That one is not about actionability but about STABILITY: such a road is stale now and
	 * stops being stale when the build lands, so counting it makes the level-wide number toggle once per
	 * build -- at the road's own rate, from milliseconds to a minute, which is why no debounce window could
	 * cover it. It is a parameter rather than a lookup inside so the rule stays testable without a live
	 * editor mode -- `GatherRoadsWithRebuildPending` is the short half that needs one.
	 */
	METAROADEDITOR_API void GatherOutOfDateRoads(UWorld* World, TArray<AMetaRoad*>& Out,
		const TSet<AMetaRoad*>* InRebuildPending = nullptr);

	/**
	 * How many AMetaRoad actors this World Partition world has that are NOT loaded right now. Zero for a
	 * world that is not partitioned, and zero when everything is loaded.
	 *
	 * EVERY road-wide pass in the editor is a TActorIterator, which walks loaded actors only — so under
	 * World Partition each of them silently means "of the roads currently in memory". That is harmless for
	 * a count in a notice and fatal for the ZoneGraph export, which REPLACES a level-wide storage with what
	 * it found. This is the number that tells the two apart, and it is read from the actor descriptors, so
	 * asking it loads nothing.
	 */
	METAROADEDITOR_API int32 CountUnloadedRoadActors(const UWorld* World);

	/**
	 * The roads whose live preview has a rebuild QUEUED OR RUNNING. Empty outside the Meta Road mode, and
	 * naturally scoped to what the user is working on -- the preview only holds pipelines for the SELECTED
	 * actors.
	 *
	 * Queued matters as much as running, and asking `CountActiveTasks()` instead leaves a real hole:
	 * MetaRoad::MarkRoadDirty raises bStale and reaches Pipeline::MarkDirty in ONE synchronous call stack,
	 * but the compute itself does not start until that pipeline's next Tick. A scan landing in between would
	 * see a stale road with nothing running and count it -- the flicker, one frame wide. `HasPendingWork()`
	 * closes it, and is the SAME predicate IRoadMeshBuildHost::TryCommitRoadSnapshot gates the commit on, so
	 * "counted" and "committable" cannot drift apart.
	 */
	METAROADEDITOR_API void GatherRoadsWithRebuildPending(UWorld* World, TSet<AMetaRoad*>& Out);

	/**
	 * Rebuild the stored FRoadSnapshot of every road in `Roads`, on the game thread, inside ONE transaction.
	 * Returns how many of them are up to date afterwards (measured with FRoadSnapshot::IsOutOfDate, NOT with
	 * UpdateRoadSnapshot's return value — that one only reports whether Revision moved).
	 *
	 * Modify() is called BEFORE each build because the commit lands from inside BuildAllSynchronous
	 * (TryCommitRoadSnapshot) and records no undo state of its own.
	 *
	 * bAllowCancel puts a Cancel button on the slow-task dialog, for callers whose set is unbounded (the
	 * level-wide actionable message). A cancelled run keeps what it already committed — a partial rebuild is
	 * a valid state, and rolling the finished actors back would be worse than stopping.
	 *
	 * The one implementation behind both the actor Details "Update" button and the actionable message's
	 * "Rebuild" action, so the two cannot drift.
	 */
	METAROADEDITOR_API int32 RebuildRoadSnapshots(TArrayView<AMetaRoad* const> Roads,
		const FText& TransactionLabel, bool bAllowCancel);
}
