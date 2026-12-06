/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "MetaRoadSubsystem.h"

#if WITH_EDITOR

#include "Components/RoadSplineComponent.h"
#if METAROAD_PRO
#include "Components/MagneticSplineComponent.h" // detail splines are PRO-only; the type does not exist in Free
#endif
#include "MetaRoadActor.h"
#include "Components/MetaTrafficController.h"
#include "Attributes/RoadLaneAttributeSignal.h"
#include "EngineUtils.h"
#include "MetaRoadModule.h"
#include "Editor.h"

using namespace MetaRoad;

#endif // WITH_EDITOR

TStatId UMetaRoadSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UMetaRoadSubsystem, STATGROUP_Tickables);
}

#if WITH_EDITOR

void UMetaRoadSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	if (GetWorld()->WorldType == EWorldType::Editor)
	{
		GEditor->OnBeginObjectMovement().AddUObject(this, &UMetaRoadSubsystem::BeginObjectMovement);
		GEditor->OnActorsMoved().AddUObject(this, &UMetaRoadSubsystem::EndObjectMovement);

		FEditorDelegates::OnDuplicateActorsBegin.AddUObject(this, &UMetaRoadSubsystem::OnDuplicateActorsBegin);
		FEditorDelegates::OnEditPasteActorsBegin.AddUObject(this, &UMetaRoadSubsystem::OnDuplicateActorsBegin);
	}

	Super::Initialize(Collection);
}

void UMetaRoadSubsystem::Deinitialize()
{
	Super::Deinitialize();

	if (GetWorld()->WorldType == EWorldType::Editor)
	{
		GEditor->OnBeginObjectMovement().RemoveAll(this);
		GEditor->OnEndObjectMovement().RemoveAll(this);

		FEditorDelegates::OnDuplicateActorsBegin.RemoveAll(this);
		FEditorDelegates::OnEditPasteActorsBegin.RemoveAll(this);
	}
}

void UMetaRoadSubsystem::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	if (PendingSplinesToImport.Num())
	{
		TArray<URoadSplineComponent*> Splines;
		for (auto& It : PendingSplinesToImport)
		{
			if (It.IsValid())
			{
				Splines.Add(It.Get());
			}
		}
		EndCopySplineTransaction(Splines);

		// A spline pasted next to its original carries verbatim copies of Signal attribute ids;
		// regenerate the colliding ids on the PASTED component so controller links stay on the
		// original. A whole-actor paste has no collisions inside the new actor -> no-op there.
		for (URoadSplineComponent* Spline : Splines)
		{
			MetaRoad::DeduplicateSignalIds(*Spline);
		}

		PendingSplinesToImport.Empty();
	}

#if METAROAD_PRO
	if (PendingMagneticSplinesToImport.Num())
	{
		// Same deferred timing as EndCopySplineTransaction: by now every component of the pasted actor
		// is registered, so anchors can re-point their soft references inside the copy.
		for (auto& It : PendingMagneticSplinesToImport)
		{
			if (UMagneticSplineComponent* Spline = It.Get())
			{
				Spline->HealAnchorsAfterPaste();
				Spline->UpdateSpline();          // pin + magnetize with the healed anchors
				MetaRoad::MarkRoadDirty(Spline);
				Spline->MarkRenderStateDirty();
			}
		}
		PendingMagneticSplinesToImport.Empty();
	}

	if (PendingMagneticSplinesToRefresh.Num())
	{
		// Load or undo/redo: rebuild the transient magnetic state (run cache + magnetized-tangent set) that
		// neither path builds -- USplineComponent overrides neither PostLoad nor PostEditUndo. By now every
		// component of the actor is registered (load) and both halves of the spline, component and metadata, have
		// been restored (undo), so the anchors resolve. No anchor heal here -- these soft references are already
		// valid, and healing would mutate serialized metadata for nothing.
		// A pasted component never lands here: OnRegister queues the import OR the refresh, never both.
		for (auto& It : PendingMagneticSplinesToRefresh)
		{
			if (UMagneticSplineComponent* Spline = It.Key.Get())
			{
				// The LOAD path re-derives transient state and normally reproduces the saved curve exactly,
				// so it must not dirty the road for that: doing so raised bStale on every load of every road
				// carrying a magnetic spline, which read as "always Out of date" and no Rebuild could clear.
				// It still dirties when the curve actually MOVES -- a follow target edited while this road
				// was unloaded. Undo and paste ask for the dirty unconditionally; there the change happened
				// before this point and a before/after comparison would compare two post-change states.
				const bool bOnlyDirtyIfMoved = It.Value;
				const uint64 Before = bOnlyDirtyIfMoved ? Spline->ComputeGeometryFingerprint() : 0;

				Spline->UpdateSpline();          // pin + magnetize; fills the run cache the mesh build reads

				if (!bOnlyDirtyIfMoved || Spline->ComputeGeometryFingerprint() != Before)
				{
					MetaRoad::MarkRoadDirty(Spline); // preview/bake + chained followers
				}
				Spline->MarkRenderStateDirty();  // the leaf scene proxy bakes its geometry at construction
			}
		}
		PendingMagneticSplinesToRefresh.Empty();
	}
