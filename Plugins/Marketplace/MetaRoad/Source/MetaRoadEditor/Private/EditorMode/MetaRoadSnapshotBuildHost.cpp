/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "EditorMode/MetaRoadSnapshotBuildHost.h"
#include "MetaRoadMeshBuild/RoadJointWalk.h" // ComputeCrossScopeDigest -- the cross-actor half of "out of date"
#include "MetaRoadMeshBuild/MetaRoadBuildSettings.h"
#include "MetaRoadMeshBuild/MetaRoadBuildSettingsBase.h"
#include "MetaRoadMeshBuild/ToolPropertySets.h"
#include "MetaRoadSnapshotStatusSubsystem.h" // NotifyRoadSnapshotCommittedInEditor: RequestScan on commit
#if METAROAD_PRO
#include "MetaRoadLandscapeSubsystem.h" // GeneratedMesh landscape fit follows the snapshot commit (file deleted in Free)
#include "Landscape.h"                  // ALandscape -- resolving AMetaRoad::Landscape needs the complete type
#endif
#include "MetaRoadActor.h"

#include "Components/RoadSplineComponent.h"
#include "RoadSnapshot.h"

#include "Engine/World.h"
#include "Engine/Level.h"
#include "EngineUtils.h"        // TActorIterator

// Counting the roads a TActorIterator CANNOT see — read from the descriptors, so nothing is loaded.
#include "WorldPartition/WorldPartition.h"
#include "WorldPartition/WorldPartitionHelpers.h"
#include "WorldPartition/WorldPartitionActorDescInstance.h"

#include "LevelUtils.h"         // FLevelUtils::IsLevelLocked
#include "UObject/UnrealType.h" // FindFProperty / FBoolProperty
#include "Misc/ScopedSlowTask.h"
#include "ScopedTransaction.h"

// GatherRoadsWithBuildInFlight only -- it asks the live preview which roads are mid-rebuild.
#include "EditorMode/MetaRoadEditorMode.h"
#include "EditorMode/MetaRoadPreviewManager.h"
#include "MetaRoadMeshBuild/RoadComputePipeline.h"
#include "EditorModeManager.h" // GLevelEditorModeTools

#include UE_INLINE_GENERATED_CPP_BY_NAME(MetaRoadSnapshotBuildHost)

#define LOCTEXT_NAMESPACE "MetaRoadSnapshotBuildHost"

UMetaRoadBuildSettings* UMetaRoadSnapshotBuildHost::GetBuildSettingsForActor(AMetaRoad* Actor) const
{
	if (DataOnlySettings && Actor && Actor == SettingsActor.Get())
	{
		return DataOnlySettings;
	}
	return UMetaRoadBuildSettings::GetForActor(Actor, /*bCreateIfMissing=*/false);
}

void UMetaRoadSnapshotBuildHost::OnRoadSnapshotCommitted(AMetaRoad* Actor)
{
	MetaRoad::NotifyRoadSnapshotCommittedInEditor(Actor);
}

