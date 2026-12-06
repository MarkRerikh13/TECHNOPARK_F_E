/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "EditorMode/MetaRoadPreviewManager.h"
#include "Engine/World.h"
#include "Editor.h"
#include "MetaRoadActor.h"
#include "RoadSnapshot.h" // the contours the boundary overlay draws — the same ones every consumer reads
#include "MetaRoadMeshBuild/RoadComputePipeline.h"
#include "MetaRoadMeshBuild/MetaRoadBuildSettings.h"
#include "SceneManagement.h" // FPrimitiveDrawInterface, SDPG_World
#include "MetaRoadMeshBuild/MetaRoadBuildSettingsBase.h" // UMetaRoadBuildSettingsBase::GetOnModified
#include "EditorMode/MetaRoadSnapshotBuildHost.h" // NotifyRoadSnapshotCommittedInEditor
#include "EditorMode/MetaRoadVisibilitySettings.h" // IsPreviewWireframeEnabled
#include "MetaRoadSubsystem.h" // RequestSeamInvalidation -- settings edits bypass MarkRoadDirty
#include "MetaRoadTypes.h" // FMetaRoadDelegates::OnMetaRoadDirtyDelegate

#include UE_INLINE_GENERATED_CPP_BY_NAME(MetaRoadPreviewManager)

void UMetaRoadPreviewManager::Initialize(UWorld* InWorld)
{
	PreviewWorld = InWorld;

	// Auto-rebuild the affected preview whenever an AMetaRoad or any of its components changes.
	RoadDirtyHandle = FMetaRoadDelegates::OnMetaRoadDirtyDelegate.AddUObject(this, &UMetaRoadPreviewManager::OnMetaRoadDirty);
}

void UMetaRoadPreviewManager::OnMetaRoadDirty(const FMetaRoadDirtyEvent& Event)
{
	// The whole point of the actor-scoped channel: the preview does not care WHICH component changed,
	// only which road it belongs to. Rebuilds are coalesced per frame by FRoadComputePipeline::Tick.
	MarkActorDirty(Event.Road);
}

void UMetaRoadPreviewManager::SetPreviewActors(const TArray<TWeakObjectPtr<AMetaRoad>>& Actors)
{
	PreviewedActors = Actors;
	Reconcile();
}

void UMetaRoadPreviewManager::SetPresetEditing(bool bEnable)
{
	if (bPresetEditing == bEnable)
	{
		return;
	}
	// BEFORE the flag flips and before Reconcile drops the copies: EndPresetSession reads WorkingActors, and
	// the rebuild it asks for has to be queued while the pipelines still exist to receive it.
	if (!bEnable)
	{
		EndPresetSession();
	}
	bPresetEditing = bEnable;
	Reconcile();
}

void UMetaRoadPreviewManager::EndPresetSession()
{
	for (const TWeakObjectPtr<AMetaRoad>& ActorWeak : WorkingActors)
	{
		AMetaRoad* Road = ActorWeak.Get();
		if (IsValid(Road) && Road->GetWorld())
		{
			MetaRoad::MarkRoadDirty(Road);
		}
	}
}

void UMetaRoadPreviewManager::SetMeshPreviewEnabled(bool bEnable)
{
	if (bMeshPreviewEnabled == bEnable)
	{
		return;
	}
	bMeshPreviewEnabled = bEnable;
	// Reconcile rebuilds or tears down the pipelines to match, while leaving the preset working copies (and
	// their in-progress edits) untouched — so toggling the view does not disturb the preset-editing session.
	Reconcile();
}

