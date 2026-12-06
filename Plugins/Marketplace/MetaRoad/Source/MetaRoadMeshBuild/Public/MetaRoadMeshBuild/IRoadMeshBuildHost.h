/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "Templates/SubclassOf.h"
#include "Templates/Casts.h"
#include "UObject/Interface.h"
#include "TransformTypes.h" // FTransform3d (WriteLayerMesh)
#include "IRoadMeshBuildHost.generated.h"

class UWorld;
class UMaterialInterface;
class UMetaRoadBuildSettings;
class URoadMeshOpPreviewWithBackgroundCompute;
class AActor;
class AMetaRoad;

namespace MetaRoad
{
	class FRoadComputePipeline;
	struct FRoadLayerParams;
	struct FRoadLayerMeshResult;
}

/**
 * Aggregated status of one TickPipelines() pass — consumed by hosts that show build status UI
 * (e.g. the editor mode's preview status button). Pure data, no UI semantics.
 */
struct FRoadMeshBuildTickResult
{
	bool bAnyRebuildStarted = false;
	int  TotalActiveTasks = 0;
	bool bHasFailed = false;
	bool bHasWarnings = false;
	bool bReportShown = false;
};

UINTERFACE(MinimalAPI)
class URoadMeshBuildHost : public UInterface
{
	GENERATED_BODY()
};

/**
 * IRoadMeshBuildHost
 *
 * Reusable road-mesh build engine + host contract. Owns the FRoadComputePipeline stack and drives
 * its lifecycle (build / tick / rebuild / cancel), so the async UMetaRoadBakeHost, the live
 * UMetaRoadPreviewManager, the URoadProfilePreviewBuilder and a future road ActorComponent share one
 * implementation instead of each re-driving the pipelines.
 *
 * Declared as a UE UInterface (URoadMeshBuildHost) so implementers are discoverable via Cast<>,
 * TScriptInterface and GetComponentByInterface(). It stays a non-UObject mixin (UObject hosts already
 * inherit UObject; only one UObject base is allowed), so its state (RoadComputePipelines) is plain
 * C++ — the UObjects inside each pipeline are GC-rooted by TStrongScriptInterface, not by this class.
 *
 * Contract methods (pure virtual) are implemented by the concrete host; engine methods are concrete
 * and operate on RoadComputePipelines.
 */
class METAROADMESHBUILD_API IRoadMeshBuildHost
{
	GENERATED_BODY()

public:
	// ---- Host contract (implemented by the concrete UObject host) ----

	/** World the preview meshes are placed in. */
	virtual UWorld* GetTargetWorld() const = 0;

	/** Invalidate any viewport showing the preview. */
	virtual void NotifyMeshUpdated() = 0;

	/** Material shown on the preview mesh while a background compute is running (may be null). */
	virtual UMaterialInterface* GetWorkingMaterial() = 0;

	/** Whether newly created preview meshes start in wireframe. The live-preview host answers from its
	 *  visibility settings; default off. (Runtime-safe replacement for the compute wrapper reading the
	 *  editor settings CDO directly.) */
	virtual bool IsPreviewWireframeEnabled() const { return false; }

	/** Build settings holder an actor's preview/build sources all its property sets from (triangulation +
	 *  layers). Default is the actor's own per-actor UMetaRoadBuildSettings (null only for non-AMetaRoad
	 *  targets or a road with no authored holder — consumers then fall back to CDO defaults). Hosts may
	 *  override to redirect: e.g. UMetaRoadPreviewManager returns a transient working copy while editing in
	 *  the Preset sub-mode, so edits preview without touching the actor's real settings until Apply. */
	virtual UMetaRoadBuildSettings* GetBuildSettingsForActor(AMetaRoad* Actor) const;

	/** Fill the build-params bundle for the given actor — THE channel every build value reaches the pipeline
	 *  through (the params cut). The op factories and compute wrappers read only the bundle, never a property
	 *  set. Default translates whatever GetBuildSettingsForActor answers (MetaRoad::FillParamsFromBuildSettings
	 *  — a null/partial holder falls back to CDO defaults per set), so the editor hosts need no override; a
	 *  runtime host overrides to fill it from game data with no settings objects at all. Called on the game
	 *  thread, once per operator creation — keep it cheap and side-effect-light. */
	virtual void FillBuildParams(AMetaRoad* Actor, MetaRoad::FRoadLayerParams& Out) const;

	/** UObject used as NewObject<>() outer / GC root and as a weak validity guard. */
	UObject* GetHostObject() { return Cast<UObject>(this); }

	/** When true, GenerateAssets() materializes the layer meshes as TRANSIENT UStaticMeshes (in the transient
	 *  package, no disk asset / asset-registry / autosave) instead of persistent content assets. Used by the
	 *  FBX "From scratch" export host, which builds geometry in RAM only. Default false (normal bake/preview). */
	virtual bool WantsTransientMeshOutput() const { return false; }