void MetaRoad::NotifyRoadSnapshotCommittedInEditor(AMetaRoad* Actor)
{
	if (!Actor)
	{
		return;
	}

	// THE COMMIT MUST FLAG THE ACTOR FOR SAVE, or everything the commit wrote is lost on the next load.
	//
	// bStale DEFAULTS TO TRUE, so an actor whose snapshot was never committed AND SAVED writes no tag for it
	// at all (tagged-property serialization skips defaults) and loads out of date -- forever, on every
	// restart, with no way to tell that apart from a road nobody ever built. Under World Partition each actor
	// is its own package, so this is per-actor: a road can come back stale while the one beside it does not.
	//
	// The explicit paths were already safe: MetaRoad::RebuildRoadSnapshots (the viewport notice's Rebuild and
	// the Details Update button) calls Modify() inside a transaction, which dirties the package. What was NOT
	// safe is the ordinary one -- the live preview committing after a rebuild -- so a user who watched the
	// out-of-date notice clear in the mode got it back verbatim after restarting the editor.
	//
	// It is deliberately NOT Modify(): the snapshot is DERIVED data, and recording it in the transaction
	// buffer would put a multi-hundred-KB mesh channel into every undo step of an ordinary drag. Dirty
	// without undo is the right pairing here -- exactly the same reasoning as MetaRoad::MarkRoadDirty's
	// plain write, except that the commit is once per completed rebuild rather than once per input frame,
	// which is what makes flagging the package affordable at all.
	Actor->MarkPackageDirty();

	if (UWorld* World = Actor->GetWorld())
	{
		// The level-wide out-of-date notice reads the world on a 2 Hz poll, and it subscribes to
		// OnMetaRoadDirtyDelegate for the RISING direction only -- nothing broadcasts when a road comes back
		// up to date, which is this line. Without it a commit takes up to half a second to show, which is
		// exactly the direction a user watches after pressing Rebuild or Update. NOT deferred: it only sets
		// a bool the subsystem's own Tick reads.
		if (UMetaRoadSnapshotStatusSubsystem* Status = World->GetSubsystem<UMetaRoadSnapshotStatusSubsystem>())
		{
			Status->RequestScan();
		}

#if METAROAD_PRO
		// GeneratedMesh landscape fitting follows the snapshot: one DEFERRED update request per commit —
		// preview rebuild completion, bake, and the Details "Update" button all land here exactly once per
		// rebuild round. Deferred so that a burst of commits from many actors (multi-select Update, bake-all)
		// collapses into a single layer rebuild (see UMetaRoadLandscapeSubsystem::Tick).
		if (ALandscape* Target = (Actor->LandscapeFitMode == ERoadLandscapeFitMode::GeneratedMesh)
				? Actor->Landscape.Get() : nullptr)
		{
			if (auto* LandscapeSubsystem = World->GetSubsystem<UMetaRoadLandscapeSubsystem>())
			{
				LandscapeSubsystem->RequestLandscapeSplineLayerUpdate(Target, Actor, /*bDeferred=*/true);
			}
		}
#endif
	}
}

bool UMetaRoadSnapshotBuildHost::UpdateRoadSnapshot(AMetaRoad* Road)
{
	if (!Road || !Road->GetWorld())
	{
		return false;
	}
	World = Road->GetWorld();

	// Ensure the actor's real build settings exist (game thread) before duplicating them.
	UMetaRoadBuildSettings* RealSettings = UMetaRoadBuildSettings::GetForActor(Road, /*bCreateIfMissing=*/true);
	if (!RealSettings)
	{
		return false;
	}
	RealSettings->EnsureDefaultPropertySets();

	// Data-only working copy: every mesh layer off (found by its bBuild bool via reflection — the
	// property lives per concrete class, not on the base), the snapshot layer forced on regardless of
	// the user's toggle — pressing "Update" IS the request for data. Triangulation params are copied
	// unchanged, so the data matches what a bake with these settings would produce.
	DataOnlySettings = DuplicateObject<UMetaRoadBuildSettings>(RealSettings, this);
	DataOnlySettings->SetFlags(RF_Transient);
	for (UMetaRoadBuildSettingsBase* PropertySet : DataOnlySettings->PropertySets)
	{
		if (!PropertySet)
		{
			continue;
		}
		if (auto* SnapshotProps = Cast<URoadSnapshotToolProperties>(PropertySet))
		{
			SnapshotProps->bBuild = true;
		}
		else if (FBoolProperty* BuildProp = FindFProperty<FBoolProperty>(PropertySet->GetClass(), TEXT("bBuild")))
		{
			BuildProp->SetPropertyValue_InContainer(PropertySet, false);
		}
	}
	SettingsActor = Road;

	const uint32 RevisionBefore = Road->RoadSnapshot.Revision;

	// Build synchronously: triangulation + the snapshot op (the disabled layers run dummy ops). The
	// snapshot compute commits onto the actor from inside ComputeSynchronous.
	SetSplineActors({ TWeakObjectPtr<AMetaRoad>(Road) });
	InitializePipelines();
	BuildAllSynchronous();

	// Teardown. CancelAllPipelines() (NOT bare ResetPipelines): Initialize created a preview-mesh actor
	// per mesh layer, and only Cancel() destroys them — this host never calls GenerateAssets, which is
	// what shuts them down on the FBX path.
	CancelAllPipelines();
	ResetPipelines();
	DataOnlySettings = nullptr;
	SettingsActor = nullptr;

	return Road->RoadSnapshot.Revision != RevisionBefore;
}