void UMetaRoadPreviewManager::Reconcile()
{
	// Two independent concerns share the selected-actor set:
	//   * Preset session (working copies) — alive while Preset editing, INDEPENDENT of the view.
	//   * Mesh preview pipelines — built only while mesh preview (Preview view) is enabled.
	// Keeping them separate lets the Preset panel (and its preset dropdown) keep working after the user
	// toggles the view to Schematic: only the pipelines are torn down; the working copies survive.

	TeardownPipelines();

	if (PreviewedActors.Num() == 0 || !PreviewWorld.IsValid())
	{
		ClearWorkingCopies();
		return;
	}

	// Ensure each previewed AMetaRoad has its real per-actor holder + property sets on the game thread
	// (so the background triangulation factory only ever reads them).
	for (const TWeakObjectPtr<AMetaRoad>& Actor : PreviewedActors)
	{
		if (UMetaRoadBuildSettings* Settings = UMetaRoadBuildSettings::GetForActor(Actor.Get(), /*bCreateIfMissing=*/true))
		{
			Settings->EnsureDefaultPropertySets();
		}
	}

	// Preset editing previews from transient working copies; otherwise from the actors' real holders.
	if (bPresetEditing)
	{
		SyncWorkingCopies();
	}
	else
	{
		ClearWorkingCopies();
	}

	RefreshSubscriptions();

	// The mesh pipelines only exist while the Preview view is showing them.
	if (bMeshPreviewEnabled)
	{
		SetSplineActors(PreviewedActors);
		InitializePipelines();
		RequestRebuildAll();
	}
}

void UMetaRoadPreviewManager::ClearPreview()
{
	// Leaving the mode with a preset session open is an ABANDON like any other — and this is the path that
	// reaches the level being closed or changed, i.e. the one chance to stale a road before its snapshot is
	// saved. bPresetEditing is reset here too: "full teardown" that leaves it set was a latent trap, since
	// the next session would start believing a preset was already in progress.
	EndPresetSession();
	bPresetEditing = false;

	TeardownPipelines();
	ClearWorkingCopies();
	PreviewedActors.Reset();
	bMeshPreviewEnabled = false;
}

void UMetaRoadPreviewManager::CancelPreviewBuild()
{
	// Stop the background computes but keep the pipelines (and their preview meshes) alive so the preview
	// isn't torn down. Must NOT use CancelAllPipelines() here — that calls Cancel() on each layer, which
	// destroys its PreviewMesh; the next Tick() would then dereference the null mesh and crash. Use the
	// per-pipeline CancelActiveComputes() (CancelCompute() under the hood, mesh-preserving) instead.
	for (const TSharedPtr<MetaRoad::FRoadComputePipeline>& Pipeline : GetPipelines())
	{
		if (Pipeline.IsValid())
		{
			Pipeline->CancelActiveComputes();
		}
	}

	// Force the status off InProgress — Tick only settles the status while work is active, so without this
	// the throbber/Cancel button would linger. Idle hides the status icon and reverts the toolkit button to
	// Update; a subsequent RequestRebuildAll re-drives the pipelines from scratch.
	PreviewStatus = EMetaRoadPreviewStatus::Idle;
	bOpWasJustUpdated = false;
}

void UMetaRoadPreviewManager::TeardownPipelines()
{
	UnsubscribeFromBuildSettings();
	CancelAllPipelines();
	ResetPipelines();
	PreviewStatus = EMetaRoadPreviewStatus::Idle;
	bOpWasJustUpdated = false;
}

void UMetaRoadPreviewManager::SyncWorkingCopies()
{
	// Reconcile the working copies with PreviewedActors, PRESERVING existing copies (and any in-progress
	// preset edits) for actors that are still previewed. Only newly-added actors get a fresh transient copy;
	// copies for removed actors are dropped. Preserving copies is what lets the preset-editing session (and
	// the user's unsaved edits) survive a Schematic<->Preview view toggle, which tears down/rebuilds the mesh
	// pipelines around it. WorkingSettings/WorkingActors are kept index-aligned.
	TArray<TObjectPtr<UMetaRoadBuildSettings>> NewSettings;
	TArray<TWeakObjectPtr<AMetaRoad>> NewActors;
	NewSettings.Reserve(PreviewedActors.Num());
	NewActors.Reserve(PreviewedActors.Num());

	for (const TWeakObjectPtr<AMetaRoad>& ActorWeak : PreviewedActors)
	{
		AMetaRoad* Road = ActorWeak.Get();
		if (!Road)
		{
			continue;
		}

		// Reuse the existing working copy for this actor if we already have one (keeps its edits).
		const int32 ExistingIdx = WorkingActors.IndexOfByKey(Road);
		if (WorkingSettings.IsValidIndex(ExistingIdx) && WorkingSettings[ExistingIdx])
		{
			NewSettings.Add(WorkingSettings[ExistingIdx]);
			NewActors.Add(Road);
			continue;
		}

		UMetaRoadBuildSettings* Real = UMetaRoadBuildSettings::GetForActor(Road, /*bCreateIfMissing=*/true);
		if (!Real)
		{
			continue;
		}
		Real->EnsureDefaultPropertySets();

		// Transient deep copy (outered to this manager) — edited + previewed without touching the actor.
		UMetaRoadBuildSettings* Working = DuplicateObject<UMetaRoadBuildSettings>(Real, this);
		NewSettings.Add(Working);
		NewActors.Add(Road);
	}

	WorkingSettings = MoveTemp(NewSettings);
	WorkingActors = MoveTemp(NewActors);
}