#endif

	if (PendingTrafficControllersToImport.Num())
	{
		// Runs AFTER the spline import + signal-id dedup above, so link healing sees final ids.
		for (auto& It : PendingTrafficControllersToImport)
		{
			if (UMetaTrafficController* Controller = It.Get())
			{
				Controller->HealLinksAfterPaste();
			}
		}
		PendingTrafficControllersToImport.Empty();
	}

	if (PendingDirtyAfterUndo.Num())
	{
		// The invalidation an undo/redo owes but cannot safely send itself: by now the whole transaction has been
		// applied, so subscribers (the preview pipelines, and the magnetic splines that follow this geometry) see
		// a fully restored graph. Broadcasting from PostEditUndo instead would reach them while the objects of the
		// transaction are still being restored one by one.
		for (auto& It : PendingDirtyAfterUndo)
		{
			if (UActorComponent* Source = It.Get())
			{
				MetaRoad::MarkRoadDirty(Source);
			}
		}
		PendingDirtyAfterUndo.Empty();
	}

	// BEFORE the PCG flush and AFTER the undo drain, and both halves of that matter: the cascade must see a
	// fully restored graph (undo restores objects one by one), and a neighbour it dirties must still be able
	// to reach PCG in this same Tick rather than waiting for the next one.
	FlushPendingSeamInvalidation();

	FlushPendingPCGInvalidation();
}

void UMetaRoadSubsystem::RequestPCGInvalidation(AMetaRoad* Road)
{
	if (Road)
	{
		// Reset rather than add: a fresh edit restarts the quiet period, so a drag that requests on every
		// input frame keeps pushing the broadcast out until the user lets go.
		PendingPCGInvalidation.Emplace(Road, 0);
	}
}

void UMetaRoadSubsystem::FlushPendingPCGInvalidation()
{
	if (PendingPCGInvalidation.IsEmpty())
	{
		return;
	}

	// Resolved once, not per road: FindFProperty is a name lookup, and this runs every Tick that has a
	// pending road.
	static FProperty* const RevisionProperty =
		FindFProperty<FProperty>(AMetaRoad::StaticClass(), GET_MEMBER_NAME_CHECKED(AMetaRoad, AuthoringRevision));

	for (auto It = PendingPCGInvalidation.CreateIterator(); It; ++It)
	{
		AMetaRoad* Road = It.Key().Get();
		if (!Road)
		{
			It.RemoveCurrent();
			continue;
		}

		if (++It.Value() < PCGInvalidationQuietTicks)
		{
			continue;
		}

		// ValueSet, never Interactive: FPCGActorAndComponentMapping::OnObjectPropertyChanged discards
		// interactive changes outright, so an Interactive event here would be silently ignored and the whole
		// mechanism would look like it does nothing. The quiet-tick delay above is what earns the right to
		// claim ValueSet honestly — by the time this fires, the edit really has settled.
		FPropertyChangedEvent PropertyEvent(RevisionProperty, EPropertyChangeType::ValueSet);
		FCoreUObjectDelegates::OnObjectPropertyChanged.Broadcast(Road, PropertyEvent);

		It.RemoveCurrent();
	}
}

