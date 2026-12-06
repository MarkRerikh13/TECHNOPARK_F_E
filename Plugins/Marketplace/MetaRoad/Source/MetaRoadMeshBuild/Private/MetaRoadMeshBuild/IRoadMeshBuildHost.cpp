/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "MetaRoadMeshBuild/IRoadMeshBuildHost.h"
#include "MetaRoadMeshBuild/RoadComputePipeline.h"
#include "MetaRoadMeshBuild/RoadSnapshotBackgroundCompute.h"
#include "MetaRoadMeshBuild/RoadMeshOpHelper.h"
#include "MetaRoadMeshBuild/RoadLayerMeshResult.h"
#include "MetaRoadMeshBuild/RoadBuildFingerprint.h"
#include "MetaRoadMeshBuild/RoadJointWalk.h" // FoldSeamDigests
#include "MetaRoadMeshBuild/MetaRoadBuildSettings.h"
#include "MetaRoadMeshBuild/BuildParamsFromSettings.h"
#include "MetaRoadModule.h"
#include "Engine/World.h"
#include "Components/RoadSplineComponent.h"
#include "Components/RoadComponent.h" // IRoadComponent — the SubGroup partition key
#include "MetaRoadActor.h"
#include "MetaRoadSubsystem.h"
#include "GameFramework/Actor.h"
#include "Components/ActorComponent.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(IRoadMeshBuildHost)

using namespace MetaRoad;

UMetaRoadBuildSettings* IRoadMeshBuildHost::GetBuildSettingsForActor(AMetaRoad* Actor) const
{
	return UMetaRoadBuildSettings::GetForActor(Actor, /*bCreateIfMissing=*/false);
}

void IRoadMeshBuildHost::FillBuildParams(AMetaRoad* Actor, MetaRoad::FRoadLayerParams& Out) const
{
	MetaRoad::FillParamsFromBuildSettings(*this, Actor, Out);
}

bool IRoadMeshBuildHost::WriteLayerMesh(MetaRoad::FRoadLayerMeshResult&& Result, AActor* TargetActor)
{
	// A host that never generates output (live preview, data-only snapshot builds) reached asset
	// generation anyway — drop the piece rather than pretend it was written.
	UE_LOG(LogMetaRoad, Warning, TEXT("MetaRoad: host writes no layer meshes — dropping built layer \"%s\" (piece %d/%d) for actor \"%s\""),
		*Result.BaseAssetName, Result.PieceIndex + 1, Result.NumPieces,
		TargetActor ? *TargetActor->GetActorNameOrLabel() : TEXT("<null>"));
	return false;
}

void IRoadMeshBuildHost::SetSplineActors(const TArray<TWeakObjectPtr<AMetaRoad>>& SplineActors)
{
	for (auto& ActorWeak : SplineActors)
	{
		AMetaRoad* Actor = ActorWeak.Get();
		if (!Actor) continue;

		// Every generation participant, not just road splines: features (crosswalks, mark/sidewalk splines)
		// carry a SubGroup too, so they must take part in the partitioning — otherwise every scope would
		// re-generate all of them (duplicated, z-fighting geometry in each sub-group's mesh).
		TArray<UActorComponent*> AllRoadComponents = Actor->GetComponentsByInterface(URoadComponent::StaticClass());

		TMap<FName, TArray<TWeakObjectPtr<UActorComponent>>> ByGroup;
		for (UActorComponent* C : AllRoadComponents)
		{
			if (const IRoadComponent* RoadComp = Cast<IRoadComponent>(C))
			{
				ByGroup.FindOrAdd(RoadComp->GetSubGroup()).Add(C);
			}
		}

		if (ByGroup.Num() <= 1)
		{
			// Single sub-group (or no components) — legacy path. Deliberately NAME_None with an EMPTY filter
			// even when that one group is named: the scope's name drives the generated asset-name suffix, so
			// honouring the name here would rename the baked assets of every existing single-group actor.
			RoadComputePipelines.Add(MakeShared<FRoadComputePipeline>(ActorWeak, NAME_None, TArray<TWeakObjectPtr<UActorComponent>>{}));
		}
		else
		{
			// Multiple sub-groups — one scope per sub-group, each with its own component subset.
			for (auto& [SubGroup, Components] : ByGroup)
			{
				RoadComputePipelines.Add(MakeShared<FRoadComputePipeline>(ActorWeak, SubGroup, MoveTemp(Components)));
			}
		}
	}
}

void IRoadMeshBuildHost::InitializePipelines()
{
	for (auto& Pipeline : RoadComputePipelines)
	{
		Pipeline->Initialize(*this);
	}
}