void UMetaRoadPreviewManager::ClearWorkingCopies()
{
	WorkingSettings.Reset();
	WorkingActors.Reset();
}

void UMetaRoadPreviewManager::RefreshSubscriptions()
{
	UnsubscribeFromBuildSettings();

	// Listen for Details edits of the active source so the preview rebuilds (the manager is not a
	// UInteractiveTool, so it gets no OnPropertyModified from the tools framework).
	auto SubscribeHolder = [this](UMetaRoadBuildSettings* Holder)
	{
		if (!Holder)
		{
			return;
		}
		for (const TObjectPtr<UMetaRoadBuildSettingsBase>& PropertySet : Holder->PropertySets)
		{
			if (PropertySet)
			{
				PropertySet->GetOnModified().AddUObject(this, &UMetaRoadPreviewManager::OnBuildSettingModified);
				SubscribedPropertySets.Add(PropertySet);
			}
		}
	};

	if (bPresetEditing)
	{
		for (const TObjectPtr<UMetaRoadBuildSettings>& Working : WorkingSettings)
		{
			SubscribeHolder(Working);
		}
	}
	else
	{
		for (const TWeakObjectPtr<AMetaRoad>& Actor : PreviewedActors)
		{
			SubscribeHolder(UMetaRoadBuildSettings::GetForActor(Actor.Get(), /*bCreateIfMissing=*/false));
		}
	}
}

TArray<UObject*> UMetaRoadPreviewManager::GetWorkingSettingsObjects() const
{
	TArray<UObject*> Objects;
	for (const TObjectPtr<UMetaRoadBuildSettings>& Working : WorkingSettings)
	{
		if (Working)
		{
			Objects.Add(Working);
		}
	}
	return Objects;
}

void UMetaRoadPreviewManager::ApplyWorkingToSelected()
{
	for (int32 Index = 0; Index < WorkingActors.Num(); ++Index)
	{
		AMetaRoad* Road = WorkingActors[Index].Get();
		UMetaRoadBuildSettings* Working = WorkingSettings.IsValidIndex(Index) ? WorkingSettings[Index].Get() : nullptr;
		if (!Road || !Working)
		{
			continue;
		}

		// Commit: replace the actor's real settings with a copy of the working settings + flag for save.
		Road->Modify();
		Road->BuildSettings = DuplicateObject<UMetaRoadBuildSettings>(Working, Road);
		Road->MarkPackageDirty();

		// AND SAY SO. A build-settings edit does not go through MarkRoadDirty at all — the property sets
		// route straight into the pipeline through GetOnModified — so without this line Apply changed what
		// the road is built FROM while leaving bStale exactly as it was. A road whose last commit predates
		// the preset therefore reported itself "Up to date" with a snapshot built from the OLD settings:
		// wrong data, and silent from every direction, since the preview mesh visibly matches the new
		// settings. Raising it here makes the road honest and gets it rebuilt and re-committed by the same
		// channel every other edit uses.
		MetaRoad::MarkRoadDirty(Road);
	}
}

UMetaRoadBuildSettings* UMetaRoadPreviewManager::GetBuildSettingsForActor(AMetaRoad* Actor) const
{
	if (bPresetEditing)
	{
		for (int32 Index = 0; Index < WorkingActors.Num(); ++Index)
		{
			if (WorkingActors[Index].Get() == Actor)
			{
				return WorkingSettings.IsValidIndex(Index) ? WorkingSettings[Index].Get() : nullptr;
			}
		}
	}
	// The interface default resolves the actor's own holder; only the Preset redirect above is ours.
	// (FillBuildParams needs no override either — the default translates through THIS resolution, so the
	// bundle previews the uncommitted working copy exactly as the direct property-set reads used to.)
	return IRoadMeshBuildHost::GetBuildSettingsForActor(Actor);
}

