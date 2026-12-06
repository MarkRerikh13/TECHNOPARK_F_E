/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "MetaRoadSnapshotStatusSubsystem.h"

#include "MetaRoadActor.h"
#include "MetaRoadTypes.h"    // FMetaRoadDelegates / FMetaRoadDirtyEvent
#include "MetaRoadModule.h"   // LogMetaRoad
#include "MetaRoadEditorModule.h"                  // IsEditorModeActive
#include "EditorMode/MetaRoadEditorMode.h"         // IsBaking / IsExporting
#include "EditorMode/MetaRoadSnapshotBuildHost.h"  // GatherOutOfDateRoads / RebuildRoadSnapshots / CountUnloadedRoadActors

#include "ActionableMessageSubsystem.h"
#include "Editor.h"
#include "EditorModeManager.h" // GLevelEditorModeTools
#include "Misc/MessageDialog.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MetaRoadSnapshotStatusSubsystem)

#define LOCTEXT_NAMESPACE "MetaRoadSnapshotStatus"

namespace
{
	/** Our slot in the subsystem's provider map. Never displayed — it only has to be unique, and it is
	 *  namespaced rather than a bare "MetaRoad" so a second plugin message can have its own. */
	static const FName MetaRoadSnapshotMessageProvider(TEXT("MetaRoadSnapshot"));

	/** How long the message may lag a change. A full TActorIterator is a walk over every actor of every
	 *  loaded level (not just the roads), so it must not run per frame. */
	constexpr double ScanIntervalSeconds = 0.5;

	/** Above this many actors, Rebuild asks first: the build is synchronous and takes hundreds of ms to
	 *  seconds PER ACTOR, so a big level would freeze the editor for a minute with no warning. */
	constexpr int32 ConfirmThreshold = 8;

	UMetaRoadEditorMode* ResolveActiveMode()
	{
		return Cast<UMetaRoadEditorMode>(
			GLevelEditorModeTools().GetActiveScriptableMode(UMetaRoadEditorMode::EM_MetaRoadEditorModeId));
	}
}

TStatId UMetaRoadSnapshotStatusSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UMetaRoadSnapshotStatusSubsystem, STATGROUP_Tickables);
}

void UMetaRoadSnapshotStatusSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);

	// The delegate is global, so the handler filters by world. It only KICKS a scan (the actual state is
	// always re-read): staleness also changes without any broadcast — undo/redo restores the transactional
	// FRoadSnapshot while MarkRoadDirty is not transactional, and actors come and go with level streaming.
	DirtyDelegateHandle = FMetaRoadDelegates::OnMetaRoadDirtyDelegate.AddUObject(
		this, &UMetaRoadSnapshotStatusSubsystem::OnMetaRoadDirty);
}

void UMetaRoadSnapshotStatusSubsystem::Deinitialize()
{
	FMetaRoadDelegates::OnMetaRoadDirtyDelegate.Remove(DirtyDelegateHandle);
	DirtyDelegateHandle.Reset();

	// The message normally dies with the world, but the subsystem collection can also be torn down while
	// the world lives (module unload, hot reload) — that case would leave an orphan entry behind.
	PushOrClear(INDEX_NONE);

	Super::Deinitialize();
}

void UMetaRoadSnapshotStatusSubsystem::OnMetaRoadDirty(const FMetaRoadDirtyEvent& Event)
{
	if (Event.Road && Event.Road->GetWorld() == GetWorld())
	{
		bScanKicked = true;
	}
}

void UMetaRoadSnapshotStatusSubsystem::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	// GIsEditor before GEditor: Landscape's own copy of this guard dereferences GEditor unguarded.
	if (!GIsEditor || !GEditor)
	{
		return;
	}

	UWorld* World = GetWorld();
	if (!World || World != GEditor->GetEditorWorldContext().World())
	{
		return;
	}

	// The editor world's subsystems keep ticking during PIE. A notice hovering over the play viewport,
	// offering a button that runs a synchronous editor build, is not something to leave up.
	if (GEditor->bIsSimulatingInEditor || GEditor->PlayWorld != nullptr)
	{
		PushOrClear(INDEX_NONE);
		return;
	}

	const double Now = FPlatformTime::Seconds();
	if (!bScanKicked && (Now - LastScanSeconds) < ScanIntervalSeconds)
	{
		return;
	}
	bScanKicked = false;
	LastScanSeconds = Now;

	// A road whose rebuild is queued or running is stale now and stops being stale when the build lands, so
	// counting it toggles the number once per build. Excluding it removes the oscillation at its source,
	// which no timing constant could: a build here runs from milliseconds to a minute. This is what lets
	// the notice be pushed as soon as it is read, with no settling delay at all.
	TSet<AMetaRoad*> RebuildPending;
	MetaRoad::GatherRoadsWithRebuildPending(World, RebuildPending);

	TArray<AMetaRoad*> OutOfDate;
	MetaRoad::GatherOutOfDateRoads(World, OutOfDate, &RebuildPending);
	PushOrClear(OutOfDate.Num());
}