namespace
{
	/** Find-ONLY: this runs from an editor tick, where allocating a UObject (which
	 *  GetForActor(bCreateIfMissing=true) and FindOrCreatePropertySet both do) would also dirty the level.
	 *  No holder or no property set means the actor was never configured, i.e. the CDO default (on). */
	bool IsSnapshotLayerEnabled(AMetaRoad* Road)
	{
		if (UMetaRoadBuildSettings* Settings = UMetaRoadBuildSettings::GetForActor(Road, /*bCreateIfMissing=*/false))
		{
			if (const URoadSnapshotToolProperties* Props = Settings->Find<URoadSnapshotToolProperties>())
			{
				return Props->bBuild;
			}
		}
		return true;
	}
	/**
	 * Did the roads this one is JOINED to change since it was built?
	 *
	 * The in-session answer is already covered: an edit runs the cascade
	 * (UMetaRoadSubsystem::RequestSeamInvalidation) and the neighbour's bStale goes up. This is the half that
	 * survives a session -- the cascade deliberately does NOT dirty the neighbour's package (previewing a
	 * road must not flag the level for save), so after a reload the only way to know is to ask again.
	 *
	 * UNKNOWN IS NOT OUT OF DATE, and that is the whole reason this is a four-state question rather than a
	 * comparison. Measured on the plugin's own authored maps
	 * (MetaRoad.Seam.DigestIsStableOnAnAuthoredNetwork): SIX of six roads answer Unknown, because they were
	 * committed before the digest existed. Treating "no information" as "changed" would report every road in
	 * every existing project out of date on first load, and no rebuild would look like it had helped -- it
	 * would clear, correctly, and the user would have no way to tell that from the bug. Changed and
	 * Incomplete are real answers; Unknown is the absence of one.
	 */
	bool SeamInputsWentStale(const AMetaRoad* Road)
	{
		if (!Road || !Road->RoadSnapshot.bHasCapturedSeamDigest)
		{
			return false;
		}
		bool bIncomplete = false;
		const ESeamInputState State = Road->RoadSnapshot.CheckSeamInputs(
			MetaRoad::ComputeCrossScopeDigest(*Road, bIncomplete));
		return State == ESeamInputState::Changed || State == ESeamInputState::Incomplete;
	}
}

int32 MetaRoad::CountUnloadedRoadActors(const UWorld* World)
{
	UWorldPartition* WorldPartition = World ? World->GetWorldPartition() : nullptr;
	if (!WorldPartition)
	{
		return 0; // not partitioned: a TActorIterator already sees every road in the world
	}

	int32 Unloaded = 0;
	FWorldPartitionHelpers::ForEachActorDescInstance<AMetaRoad>(WorldPartition,
		[&Unloaded](const FWorldPartitionActorDescInstance* DescInstance)
		{
			// IsLoaded(), never GetActor(): the question is what is in memory, and GetActor on an unloaded
			// descriptor is how a "count" turns into a load of the whole world.
			if (DescInstance && !DescInstance->IsLoaded())
			{
				++Unloaded;
			}
			return true;
		});

	return Unloaded;
}

void MetaRoad::GatherOutOfDateRoads(UWorld* World, TArray<AMetaRoad*>& Out,
	const TSet<AMetaRoad*>* InRebuildPending)
{
	if (!World)
	{
		return;
	}

	for (TActorIterator<AMetaRoad> It(World); It; ++It)
	{
		AMetaRoad* Road = *It;
		if (!IsValid(Road) || Road->IsTemplate())
		{
			continue;
		}

		// TActorIterator walks every level of the world, including loaded-but-hidden sublevels. A road the
		// user cannot see is not actionable, and a locked level is precisely what Modify() must not touch.
		ULevel* Level = Road->GetLevel();
		if (!Level || !Level->bIsVisible || FLevelUtils::IsLevelLocked(Level))
		{
			continue;
		}

		// A freshly placed AMetaRoad with nothing drawn on it is born stale and can never leave that state:
		// with no pipeline, TryCommitRoadSnapshot declines. Same test UMetaRoadEditorMode::GatherAllRoadActors
		// uses to decide what Bake operates on, so "what is counted" == "what a rebuild can fix".
		if (!Road->FindComponentByClass<URoadSplineComponent>())
		{
			continue;
		}

		// The snapshot layer is switched off: permanently out of date, by the user's own choice. (The
		// per-actor Update button still rebuilds such an actor — UMetaRoadSnapshotBuildHost forces the layer
		// on — but an unsolicited level-wide notice is a different contract from a deliberate override.)
		if (!IsSnapshotLayerEnabled(Road))
		{
			continue;
		}

		if (!Road->RoadSnapshot.IsOutOfDate() && !SeamInputsWentStale(Road))
		{
			continue;
		}

		// A road the preview is about to rebuild is already being dealt with. Counting it is what made the
		// level-wide notice oscillate: the edit raises bStale, the build clears it, and the number toggles
		// once per build -- at a rate that is the road's own, from milliseconds to a minute, so no debounce
		// window can be short enough to stay responsive and long enough to cover it.
		if (InRebuildPending && InRebuildPending->Contains(Road))
		{
			continue;
		}

		Out.Add(Road);
	}
}