void UMetaRoadPreviewManager::OnRoadSnapshotCommitted(AMetaRoad* Actor)
{
	MetaRoad::NotifyRoadSnapshotCommittedInEditor(Actor);
}

bool UMetaRoadPreviewManager::IsPreviewWireframeEnabled() const
{
	return UMetaRoadVisibilitySettings::Get()->bShowWireframe;
}

void UMetaRoadPreviewManager::UnsubscribeFromBuildSettings()
{
	for (const TWeakObjectPtr<UMetaRoadBuildSettingsBase>& PropertySet : SubscribedPropertySets)
	{
		if (PropertySet.IsValid())
		{
			PropertySet->GetOnModified().RemoveAll(this);
		}
	}
	SubscribedPropertySets.Reset();
}

void UMetaRoadPreviewManager::OnBuildSettingModified(UObject* PropertySet, FProperty* Property)
{
	if (!PropertySet || !Property)
	{
		return;
	}

	// Resolve the actor that owns the modified property set: via the working-copy map while Preset editing,
	// otherwise via the holder's actor outer. Rebuild only that actor's pipeline for the changed layer.
	AActor* OwningActor = nullptr;
	if (bPresetEditing)
	{
		UMetaRoadBuildSettings* Holder = Cast<UMetaRoadBuildSettings>(PropertySet->GetOuter());
		const int32 Index = WorkingSettings.IndexOfByKey(Holder);
		if (WorkingActors.IsValidIndex(Index))
		{
			OwningActor = WorkingActors[Index].Get();
		}
	}
	else
	{
		OwningActor = PropertySet->GetTypedOuter<AActor>();
	}

	if (!OwningActor)
	{
		return;
	}

	for (const TSharedPtr<MetaRoad::FRoadComputePipeline>& Pipeline : GetPipelines())
	{
		if (Pipeline.IsValid() && Pipeline->GetTargetActor() == OwningActor)
		{
			Pipeline->HandlePropertyModified(*Property);
		}
	}

	// AND THE ROADS JOINED TO IT. A build-settings edit never goes through MetaRoad::MarkRoadDirty at all --
	// it arrives on this OnModified channel and rebuilds the owning actor's own pipelines, which is why the
	// seam cascade cannot see it. Some of these settings ARE seam inputs: UV0Scale / UV1Scale /
	// DefaultUVDensity feed the neighbour's texture origin, and Triangle Size decides whether the two sides
	// subdivide the shared edge the same way.
	//
	// NOT while Preset editing: the walk reads each actor's COMMITTED settings, so a working copy legitimately
	// propagates nothing until ApplyWorkingToSelected, which goes through MarkRoadDirty like any edit.
	if (!bPresetEditing)
	{
		if (AMetaRoad* Road = Cast<AMetaRoad>(OwningActor))
		{
			if (UWorld* World = Road->GetWorld())
			{
				if (UMetaRoadSubsystem* Subsystem = World->GetSubsystem<UMetaRoadSubsystem>())
				{
					Subsystem->RequestSeamInvalidation(Road);
				}
			}
		}
	}
}

void UMetaRoadPreviewManager::SetWireframe(bool bEnable)
{
	for (const TSharedPtr<MetaRoad::FRoadComputePipeline>& Pipeline : GetPipelines())
	{
		if (Pipeline.IsValid())
		{
			Pipeline->SetWireframe(bEnable);
		}
	}
}

void UMetaRoadPreviewManager::Tick(float DeltaTime)
{
	FRoadMeshBuildTickResult Result;
	TickPipelines(DeltaTime, Result);

	// Map the aggregate tick result to a status (mirrors UTriangulateRoadTool::OnTick).
	if (GetPipelines().Num() == 0)
	{
		PreviewStatus = EMetaRoadPreviewStatus::Idle;
	}
	else if (Result.bAnyRebuildStarted)
	{
		PreviewStatus = EMetaRoadPreviewStatus::InProgress;
	}
	else if (bOpWasJustUpdated || Result.bReportShown)
	{
		if (Result.TotalActiveTasks > 0)
		{
			PreviewStatus = EMetaRoadPreviewStatus::InProgress;
		}
		else if (Result.bHasFailed)
		{
			PreviewStatus = EMetaRoadPreviewStatus::Error;
		}
		else if (Result.bHasWarnings)
		{
			PreviewStatus = EMetaRoadPreviewStatus::Warning;
		}
		else
		{
			PreviewStatus = EMetaRoadPreviewStatus::Success;
		}
	}

	bOpWasJustUpdated = false;
}

