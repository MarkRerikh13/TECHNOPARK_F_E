/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "Components/ActorComponent.h"
#include "Attributes/RoadLaneAttributeSignal.h"
#include "MetaTrafficController.generated.h"

class URoadSplineComponent;
class UMetaTrafficController;

/**
 * One controller->signal link (analog of the OpenDRIVE <control signalId> record).
 * SignalId is the primary key (FRoadLaneAttributeValueSignal::SignalId of the linked
 * attribute key); Spline is a resolve accelerator and the paste-heal handle. Links are
 * intra-actor: the signal always lives on a URoadSplineComponent of the owning AMetaRoad.
 */
USTRUCT()
struct METAROAD_API FMetaTrafficSignalLink
{
	GENERATED_USTRUCT_BODY()

	UPROPERTY(VisibleAnywhere, Category = TrafficSignalLink)
	FGuid SignalId;

	UPROPERTY(VisibleAnywhere, Category = TrafficSignalLink)
	TSoftObjectPtr<URoadSplineComponent> Spline;

	// Component-name remap handle for paste healing (same idiom as FMagneticSplineAnchor_SplinePoint).
	UPROPERTY(VisibleAnywhere, Category = TrafficSignalLink)
	FName SplineName;
};

/** Transient resolved address of a linked signal key inside the owning actor's road layout.
 *  Never serialized - key/lane/section indices are only stable until the next layout edit. */
struct METAROAD_API FMetaTrafficResolvedSignal
{
	FGuid SignalId;
	URoadSplineComponent* Spline = nullptr;
	int SectionIndex = INDEX_NONE;
	int LaneIndex = 0;
	int KeyIndex = INDEX_NONE;

	bool IsResolved() const { return Spline != nullptr; }

	/** Re-reads the attribute key from the layout; null when the address went stale
	 *  (verified by matching SignalId at KeyIndex). */
	const FRoadLaneAttributeKey* GetKey() const;

	/** Re-reads the signal value from the layout; null when the address went stale. */
	const FRoadLaneAttributeValueSignal* GetSignal() const;
};

/**
 * One phase of the controller cycle (analog of the OpenSCENARIO Phase).
 * SignalStates is PARALLEL to UMetaTrafficController::Signals - one state per link,
 * maintained exclusively by the controller's editing API.
 */
USTRUCT()
struct METAROAD_API FMetaTrafficPhase
{
	GENERATED_USTRUCT_BODY()

	// Semantic phase name (OSC convention: off, stop, attention, stop_attention, go, go_exclusive)
	UPROPERTY(EditAnywhere, Category = TrafficPhase)
	FString Name;

	// Phase duration [seconds]
	UPROPERTY(EditAnywhere, Category = TrafficPhase, meta = (ClampMin = "0.0"))
	double Duration = 10.0;

	UPROPERTY()
	TArray<EMetaTrafficSignalState> SignalStates;
};

DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FMetaTrafficPhaseChanged, UMetaTrafficController*, Controller, int32, PhaseIndex);

/**
 * Traffic light controller: groups dynamic Signal attribute keys of the owning AMetaRoad
 * (analog of the OpenDRIVE <controller>) and runs a looping phase sequence over them
 * (analog of the OpenSCENARIO TrafficSignalController). Pure data + a minimal runtime
 * clock; produces no geometry, so it is NOT an IRoadComponent.
 *
 * Editing invariant: Signals[] and every Phases[].SignalStates[] are parallel arrays -
 * mutate them only through the API below (the editor UI does).
 */
UCLASS(ClassGroup = (MetaRoad), meta = (BlueprintSpawnableComponent), HideCategories = (Activation, Cooking, Tags, AssetUserData, Navigation, ComponentReplication, Replication))
class METAROAD_API UMetaTrafficController : public UActorComponent
{
	GENERATED_BODY()

public:
	UMetaTrafficController();

	// Stable identity: OpenDRIVE <controller id> == OpenSCENARIO controller name on export.
	// Backfilled in OnRegister, deduplicated against sibling controllers after paste.
	UPROPERTY(VisibleAnywhere, AdvancedDisplay, Category = "Traffic Controller")
	FGuid ControllerId;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Traffic Controller")
	FString DisplayName;

	// OSC TrafficSignalController.delay: shift of the first phase relative to SyncReference
	// ("green wave"). Only meaningful when SyncReference is set; also used as the initial
	// clock offset of the runtime auto-advance.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Traffic Controller", meta = (ClampMin = "0.0"))
	double Delay = 0.0;

