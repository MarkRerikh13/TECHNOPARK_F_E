/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "UObject/Object.h"
#include "MetaRoadMeshBuild/IRoadMeshBuildHost.h"
#include "MetaRoadPreviewManager.generated.h"

class UWorld;
class UMetaRoadBuildSettingsBase;
class UMaterialInterface;
class UMetaRoadBuildSettings;
class AActor;
class AMetaRoad;
class FProperty;
struct FMetaRoadDirtyEvent;

/** Aggregated live-preview build status, shown by the toolkit's preview status icon button. */
enum class EMetaRoadPreviewStatus : uint8
{
	Idle,
	InProgress,
	Error,
	Warning,
	Success
};

/**
 * UMetaRoadPreviewManager
 *
 * Mode-owned IRoadMeshBuildHost that drives live road-mesh preview for the selected AMetaRoad
 * actors directly in the level viewport while UMetaRoadEditorMode is in Preview display mode.
 *
 * Mirrors URoadProfilePreviewBuilder, but targets real level actors instead of a synthetic preview
 * actor. It never writes assets (GenerateAssets()/Shutdown() are never called) — committing the
 * result is the separate Bake action. Build settings are sourced per-AMetaRoad via
 * GetBuildSettingsForActor (the actor's own UMetaRoadBuildSettings, or a working copy in Preset mode).
 */
UCLASS()
class UMetaRoadPreviewManager : public UObject, public IRoadMeshBuildHost
{
	GENERATED_BODY()

public:
	// The five methods a preset session is made of carry METAROADEDITOR_API so MetaRoadTests can drive one
	// (MetaRoad.Snapshot.PresetApplyStales). The direction is INWARD, as everywhere else in this plugin: the
	// suite reaches in to ask a question, and nothing outside the editor module should depend on the answer.

	/** Set the level world and create the default triangulation properties. */
	METAROADEDITOR_API void Initialize(UWorld* InWorld);

	/** Set the AMetaRoad actors the preview follows and reconcile the state. An empty array clears both the
	 *  mesh pipelines and the preset working copies. */
	METAROADEDITOR_API void SetPreviewActors(const TArray<TWeakObjectPtr<AMetaRoad>>& Actors);

	/** Toggle whether the mesh-preview pipelines are built (driven by the mode's Schematic/Preview view).
	 *  Turning it off tears the pipelines down but KEEPS the preset-editing session (working copies) alive,
	 *  so the Preset panel + preset dropdown stay functional in Schematic view. */
	void SetMeshPreviewEnabled(bool bEnable);
	bool IsMeshPreviewEnabled() const { return bMeshPreviewEnabled; }

	/** Full teardown (mode Exit): drops the pipeline stack, the preset working copies, and the actor set. */
	void ClearPreview();

	/** Cancel the in-progress background build but keep the (possibly partial) preview meshes and pipeline
	 *  stack — clears the InProgress status so the toolkit reverts the Cancel button back to Update. */
	void CancelPreviewBuild();

	/** Drive the compute pipelines one frame — call from UMetaRoadEditorMode::Tick. */
	void Tick(float DeltaTime);

	bool HasPreview() const { return GetPipelines().Num() > 0; }

	/** Draw each preview pipeline's debug geometry — called from the mode's Render every Preview frame.
	 *  Triangulation boundaries are drawn only when bDrawBoundaries is set; the DebugDraw buffer (e.g. the
	 *  spline-mesh "Draw reference splines" lines) is always drained. Mirrors the former
	 *  UTriangulateRoadTool::Render. */
	void RenderDebugLines(class FPrimitiveDrawInterface* PDI, bool bDrawBoundaries) const;

	/** Toggle wireframe display on every preview pipeline's mesh (global "Show Wireframe" debug option). */
	void SetWireframe(bool bEnable);

	/** Aggregated build status of the current preview (drives the toolkit's preview status icon button). */
	EMetaRoadPreviewStatus GetPreviewStatus() const { return PreviewStatus; }

	// --- Preset editing (the "Preset" Edit sub-mode) ---
	// While enabled, each previewed actor's preview is built from a transient working copy of its build
	// settings (snapshot of the real settings) instead of the actor's real holder. Editing the working
	// copy (in the Preset panel Details) re-previews without touching the actor; ApplyWorkingToSelected
	// commits the working copies into the actors' real settings.

	/** Enable/disable Preset editing for the currently previewed actors (rebuilds the preview). */
	METAROADEDITOR_API void SetPresetEditing(bool bEnable);
	bool IsPresetEditing() const { return bPresetEditing; }

	/** The working-copy holders currently edited — shown in the Preset panel's Details view. */
	METAROADEDITOR_API TArray<UObject*> GetWorkingSettingsObjects() const;

	/** Commit the working copies into each corresponding actor's real MetaRoadBuildSettings (+ dirty). */
	METAROADEDITOR_API void ApplyWorkingToSelected();