	/** Write ONE finished, fully unpacked mesh piece out (RoadLayerMeshResult.h — the geometry is already in
	 *  TargetActor space, split by group, with materials resolved; called once per piece). THE HOST decides
	 *  what the output artifact IS — this is the output-artifact ladder:
	 *    - override and consume Result.Mesh directly (raw FDynamicMesh3 — full control);
	 *    - forward to a runtime writer: MetaRoad::CreateLayerDynamicMeshComponent (live, collision-capable —
	 *      the recommended runtime default) or MetaRoad::CreateLayerTransientStaticMesh (static draw path)
	 *      in RoadLayerMeshWriters.h;
	 *    - forward to the editor's MetaRoad::WriteLayerMeshToActor for CONTENT assets (bake / FBX hosts do).
	 *  Default (a host that never generates output): drop the piece with a warning and report failure. */
	virtual bool WriteLayerMesh(MetaRoad::FRoadLayerMeshResult&& Result, AActor* TargetActor);

	/** Whether this host's finished road-snapshot results may be committed onto the source AMetaRoad
	 *  (AMetaRoad::RoadSnapshot). Hosts building from settings that are NOT the actor's committed ones
	 *  (Preset working copies) or building transient throwaway roads (FBX export, profile preview)
	 *  return false — their results must not overwrite the actor's stored data. */
	virtual bool ShouldCommitRoadSnapshot() const { return true; }

	/** The PER-ACTOR half of the same gate, asked by TryCommitRoadSnapshot for the road about to be written.
	 *  Separate from the host-wide answer above because one host may build several roads of different
	 *  provenance: THE PRODUCER PRECEDENCE RULE lives here — a runtime build must not overwrite the snapshot
	 *  of a road authored in the editor, which is stored user data a packaged game cannot reproduce (its
	 *  editor-only features and attributes are not there to rebuild from). Default: whatever the host-wide
	 *  answer is, so every editor host keeps its behaviour. */
	virtual bool CanCommitSnapshotForActor(AMetaRoad* Actor) const { return ShouldCommitRoadSnapshot(); }

	// ---- Reusable build engine (operates on RoadComputePipelines) ----

	/** Build the pipeline stack from the given AMetaRoad actors (one scope per distinct SubGroup). Splines
	 *  living on non-AMetaRoad actors are not accepted here, so they never enter the build pipeline. */
	void SetSplineActors(const TArray<TWeakObjectPtr<AMetaRoad>>& SplineActors);

	/** Initialize every built pipeline (wires the compute stack against this host). */
	void InitializePipelines();

	/** Queue a full rebuild of every pipeline on its next tick. */
	void RequestRebuildAll();

	/** Build every pipeline synchronously on the calling thread (no background threading, no ticks). */
	void BuildAllSynchronous();

	/** Mark EVERY pipeline of the given actor dirty (deferred rebuild). An actor with more than one
	 *  distinct SubGroup owns one pipeline per sub-group, and an invalidation is actor-scoped — it does
	 *  not say which sub-group changed — so all of them must be dirtied. */
	void MarkActorDirty(AActor* Actor);

	/** Drive one frame of every pipeline; fills Out with aggregate status. Returns bAnyRebuildStarted. */
	bool TickPipelines(float DeltaTime, FRoadMeshBuildTickResult& Out);

	/** Cancel all active background computes (does not clear the pipeline array). */
	void CancelAllPipelines();

	/** Commit the finished road-snapshot results of the given actor's pipelines into
	 *  AMetaRoad::RoadSnapshot — the ONE write path for that property. Called by the snapshot compute on
	 *  every finished result (async and synchronous alike); refuses (returns false) until EVERY pipeline
	 *  of the actor is quiet and holds a fresh snapshot result, so a commit is always a complete,
	 *  coherent per-actor set. A commit replaces all scopes, clears bStale, bumps Revision, notifies PCG,
	 *  then hands the host-side tail to OnRoadSnapshotCommitted (editor hosts flag the package for save
	 *  there — deliberately MarkPackageDirty, never Modify(): derived data must not enter the undo buffer). */
	bool TryCommitRoadSnapshot(AMetaRoad* Actor);

	/** The host-side tail of a successful snapshot commit. The shared path has already written the scopes
	 *  and notified PCG; editor hosts route this to MetaRoad::NotifyRoadSnapshotCommittedInEditor (package
	 *  dirty + out-of-date notice kick + GeneratedMesh landscape fit). Default no-op — a runtime producer
	 *  has no package to dirty and no editor subsystems to kick. */
	virtual void OnRoadSnapshotCommitted(AMetaRoad* Actor) {}

	/** Release the pipeline stack. */
	void ResetPipelines() { RoadComputePipelines.Reset(); }

	const TArray<TSharedPtr<MetaRoad::FRoadComputePipeline>>& GetPipelines() const { return RoadComputePipelines; }

protected:
	/** Plain C++ state (not a UPROPERTY): pipelines hold GC-rooting TStrongScriptInterface computes. */
	TArray<TSharedPtr<MetaRoad::FRoadComputePipeline>> RoadComputePipelines;
};