	// OSC TrafficSignalController.reference: the coordinated controller Delay is relative to.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Traffic Controller")
	TSoftObjectPtr<UMetaTrafficController> SyncReference;

	// Advance phases by Duration on game-world tick (PIE / runtime).
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Traffic Controller")
	bool bAutoAdvance = true;

	// Controlled signals; parallel to every FMetaTrafficPhase::SignalStates. Edit via API only.
	UPROPERTY()
	TArray<FMetaTrafficSignalLink> Signals;

	// The looping phase sequence (after the last phase the first repeats). Edit via API only.
	UPROPERTY()
	TArray<FMetaTrafficPhase> Phases;

	UPROPERTY(BlueprintAssignable, Category = "Traffic Controller")
	FMetaTrafficPhaseChanged OnPhaseChanged;

#if WITH_EDITORONLY_DATA
	// Editor view-state: which phase the viewport previews (signal/link state colors).
	// Written by the Details phase list, read by URoadLaneAttributeSignalDescriptor drawing.
	// Deliberately transient and non-transactional.
	UPROPERTY(Transient)
	int32 EditorPreviewPhaseIndex = 0;
#endif

public:
	//~ Editing API - the only legal way to mutate Signals/Phases (keeps the arrays parallel).
	//  Callers own Modify()/transaction semantics.

	/** Adds a link (no-op when the id is already linked). New link gets Red in every phase.
	 *  Returns the link index. */
	int32 AddSignalLink(const FGuid& SignalId, URoadSplineComponent* Spline);
	bool RemoveSignalLink(const FGuid& SignalId);
	void RemoveSignalLinkAt(int32 LinkIndex);
	int32 FindSignalLinkIndex(const FGuid& SignalId) const;

	/** Appends a phase. States start as a copy of the last phase (or all Red). Returns its index. */
	int32 AddPhase(const FString& Name = FString());
	int32 DuplicatePhase(int32 PhaseIndex);
	void RemovePhaseAt(int32 PhaseIndex);
	void MovePhase(int32 FromIndex, int32 ToIndex);

	bool SetSignalStateInPhase(int32 PhaseIndex, int32 LinkIndex, EMetaTrafficSignalState State);
	EMetaTrafficSignalState GetSignalStateInPhase(int32 PhaseIndex, int32 LinkIndex) const;

	/** Defensive normalization of the parallel arrays (e.g. after external undo surgery). */
	void EnsurePhaseArraysSynced();

public:
	//~ Runtime phase clock (minimal: a looping timer over Phases[].Duration)

	UFUNCTION(BlueprintCallable, Category = "Traffic Controller")
	void SetPhase(int32 PhaseIndex);

	UFUNCTION(BlueprintCallable, Category = "Traffic Controller")
	void AdvancePhase();

	UFUNCTION(BlueprintPure, Category = "Traffic Controller")
	int32 GetCurrentPhaseIndex() const { return CurrentPhaseIndex; }

	/** State of a linked signal in the CURRENT phase (Off when unknown). */
	UFUNCTION(BlueprintPure, Category = "Traffic Controller")
	EMetaTrafficSignalState GetSignalState(const FGuid& SignalId) const;

	virtual void BeginPlay() override;
	virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;

public:
	//~ Link resolution (lazy transient cache, index-parallel to Signals)

	const TArray<FMetaTrafficResolvedSignal>& GetResolvedSignals() const;
	void InvalidateResolveCache() { bResolveCacheValid = false; }

public:
	//~ Component lifecycle / copy-paste healing

	virtual void OnRegister() override;
	virtual void OnUnregister() override;

#if WITH_EDITOR
	virtual void PostEditImport() override;
	virtual void PostDuplicate(bool bDuplicateForPIE) override;
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
	virtual void PostEditUndo() override;

	/** Re-points link soft ptrs into the owning actor after paste/duplicate and dedups
	 *  ControllerId against sibling controllers. Runs from the UMetaRoadSubsystem post-import
	 *  queue - outside transactions, same contract as EndCopySplineTransaction. */
	void HealLinksAfterPaste();
#endif

private:
	void ResolveSignals() const;
	void OnMetaRoadDirty(const struct FMetaRoadDirtyEvent& Event);

private:
	// Runtime clock state
	int32 CurrentPhaseIndex = 0;
	double PhaseElapsed = 0.0;

	// Lazy resolve cache, parallel to Signals
	mutable TArray<FMetaTrafficResolvedSignal> ResolvedSignals;
	mutable bool bResolveCacheValid = false;

	// Deferred paste heal flag (see HealLinksAfterPaste)
	bool bPendingLinkResolve = false;

	FDelegateHandle DirtyDelegateHandle;
};