void IRoadMeshBuildHost::RequestRebuildAll()
{
	for (auto& Pipeline : RoadComputePipelines)
	{
		Pipeline->RequestRebuildAll();
	}
}

void IRoadMeshBuildHost::BuildAllSynchronous()
{
	for (auto& Pipeline : RoadComputePipelines)
	{
		Pipeline->BuildSynchronous();
	}
}

void IRoadMeshBuildHost::MarkActorDirty(AActor* Actor)
{
	if (!Actor) return;

	// All of them, not the first match: SubGroup grouping gives an actor one pipeline per sub-group.
	for (const TSharedPtr<FRoadComputePipeline>& Pipeline : RoadComputePipelines)
	{
		if (Pipeline.IsValid() && Pipeline->GetTargetActor() == Actor)
		{
			Pipeline->MarkDirty();
		}
	}
}

bool IRoadMeshBuildHost::TickPipelines(float DeltaTime, FRoadMeshBuildTickResult& Out)
{
	Out = {};

	for (auto& Pipeline : RoadComputePipelines)
	{
		Out.bAnyRebuildStarted |= Pipeline->Tick(DeltaTime);
	}

	for (auto& Pipeline : RoadComputePipelines)
	{
		Out.TotalActiveTasks += Pipeline->CountActiveTasks();

		if (Pipeline->TryFlushReport())
		{
			Out.bReportShown = true;
		}

		const UE::Geometry::FGeometryResult& Info = Pipeline->GetResultInfo();
		if (Info.HasFailed() || Info.Errors.Num())
		{
			Out.bHasFailed = true;
		}
		if (Info.Warnings.Num())
		{
			Out.bHasWarnings = true;
		}
	}

	return Out.bAnyRebuildStarted;
}

void IRoadMeshBuildHost::CancelAllPipelines()
{
	for (auto& Pipeline : RoadComputePipelines)
	{
		Pipeline->CancelAll();
	}
}

