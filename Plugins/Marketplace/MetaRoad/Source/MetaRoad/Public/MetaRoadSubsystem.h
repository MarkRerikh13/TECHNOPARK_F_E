 /*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "Subsystems/WorldSubsystem.h"
#include "MetaRoadSubsystem.generated.h"

class AMetaRoad;
class URoadConnection;
class URoadSplineComponent;
class ULaneConnection;
class UMagneticSplineComponent;
class UMetaTrafficController;


UCLASS()
class METAROAD_API UMetaRoadSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	virtual TStatId GetStatId() const override;
	virtual bool IsTickableInEditor() const override { return true; }
	virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override
	{
		return WorldType == EWorldType::Editor || WorldType == EWorldType::PIE || WorldType == EWorldType::Inactive || WorldType == EWorldType::EditorPreview;
	}

#if WITH_EDITOR
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;
	virtual void Tick(float DeltaSeconds) override;

public:
	/**
	 * Rebuilds inter-spline connections for a set of freshly pasted/duplicated splines.
	 * Builds a {ULaneConnection::Guid → ULaneConnection*} map from all lane LCs in `Splines`,
	 * then for each URoadConnection whose LaneConnectionGuid matches an entry in that map,
	 * calls ConnectTo() to restore the link. Only connections within the pasted set are restored
	 * (cross-paste links to non-pasted splines are intentionally left disconnected).
	 */
	static void EndCopySplineTransaction(const TArray<URoadSplineComponent*>& Splines);

	/** Called from URoadSplineComponent::OnRegister() when bWasImported is true.
	 *  Adds the spline to PendingSplinesToImport; connections are restored on the next Tick
	 *  after all components in the same paste operation have been registered. */
	void OnSplinePostEditImport(URoadSplineComponent* Spline);

#if METAROAD_PRO
	/** Magnetic-spline twin of OnSplinePostEditImport(): queues a pasted/duplicated magnetic spline (Mark /
	 *  Sidewalk / …) for a deferred anchor heal (soft references re-pointed into the pasted actor) next Tick.
	 *  PRO only - detail splines do not exist in the Free edition. */
	void OnMagneticSplinePostEditImport(UMagneticSplineComponent* Spline);

	/** Queues a magnetic spline for a deferred UpdateSpline() next Tick — no anchor heal, its soft references are
	 *  already valid. Requested after a LOAD and after an UNDO/REDO.
	 *
	 *  Needed because magnetism keeps TRANSIENT state (the run cache, the magnetized-tangent set) that only
	 *  UpdateSpline() builds, while neither path calls it: `USplineComponent` overrides neither `PostLoad` nor
	 *  `PostEditUndo`. So a loaded level, or an undone unlink, leaves the anchors correct but the runs resolving
	 *  to nothing — the spline looks re-linked while its mesh stays un-magnetized.
	 *
	 *  Deferred to Tick rather than done on the spot for the same reason the paste path defers: the anchors
	 *  resolve THROUGH the actor's other components (registration order on load), and an undo restores the
	 *  component and its metadata as two separate objects whose PostEditUndo order is not specified — reading the
	 *  anchors before the metadata half has been restored would resolve nothing. */
	/** @param bOnlyDirtyIfMoved  see UMagneticSplineComponent::RequestDeferredRefresh -- the LOAD path passes
	 *         true so re-deriving the same curve does not mark the road out of date on every restart. */
	void RequestMagneticSplineRefresh(UMagneticSplineComponent* Spline, bool bOnlyDirtyIfMoved = false);