void UMetaRoadSnapshotStatusSubsystem::PushOrClear(int32 Count)
{
	UActionableMessageSubsystem* Messages = GetWorld() ? GetWorld()->GetSubsystem<UActionableMessageSubsystem>() : nullptr;
	if (!Messages)
	{
		return;
	}

	// Push only on a CHANGE. FActionableMessage's operator!= reads
	// `|| (!FMemory::Memcmp(&LHS.ActionCallback, &RHS.ActionCallback, ...))` — Memcmp returns 0 when the
	// callbacks are EQUAL, so an unchanged re-push still bumps StateID, and every bump makes
	// SActionableMessageViewportWidget rebuild its list. Landscape re-pushes every tick and pays for it.
	if (Count == LastPushedCount)
	{
		return;
	}

	if (Count == INDEX_NONE || Count == 0)
	{
		if (LastPushedCount > 0)
		{
			Messages->ClearActionableMessage(MetaRoadSnapshotMessageProvider);
		}
		LastPushedCount = INDEX_NONE;
		return;
	}

	FActionableMessage Message;
	Message.Message = FText::Format(
		LOCTEXT("RoadDataOutOfDate.Message",
			"{0} road {0}|plural(one=actor,other=actors) {0}|plural(one=is,other=are) out of date and "
			"{0}|plural(one=needs,other=need) to be rebuilt"),
		Count);
	Message.Tooltip = LOCTEXT("RoadDataOutOfDate.Tooltip",
		"The stored snapshot (lane polylines and outer contours, used by ZoneGraph, PCG and landscape "
		"fitting) no longer matches the roads: either a road was edited since it was last built, or it has "
		"never been built.\nRebuilding runs the road build for those actors without generating any meshes.");

	// SAY WHAT THE NUMBER CANNOT SEE. The gather is a TActorIterator, so under World Partition both the
	// count and the Rebuild button cover the loaded region only — and the two are consistent with each
	// other, which is exactly what makes the omission invisible: the notice clears, and roads in unloaded
	// cells stay stale. Appended to the tooltip rather than the headline so the common case (nothing
	// unloaded, or no partition at all) reads unchanged; CountUnloadedRoadActors returns 0 there and this
	// costs nothing. Only reached on a CHANGE of count, not per scan.
	if (const int32 UnloadedRoads = MetaRoad::CountUnloadedRoadActors(GetWorld()); UnloadedRoads > 0)
	{
		Message.Tooltip = FText::Format(
			LOCTEXT("RoadDataOutOfDate.TooltipUnloaded",
				"{0}\n\nThis counts loaded roads only: {1} more road "
				"{1}|plural(one=actor is,other=actors are) in unloaded World Partition cells and cannot be "
				"checked or rebuilt until their region is loaded."),
			Message.Tooltip, UnloadedRoads);
	}
	Message.ActionMessage = LOCTEXT("RoadDataOutOfDate.Action", "Rebuild");

	// Captures the SUBSYSTEM, never the actor list. The message outlives the tick that built it, so between
	// the push and the click the user can delete roads, undo, load another map or fix some by hand; a
	// captured list would be stale in every one of those cases. Re-running the same gather also guarantees
	// the button acts on exactly what the count described.
	TWeakObjectPtr<UMetaRoadSnapshotStatusSubsystem> WeakThis(this);
	Message.ActionCallback = [WeakThis]()
	{
		UMetaRoadSnapshotStatusSubsystem* Self = WeakThis.Get();
		if (!Self)
		{
			return;
		}

		// The message is hidden inside the mode, but the state can change between the push and the click.
		// A bake walks the same actors committing snapshots one at a time; the two must not fight.
		if (const UMetaRoadEditorMode* Mode = ResolveActiveMode())
		{
			if (Mode->IsBaking() || Mode->IsExporting())
			{
				return;
			}
		}

		// Same exclusion as the count, so the button acts on exactly what the number described. A road
		// mid-rebuild is also the one a synchronous rebuild here would fight with.
		TSet<AMetaRoad*> RebuildPending;
		MetaRoad::GatherRoadsWithRebuildPending(Self->GetWorld(), RebuildPending);

		TArray<AMetaRoad*> Roads;
		MetaRoad::GatherOutOfDateRoads(Self->GetWorld(), Roads, &RebuildPending);
		if (Roads.Num() == 0)
		{
			Self->PushOrClear(0);
			return;
		}

		if (Roads.Num() > ConfirmThreshold)
		{
			const FText Prompt = FText::Format(
				LOCTEXT("RebuildSnapshotsConfirm",
					"Rebuild the snapshot of {0} road actors?\n\nThe build is synchronous — the editor will "
					"not respond until it finishes or you cancel it."),
				Roads.Num());
			if (FMessageDialog::Open(EAppMsgType::YesNo, Prompt,
				LOCTEXT("RebuildSnapshotsConfirmTitle", "Rebuild Snapshots")) != EAppReturnType::Yes)
			{
				return;
			}
		}

		const int32 NumAttempted = Roads.Num();
		const int32 NumFixed = MetaRoad::RebuildRoadSnapshots(
			Roads, LOCTEXT("RebuildSnapshotsTransaction", "Rebuild Snapshots"), /*bAllowCancel=*/true);

		// Worth logging even when nothing went wrong: TryCommitRoadSnapshot declines SILENTLY when an actor
		// has no pipeline or every pipeline produced no scope, so without this line a user who presses
		// Rebuild and watches the count stay put has nothing at all to go on.
		UE_LOG(LogMetaRoad, Log, TEXT("Snapshot rebuild: %d of %d road actor(s) are now up to date."),
			NumFixed, NumAttempted);

		Self->bScanKicked = true; // refresh the message on this frame rather than up to half a second later
	};

	Messages->SetActionableMessage(MetaRoadSnapshotMessageProvider, Message);
	LastPushedCount = Count;
}

#undef LOCTEXT_NAMESPACE