void UMetaRoadSubsystem::RequestSeamInvalidation(AMetaRoad* Road)
{
	if (Road)
	{
		// Reset rather than add -- same contract as RequestPCGInvalidation above: a fresh edit restarts the
		// quiet period, so a drag keeps pushing the cascade out until the user lets go.
		PendingSeamInvalidation.Emplace(Road, 0);
	}
}

void UMetaRoadSubsystem::FlushPendingSeamInvalidation()
{
	if (PendingSeamInvalidation.IsEmpty() || !FMetaRoadDelegates::GatherSeamDependentsDelegate.IsBound())
	{
		// Nothing bound means no editor mesh-build module -- a packaged game, or a runtime host. The seam
		// itself still builds; it is derived from the authored model, not from this.
		PendingSeamInvalidation.Reset();
		return;
	}

	// DRAINED INTO A LOCAL ARRAY BEFORE ANYTHING IS BROADCAST. MarkRoadDirty below re-enters this subsystem
	// (it calls RequestPCGInvalidation and RequestSeamInvalidation), so acting while iterating the map would
	// mutate the container being walked. The map's own entries are removed first for the same reason: a road
	// dirtied by this cascade must be free to queue its own, on the NEXT tick rather than inside this one.
	TArray<AMetaRoad*> Due;
	for (auto It = PendingSeamInvalidation.CreateIterator(); It; ++It)
	{
		AMetaRoad* Road = It.Key().Get();
		if (!Road)
		{
			It.RemoveCurrent();
			continue;
		}
		if (++It.Value() < PCGInvalidationQuietTicks)
		{
			continue;
		}
		Due.Add(Road);
		It.RemoveCurrent();
	}
	if (Due.IsEmpty())
	{
		return;
	}

	// THE DECISION IS NOT MADE HERE. The delegate answers with the neighbours that actually need rebuilding,
	// because deciding that means recomputing what their builds gather -- which lives in the mesh-build
	// module. Returning every neighbour unconditionally would rebuild the world on every drag, and that
	// mistake has shipped in this plugin before ("always Out of date").
	TArray<AMetaRoad*> NeedRebuild;
	for (AMetaRoad* Road : Due)
	{
		FMetaRoadDelegates::GatherSeamDependentsDelegate.Execute(*Road, NeedRebuild);
	}

	for (AMetaRoad* Neighbour : NeedRebuild)
	{
		if (!Neighbour || Due.Contains(Neighbour))
		{
			continue; // the edited road already knows
		}
		// THE ACTOR OVERLOAD, Source = nullptr. A component payload would send
		// UMagneticSplineComponent::OnMetaRoadDirty re-pinning whatever follows that spline -- authored
		// geometry mutated on an actor whose own data did not change.
		MetaRoad::MarkRoadDirty(Neighbour);
	}
}

void UMetaRoadSubsystem::EndCopySplineTransaction(const TArray<URoadSplineComponent*>& Splines)
{
	TMap<FGuid, ULaneConnection*> Links;

	for(auto& Comp: Splines)
	{
		for (auto& Section : Comp->GetLaneSections())
		{
			auto AddLC = [&](ULaneConnection* LC)
			{
				if (LC && LC->GetGuid().IsValid())
				{
					Links.Emplace(LC->GetGuid(), LC);
				}
			};
			for (auto& Lane : Section.Left)  
			{ 
				AddLC(Lane.PredecessorConnection); 
				AddLC(Lane.SuccessorConnection); 
			}
			for (auto& Lane : Section.Right) 
			{
				AddLC(Lane.PredecessorConnection); 
				AddLC(Lane.SuccessorConnection); 
			}
		}
	};

	for (auto* Spline : Splines)
	{
		auto TryConnect = [&](URoadConnection* RC)
		{
			if (!RC || !RC->LaneConnectionGuid.IsValid()) 
			{
				return;
			}
			if (auto* LC = Links.Find(RC->LaneConnectionGuid))
			{
				RC->ConnectTo(*LC);
			}
		};
		TryConnect(Spline->GetPredecessorConnection());
		TryConnect(Spline->GetSuccessorConnection());
	}
}