bool IRoadMeshBuildHost::TryCommitRoadSnapshot(AMetaRoad* Actor)
{
	if (!Actor || !CanCommitSnapshotForActor(Actor))
	{
		return false;
	}

	// Refuse until every pipeline of the actor is quiet and holds a fresh snapshot result. The last
	// snapshot compute to finish is the one whose TryCommit call passes this gate, so exactly one
	// commit lands per rebuild round.
	bool bAnyPipeline = false;
	TArray<FRoadSnapshotScope> NewScopes;
	for (const TSharedPtr<FRoadComputePipeline>& Pipeline : RoadComputePipelines)
	{
		if (!Pipeline.IsValid() || Pipeline->GetTargetActor() != Actor)
		{
			continue;
		}
		bAnyPipeline = true;

		if (Pipeline->HasPendingWork())
		{
			return false;
		}
		URoadSnapshotBackgroundCompute* Compute = Pipeline->GetSnapshotCompute();
		if (!Compute || !Compute->HaveValidNonEmptyResult())
		{
			return false;
		}
		// ALL OR NOTHING, per actor. A null result means the op produced nothing (layer disabled, or the
		// triangulation it was handed had FAILED), and a scope missing from the set is indistinguishable from
		// a sub-group that no longer exists — the commit below replaces Scopes wholesale, so the difference is
		// unrecoverable. Taking the survivors would clear bStale and stamp the transform on a snapshot that is
		// missing a sub-group: the landscape fit then erases that region's imprint on this very commit, the
		// ZoneGraph export loses its zones, and the actor drops out of the out-of-date notice, so no button
		// offers to fix it. Declining instead keeps the previous scopes AND the stale flag, which is exactly
		// the state the user can act on.
		const FRoadSnapshotScope* Scope = Compute->PeekResult();
		if (!Scope)
		{
			return false;
		}
		FRoadSnapshotScope& NewScope = NewScopes.Add_GetRef(*Scope); // copy — the result stays with the compute
		NewScope.SubGroup = Pipeline->GetSubGroup();
	}

	if (!bAnyPipeline)
	{
		return false;
	}
	// Unreachable through the loop above (a null scope declines there), and kept as the statement of the rule
	// rather than as a live branch: a commit is never allowed to be an EMPTY set. Keeping the stored scopes and
	// the stale flag is the right answer whenever nothing was produced — wiping user data because the layer
	// happened to be disabled would be worse than reporting the road out of date.
	if (NewScopes.Num() == 0)
	{
		return false;
	}

	// Deterministic scope order whatever the pipeline gather order was.
	NewScopes.Sort([](const FRoadSnapshotScope& A, const FRoadSnapshotScope& B)
	{
		return A.SubGroup.LexicalLess(B.SubGroup);
	});

	Actor->RoadSnapshot.Scopes = MoveTemp(NewScopes);
	Actor->RoadSnapshot.bStale = false;
	++Actor->RoadSnapshot.Revision;

	// Stamped HERE, with the scopes, because that is what it describes: the world the geometry was captured
	// in. Recording it anywhere else would let the two drift apart, which is the failure it exists to catch.
	Actor->RoadSnapshot.CapturedActorTransform = Actor->GetActorTransform();
	Actor->RoadSnapshot.bHasCapturedActorTransform = true;

	// THE SEAM DIGEST IS COMBINED HERE AND DERIVED NOWHERE. Each scope carried its own share out of its own
	// build (FRoadSnapshotScope::SeamDigest); this only folds them, so the actor-level number still describes
	// the neighbours as they were when the geometry was made rather than as they are now. Recomputing it here
	// would quietly absolve a neighbour that changed while this road was building.
	{
		TArray<uint64> ScopeDigests;
		bool bIncomplete = false;
		for (const FRoadSnapshotScope& Committed : Actor->RoadSnapshot.Scopes)
		{
			ScopeDigests.Add(Committed.SeamDigest);
			bIncomplete = bIncomplete || Committed.bSeamInputsIncomplete;
		}
		Actor->RoadSnapshot.CapturedSeamDigest = MetaRoad::FoldSeamDigests(MoveTemp(ScopeDigests));
		Actor->RoadSnapshot.bHasCapturedSeamDigest = true;
		Actor->RoadSnapshot.bSeamInputsIncomplete = bIncomplete;
	}

	// The fingerprint of what LANDED, not of what an op produced: this is the one place a snapshot becomes
	// the actor's data, and a result the all-or-nothing gate above declined is not something to report a
	// number for. No-op unless meta.road.BuildFingerprint is on.
	for (const FRoadSnapshotScope& Committed : Actor->RoadSnapshot.Scopes)
	{
		BuildFingerprint::LogSnapshot(Committed);
	}

	// PCG IS TOLD ABOUT THE COMMIT, not only about the edit — and the two are different events.
	//
	// MetaRoad::MarkRoadDirty already notifies PCG when the user EDITS a road, but the snapshot nodes'
	// GetDependenciesCrc deliberately folds Revision and bStale rather than AuthoringRevision ("an edit that
	// has not been built yet cannot change what this node emits"). Those two numbers move HERE, and a Crc is
	// only recomputed when an element re-runs — so without this line nothing ever asks it to, and every graph
	// reading snapshot geometry stays on the PREVIOUS build. The Rebuild button, Bake and the Details
	// "Update" are worse still: they never go through MarkRoadDirty at all, so PCG got no event whatsoever.
	//
	// It rides the same deferred channel as the edit, and deliberately carries the same property: the engine's
	// FPCGActorAndComponentMapping::OnObjectPropertyChanged reads only the CHANGE TYPE (plus a special case
	// for AActor::Tags) and never the property identity, so a second "commit" property would buy nothing but
	// a second thing to keep in sync. A regeneration whose Crc did not move reuses the cache and is cheap.
#if WITH_EDITOR
	// EDITOR channel. The subsystem's deferred property-changed broadcast is the one PCG's own actor-tracking
	// map listens to, and it is editor-only machinery (FCoreUObjectDelegates::OnObjectPropertyChanged does
	// not exist outside the editor, and the subsystem body that drives it is gated to match).
	if (UWorld* World = Actor->GetWorld())
	{
		if (UMetaRoadSubsystem* Subsystem = World->GetSubsystem<UMetaRoadSubsystem>())
		{
			Subsystem->RequestPCGInvalidation(Actor);
		}
	}
#endif

	// RUNTIME channel, and the only one a packaged game has: game code regenerating something off a
	// runtime-built road (its PCG components, navigation, spawners) subscribes here. Broadcast in BOTH
	// configurations rather than as an #else, so an editor tool may use it too and the two channels never
	// disagree about when a commit happened.
	FMetaRoadDelegates::OnRoadSnapshotCommittedDelegate.Broadcast(Actor);

	// The EDITOR tail of the commit — flagging the package for save, kicking the out-of-date notice, the
	// GeneratedMesh landscape fit — lives behind this virtual (the committing editor hosts route it to
	// MetaRoad::NotifyRoadSnapshotCommittedInEditor). Kept out of the shared path so a runtime producer of
	// the snapshot commits through the SAME funnel with no editor subsystems in sight.
	OnRoadSnapshotCommitted(Actor);

	return true;
}