int32 MetaRoad::RebuildRoadSnapshots(TArrayView<AMetaRoad* const> Roads, const FText& TransactionLabel, bool bAllowCancel)
{
	if (Roads.Num() == 0)
	{
		return 0;
	}

	FScopedSlowTask SlowTask((float)Roads.Num(), LOCTEXT("UpdatingSnapshots", "Updating snapshots..."));
	if (bAllowCancel)
	{
		// Not MakeDialogDelayed: the caller's set is unbounded, so the dialog (and its Cancel) must be up
		// from the first actor rather than after the first half-second of an already-frozen editor.
		SlowTask.MakeDialog(/*bShowCancelButton=*/true);
	}
	else
	{
		SlowTask.MakeDialogDelayed(0.5f);
	}

	int32 NumUpToDate = 0;

	// One transaction for the whole batch; Modify() BEFORE the build, because the commit lands from inside
	// BuildAllSynchronous (via TryCommitRoadSnapshot) and itself never records undo state.
	FScopedTransaction Transaction(TransactionLabel);
	for (AMetaRoad* Road : Roads)
	{
		if (!IsValid(Road))
		{
			continue;
		}
		if (bAllowCancel && SlowTask.ShouldCancel())
		{
			break;
		}

		SlowTask.EnterProgressFrame(1.f, FText::FromString(Road->GetActorLabel()));
		Road->Modify();

		auto* BuildHost = NewObject<UMetaRoadSnapshotBuildHost>(); // transient-package outer (the default)
		BuildHost->UpdateRoadSnapshot(Road);

		// Asked of the snapshot, not of UpdateRoadSnapshot: that returns whether Revision moved, while what
		// the caller reports is whether the road came back up to date. TryCommitRoadSnapshot declines
		// silently when no pipeline exists or every pipeline produced no scope, and those two disagree there.
		NumUpToDate += Road->RoadSnapshot.IsOutOfDate() ? 0 : 1;
	}

	return NumUpToDate;
}

#undef LOCTEXT_NAMESPACE

void MetaRoad::GatherRoadsWithRebuildPending(UWorld* World, TSet<AMetaRoad*>& Out)
{
	if (!World)
	{
		return;
	}

	// Only the live preview is asked. A bake or an FBX export walks its own actors deliberately and has its
	// own progress UI, so a road in one of those is not something the viewport notice should hide.
	const UMetaRoadEditorMode* Mode = Cast<UMetaRoadEditorMode>(
		GLevelEditorModeTools().GetActiveScriptableMode(UMetaRoadEditorMode::EM_MetaRoadEditorModeId));
	const UMetaRoadPreviewManager* Preview = Mode ? Mode->GetPreviewManager() : nullptr;
	if (!Preview)
	{
		return;
	}

	for (const TSharedPtr<FRoadComputePipeline>& Pipeline : Preview->GetPipelines())
	{
		// Queued counts, not just running -- see the header: the gap between "dirtied" and "compute
		// started" is one Tick wide, and a scan landing in it is exactly the flicker being removed.
		if (!Pipeline.IsValid() || !Pipeline->HasPendingWork())
		{
			continue;
		}

		// One actor can own several pipelines (one per SubGroup); any of them building counts.
		if (AMetaRoad* Road = Pipeline->GetTargetActor())
		{
			if (Road->GetWorld() == World)
			{
				Out.Add(Road);
			}
		}
	}
}