void UMetaRoadPreviewManager::RenderDebugLines(FPrimitiveDrawInterface* PDI, bool bDrawBoundaries) const
{
	if (!PDI)
	{
		return;
	}
	for (const TSharedPtr<MetaRoad::FRoadComputePipeline>& Pipeline : GetPipelines())
	{
		if (!Pipeline.IsValid())
		{
			continue;
		}
		// Boundaries: THE SNAPSHOT'S contours, which is what every consumer of this road will read — Get Road
		// Boundary, the ZoneGraph export, the projector's distance-to-edge.
		//
		// It used to draw FRoadTriangulationData::Boundaries instead, and those are a DIFFERENT set: they come
		// from OpUtils::FindBoundaries, which deletes nested contours by construction, while the snapshot walks
		// FMeshRegionBoundaryLoops and keeps the holes. So the overlay showed a roundabout as a filled disc
		// while every consumer saw the ring — an overlay that disagrees with the data it is meant to reveal is
		// worse than no overlay, because it is believed.
		//
		// No fallback to the build data when the snapshot is absent: a fallback IS the second source of truth
		// this removes. Nothing is drawn until the build commits, which in Preview is the next rebuild.
		if (bDrawBoundaries)
		{
			if (const AMetaRoad* Actor = Pipeline->GetTargetActor())
			{
				for (const FRoadSnapshotScope& Scope : Actor->RoadSnapshot.Scopes)
				{
					if (Scope.SubGroup != Pipeline->GetSubGroup())
					{
						continue;
					}
					for (const FRoadSnapshotBoundary& Boundary : Scope.Boundaries)
					{
						// A hole is drawn in its own colour: "the road has a hole here" and "the road ends
						// here" are different facts, and the overlay exists to tell them apart.
						const FLinearColor Color = Boundary.bIsHole ? FLinearColor::Yellow : FLinearColor::Blue;
						const int32 NumPoints = Boundary.VertexIDs.Num();
						for (int32 i = 0; i < NumPoints; ++i)
						{
							// A contour is a RING: the closing segment is implied by the storage, not stored,
							// so the wrap is drawn rather than left as a visible gap.
							const FVector A = Scope.BoundaryPointWorld(Boundary, i);
							const FVector B = Scope.BoundaryPointWorld(Boundary, (i + 1) % NumPoints);
							PDI->DrawTranslucentLine(A, B, Color, SDPG_Foreground, 4.0f, 10000.0f, true);
							PDI->DrawPoint(A, FColor::White, 10.0f, SDPG_Foreground);
						}
					}
				}
			}
		}

		// DebugDraw buffer: always drained. Operators only fill it when their own debug toggle is on (e.g.
		// FSplineMeshOp's bDrawRefSplines), so this is empty otherwise. Each batch carries its own
		// color/thickness. Drained THROUGH the pipeline: this drawer has no business holding the build's
		// working set, and after the contours moved to the snapshot it no longer does.
		Pipeline->ForEachDebugLineBatch(
			[PDI](const TArray<TPair<FVector, FVector>>& Lines, const FColor& Color, float Thickness)
			{
				const FLinearColor LineColor(Color);
				for (const TPair<FVector, FVector>& Line : Lines)
				{
					PDI->DrawTranslucentLine(Line.Key, Line.Value, LineColor, SDPG_Foreground, Thickness, 10000.0f, true);
				}
			});
	}
}

UWorld* UMetaRoadPreviewManager::GetTargetWorld() const
{
	return PreviewWorld.Get();
}

void UMetaRoadPreviewManager::NotifyMeshUpdated()
{
	bOpWasJustUpdated = true;
	if (GEditor)
	{
		GEditor->RedrawLevelEditingViewports(false);
	}
}

void UMetaRoadPreviewManager::BeginDestroy()
{
	FMetaRoadDelegates::OnMetaRoadDirtyDelegate.Remove(RoadDirtyHandle);
	RoadDirtyHandle.Reset();

	TeardownPipelines();
	ClearWorkingCopies();
	Super::BeginDestroy();
}