	// IRoadMeshBuildHost
	virtual UWorld* GetTargetWorld() const override;
	virtual void NotifyMeshUpdated() override;
	virtual UMaterialInterface* GetWorkingMaterial() override { return nullptr; }
	virtual UMetaRoadBuildSettings* GetBuildSettingsForActor(AMetaRoad* Actor) const override;
	virtual void OnRoadSnapshotCommitted(AMetaRoad* Actor) override;
	virtual bool IsPreviewWireframeEnabled() const override;
	/**
	 * The live preview commits, Preset session or not.
	 *
	 * This used to return `!bPresetEditing`, on the reasoning that a working copy is UNCOMMITTED settings and
	 * its geometry must not overwrite the stored snapshot. The reasoning does not survive contact with the
	 * thing it describes, for three reasons:
	 *
	 *  - A working copy is a PENDING EDIT, exactly like a spline being dragged — and a drag commits a
	 *    snapshot on every rebuild without anyone calling that unsafe. The asymmetry was arbitrary.
	 *  - The snapshot describes THE SURFACE THAT WAS BUILT. In a preset session the built surface IS the
	 *    working copy's, on screen, and it is the surface PCG scatters on and the landscape fits to. Refusing
	 *    to store it does not make the data safer; it makes every consumer read a surface that is not there.
	 *  - The refusal was HOST-WIDE, so one sub-mode silently froze the snapshot of every road the preview
	 *    touched — and it is sticky, since the sub-mode survives until another palette tile is clicked.
	 *
	 * What replaces it is the ABANDON path, which is the only case that was ever really at risk: ending a
	 * preset session without Apply stales every actor that had a working copy (EndPresetSession), so the road
	 * is rebuilt and re-committed from its real settings instead of keeping geometry no setting produces.
	 *
	 * The two hosts that still refuse are a different case entirely: they build throwaway or synthetic roads
	 * (FBX "from scratch", the profile preview), not a road the user is looking at.
	 */
	virtual bool ShouldCommitRoadSnapshot() const override { return true; }

	// UObject
	virtual void BeginDestroy() override;

private:
	/** FMetaRoadDelegates::OnMetaRoadDirtyDelegate handler — rebuilds the dirtied road's pipelines.
	 *  The coarse channel: any change to an AMetaRoad or its components triggers a full rebuild of
	 *  that road. The finer, per-layer channel is OnBuildSettingModified below. */
	void OnMetaRoadDirty(const FMetaRoadDirtyEvent& Event);

	/** Routed from each previewed actor's build-settings property sets (GetOnModified) — rebuilds that
	 *  actor's preview pipeline for the changed layer (mirrors UTriangulateRoadTool::OnPropertyModified). */
	void OnBuildSettingModified(UObject* PropertySet, FProperty* Property);

	/** Drop all GetOnModified subscriptions. */
	void UnsubscribeFromBuildSettings();

	/** Reconcile the manager to its current state (PreviewedActors + bPresetEditing + bMeshPreviewEnabled):
	 *  refreshes the preset working copies (independent of the view) and, only while mesh preview is enabled,
	 *  (re)builds the pipelines. Tears down the previous pipelines/subscriptions first. */
	void Reconcile();
	void TeardownPipelines();

	/** End a preset session: stale every actor that held a working copy, so a preset ABANDONED without Apply
	 *  cannot leave a committed snapshot describing geometry the actor's real settings do not produce. The
	 *  road rebuilds from those real settings and re-commits through the ordinary channel. Harmless after
	 *  Apply (the working copy IS the real settings by then) — one extra rebuild, and honest either way. */
	void EndPresetSession();

	/** Reconcile the working copies with PreviewedActors, preserving existing copies (and their in-progress
	 *  edits) for actors still previewed — so the preset session survives Schematic<->Preview toggles. */
	void SyncWorkingCopies();
	void ClearWorkingCopies();
	void RefreshSubscriptions();

	/** Build-settings property sets we are currently listening to (real holders' or working copies'). */
	TArray<TWeakObjectPtr<UMetaRoadBuildSettingsBase>> SubscribedPropertySets;

	/** Actors currently previewed (the shared input to Reconcile — drives both the preset working copies and,
	 *  while mesh preview is enabled, the pipeline stack). */
	TArray<TWeakObjectPtr<AMetaRoad>> PreviewedActors;

	bool bPresetEditing = false;

	/** Whether the mesh-preview pipelines are currently built. Driven by the mode's view mode (true in
	 *  Preview, false in Schematic). Independent of bPresetEditing, which drives the working copies. */
	bool bMeshPreviewEnabled = false;

	/** Transient working-copy holders (one per previewed AMetaRoad) while Preset editing; index-aligned
	 *  with WorkingActors. UPROPERTY so the duplicated holders + their instanced property sets are rooted. */
	UPROPERTY()
	TArray<TObjectPtr<UMetaRoadBuildSettings>> WorkingSettings;
	TArray<TWeakObjectPtr<AMetaRoad>> WorkingActors;

	UPROPERTY()
	TWeakObjectPtr<UWorld> PreviewWorld;

	// Subscription to FMetaRoadDelegates::OnMetaRoadDirtyDelegate so any road edit auto-rebuilds the
	// affected preview.
	FDelegateHandle RoadDirtyHandle;

	EMetaRoadPreviewStatus PreviewStatus = EMetaRoadPreviewStatus::Idle;
	bool bOpWasJustUpdated = false;
};