void UMetaRoadSubsystem::OnDuplicateActorsBegin()
{
	// When duplicating an Actor, the connection GUIDs must be updated before serialization/deserialization. 
	// For copy-paste operations, this is done in URoadSplineComponent::PreDuplicate(). 
	// However, PreDuplicate() is not called when duplicating actors. 
	// I couldn't find suitable hooks for this in the UObject API. Therefore, we create a hook for all actors on the scene during duplication operations.
	// It's worth noting that this isn't the most optimal solution, as it requires iterating through all actors. 
	// TODO: It might be worth storing a set of registered splines in the UMetaRoadSubsystem.
	for (TActorIterator<AActor> It(GetWorld()); It; ++It)
	{
		It->ForEachComponent<URoadSplineComponent>(true, [&](URoadSplineComponent* Comp)
		{
			Comp->RefreshConnectionGuids();
			Comp->ConnectionGuidSnapshot.Reset();
		});

#if METAROAD_PRO
		// Magnetic-spline anchors snapshot the guids of the lane connections they target; refresh them in
		// the SAME frame (GetAndUpdateGuid's frame-dedup keeps both refreshes consistent).
		It->ForEachComponent<UMagneticSplineComponent>(true, [&](UMagneticSplineComponent* Comp)
		{
			Comp->RefreshAnchorGuidSnapshots();
		});
#endif
	}
}

void UMetaRoadSubsystem::BeginObjectMovement(UObject& Object)
{
	AActor* Actor = Cast<AActor>(&Object);
	if (!Actor)
	{
		return;
	}

	if (!Actor->GetComponentByClass<URoadSplineComponent>())
	{
		return;
	}

	MovingActors.Add(Actor);
}

void UMetaRoadSubsystem::EndObjectMovement(TArray<AActor*>& Actors)
{
	if (MovingActors.Num() > 1)
	{
		for (auto& Actor : MovingActors)
		{
			Actor->ForEachComponent<URoadSplineComponent>(true, [&](URoadSplineComponent* Comp)
			{
				Comp->UpdateMagicTransform(ERoadSplineMagicTransformFilter::OuterOnly);
			});
		}
	}

	MovingActors.Empty();
}

void UMetaRoadSubsystem::OnSplinePostEditImport(URoadSplineComponent* Spline)
{
	PendingSplinesToImport.Add(Spline);
}

#if METAROAD_PRO
void UMetaRoadSubsystem::OnMagneticSplinePostEditImport(UMagneticSplineComponent* Spline)
{
	PendingMagneticSplinesToImport.Add(Spline);
}

void UMetaRoadSubsystem::RequestMagneticSplineRefresh(UMagneticSplineComponent* Spline, bool bOnlyDirtyIfMoved)
{
	// A component asked twice before the drain keeps the STRICTER request: if any caller knows the geometry
	// changed (undo, paste), the road is dirtied whatever the comparison says.
	bool& Existing = PendingMagneticSplinesToRefresh.FindOrAdd(Spline, bOnlyDirtyIfMoved);
	Existing = Existing && bOnlyDirtyIfMoved;
}
#endif

void UMetaRoadSubsystem::OnTrafficControllerPostEditImport(UMetaTrafficController* Controller)
{
	PendingTrafficControllersToImport.Add(Controller);
}

void UMetaRoadSubsystem::RequestDirtyAfterUndo(UActorComponent* Source)
{
	PendingDirtyAfterUndo.Add(Source);
}

#endif // WITH_EDITOR