#endif

	/** Traffic-controller twin of OnSplinePostEditImport(): queues a pasted/duplicated controller for a
	 *  deferred link heal next Tick (after every spline of the same paste has been imported and deduped). */
	void OnTrafficControllerPostEditImport(UMetaTrafficController* Controller);

	/** Queues `MetaRoad::MarkRoadDirty(Source)` for the next Tick, from a context where broadcasting on the spot
	 *  would be unsafe — undo/redo, where the objects in the transaction are restored one by one and a subscriber
	 *  reacting mid-way would read a half-restored graph.
	 *
	 *  It takes the COMPONENT, not the actor: `FMetaRoadDirtyEvent::Source` is what magnetic splines filter on
	 *  (`DoesAnyLinkTarget`), and an actor-level invalidation names no follow target and is skipped by them —
	 *  which would defeat the whole point of dirtying after an undo. */
	void RequestDirtyAfterUndo(UActorComponent* Source);

	/**
	 * Queues the editor-wide "this road's authoring data changed" notification for `Road`, coalesced over a
	 * short quiet period.
	 *
	 * TWO callers, and they are the two halves of one contract: MetaRoad::MarkRoadDirty (the road was EDITED —
	 * AuthoringRevision moved) and IRoadMeshBuildHost::TryCommitRoadSnapshot (the road was BUILT — Revision and
	 * bStale moved). The snapshot nodes' Crc folds the second pair and not the first, so an edit alone can
	 * never make them re-emit; Rebuild / Bake / the Details "Update" do not go through MarkRoadDirty at all.
	 * Nothing else should call it.
	 *
	 * The notification is a direct FCoreUObjectDelegates::OnObjectPropertyChanged broadcast — the channel
	 * PCG's FPCGActorAndComponentMapping listens on, and one PCG itself broadcasts by hand (UPCGComponent
	 * does it twice). It must NOT be spelled as AMetaRoad::PostEditChangeProperty: that re-enters the actor's
	 * own hook, which drives RequestActorLandscapeUpdateDelegate and would rasterize the landscape on every
	 * road edit.
	 *
	 * DEFERRED AND COALESCED, not immediate, for a reason that is easy to miss: the PCG handler ignores
	 * EPropertyChangeType::Interactive outright, so the broadcast has to claim ValueSet to be heard at all —
	 * and MarkRoadDirty fires once per input frame while a spline point is being dragged. Broadcasting on the
	 * spot would therefore regenerate every dependent PCG component every frame of the drag. Waiting for a
	 * couple of quiet Ticks turns a whole drag into one notification, the same way the landscape subsystem
	 * already collapses N staggered snapshot commits into one layer rebuild.
	 */
	void RequestPCGInvalidation(AMetaRoad* Road);

	/**
	 * Queues the CROSS-ACTOR half of an edit: the roads joined to `Road` that must now rebuild too.
	 *
	 * MarkRoadDirty is actor-scoped, and deliberately so -- but two joined roads are two separate meshes and
	 * each derives its half of the joint from the OTHER road's authored data. Editing a road's grade, its
	 * length, or the station a lane ends at therefore changes what its neighbour's mesh should be while
	 * changing nothing inside that neighbour, which then goes on reporting itself up to date.
	 *
	 * DEFERRED AND COALESCED, on the same quiet-tick counter as the PCG notification and for the same reason:
	 * MarkRoadDirty fires once per input frame during a drag, and the work here is a graph walk plus a digest
	 * per candidate. One settled edit, one cascade.
	 *
	 * The decision of which neighbours actually moved is NOT made here -- see
	 * FMetaRoadDelegates::GatherSeamDependentsDelegate, which the mesh-build module binds. With nothing bound
	 * this is a no-op, which is the correct behaviour in a packaged game.
	 */
	void RequestSeamInvalidation(AMetaRoad* Road);

	const TSet<TWeakObjectPtr<AActor>>& GetMovingActors() const { return MovingActors; }

private:
	/**
	 * Bound to FEditorDelegates::OnDuplicateActorsBegin and OnEditPasteActorsBegin.
	 * Calls URoadSplineComponent::RefreshConnectionGuids() on every spline in the world so that
	 * URoadConnection::LaneConnectionGuid values are populated before T3D serialization.
	 * This is the actor-duplicate equivalent of the PreDuplicate() call used on the binary-dup path.
	 */
	void OnDuplicateActorsBegin();
	void BeginObjectMovement(UObject& Object);
	void EndObjectMovement(TArray<AActor*>& Actors);

	TSet<TWeakObjectPtr<AActor>> MovingActors;

	/** Splines that have been pasted/duplicated and are waiting for EndCopySplineTransaction on the next Tick. */
	TSet<TWeakObjectPtr<URoadSplineComponent>> PendingSplinesToImport;

#if METAROAD_PRO
	/** Magnetic splines that have been pasted/duplicated and are waiting for their anchor heal on the next Tick. */
	TSet<TWeakObjectPtr<UMagneticSplineComponent>> PendingMagneticSplinesToImport;

	/** Magnetic splines (loaded, undone/redone) waiting for the UpdateSpline() that rebuilds their transient
	 *  magnetic state on the next Tick. Kept separate from the import set: this path must NOT heal anchors. */
	TMap<TWeakObjectPtr<UMagneticSplineComponent>, bool /*bOnlyDirtyIfMoved*/> PendingMagneticSplinesToRefresh;
#endif

	/** Traffic controllers that have been pasted/duplicated and are waiting for their link heal on the next Tick. */
	TSet<TWeakObjectPtr<UMetaTrafficController>> PendingTrafficControllersToImport;

	/** Components whose undo/redo still owes a MarkRoadDirty broadcast on the next Tick. */
	TSet<TWeakObjectPtr<UActorComponent>> PendingDirtyAfterUndo;

	/** Roads owing a PCG invalidation broadcast, each with the number of consecutive quiet Ticks it has had.
	 *  A fresh RequestPCGInvalidation resets its entry to 0; the broadcast fires at PCGInvalidationQuietTicks. */
	TMap<TWeakObjectPtr<AMetaRoad>, int32> PendingPCGInvalidation;

	/** Roads whose JOINED neighbours still owe a staleness check, on the same quiet-tick counter. */
	TMap<TWeakObjectPtr<AMetaRoad>, int32> PendingSeamInvalidation;

	void FlushPendingSeamInvalidation();

	/** Consecutive Ticks without a further edit before a road's PCG notification is sent. Two is enough to
	 *  collapse a drag (which requests on every input frame) and short enough to feel immediate. */
	static constexpr int32 PCGInvalidationQuietTicks = 2;

	/** Drains PendingPCGInvalidation. Called once per Tick. */
	void FlushPendingPCGInvalidation();

#endif // WITH_EDITOR
};
