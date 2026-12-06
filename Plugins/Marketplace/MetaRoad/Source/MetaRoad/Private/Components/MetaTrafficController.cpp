/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "Components/MetaTrafficController.h"
#include "Components/RoadSplineComponent.h"
#include "MetaRoadTypes.h"
#include "MetaRoadActor.h"
#include "MetaRoadSubsystem.h"
#include "GameFramework/Actor.h"
#include "Engine/World.h" // UWorld::IsGameWorld (non-unity plugin builds don't inherit it)

#if WITH_EDITOR
#include "Editor.h"
#endif

namespace TrafficControllerLocal
{
	// Iteration guard for zero-duration phase cycles in TickComponent.
	constexpr double MinPhaseDuration = 0.001;
}

const FRoadLaneAttributeKey* FMetaTrafficResolvedSignal::GetKey() const
{
	if (!Spline || !Spline->GetLaneSections().IsValidIndex(SectionIndex))
	{
		return nullptr;
	}

	const FRoadLaneSection& Section = Spline->GetLaneSections()[SectionIndex];
	if (!Section.CheckLaneIndex(LaneIndex))
	{
		return nullptr;
	}

	// The lane may hold several signal-typed attributes (native + Blueprint descriptors);
	// the (KeyIndex, SignalId) pair disambiguates and detects stale addresses.
	for (const auto& Pair : Section.GetLaneByIndex(LaneIndex).Attributes)
	{
		const FRoadLaneAttribute& Attribute = Pair.Value;
		if (!Attribute.IsChildOf<FRoadLaneAttributeValueSignal>() || !Attribute.Keys.IsValidIndex(KeyIndex))
		{
			continue;
		}
		const FRoadLaneAttributeKey& Key = Attribute.Keys[KeyIndex];
		const FRoadLaneAttributeValueSignal* Signal = Key.GetValuePtr<FRoadLaneAttributeValueSignal>();
		if (Signal && Signal->SignalId == SignalId)
		{
			return &Key;
		}
	}
	return nullptr;
}

const FRoadLaneAttributeValueSignal* FMetaTrafficResolvedSignal::GetSignal() const
{
	const FRoadLaneAttributeKey* Key = GetKey();
	return Key ? Key->GetValuePtr<FRoadLaneAttributeValueSignal>() : nullptr;
}

UMetaTrafficController::UMetaTrafficController()
{
	PrimaryComponentTick.bCanEverTick = true;
	PrimaryComponentTick.bStartWithTickEnabled = true;
}

// ---------------------------------------------------------------------------
// Editing API
// ---------------------------------------------------------------------------

int32 UMetaTrafficController::AddSignalLink(const FGuid& SignalId, URoadSplineComponent* Spline)
{
	if (!SignalId.IsValid())
	{
		return INDEX_NONE;
	}

	const int32 Existing = FindSignalLinkIndex(SignalId);
	if (Existing != INDEX_NONE)
	{
		return Existing;
	}

	FMetaTrafficSignalLink& Link = Signals.AddDefaulted_GetRef();
	Link.SignalId = SignalId;
	Link.Spline = Spline;
	Link.SplineName = Spline ? Spline->GetFName() : NAME_None;

	for (FMetaTrafficPhase& Phase : Phases)
	{
		Phase.SignalStates.Add(EMetaTrafficSignalState::Red);
	}

	InvalidateResolveCache();
	return Signals.Num() - 1;
}

bool UMetaTrafficController::RemoveSignalLink(const FGuid& SignalId)
{
	const int32 LinkIndex = FindSignalLinkIndex(SignalId);
	if (LinkIndex == INDEX_NONE)
	{
		return false;
	}
	RemoveSignalLinkAt(LinkIndex);
	return true;
}

void UMetaTrafficController::RemoveSignalLinkAt(int32 LinkIndex)
{
	if (!Signals.IsValidIndex(LinkIndex))
	{
		return;
	}

	Signals.RemoveAt(LinkIndex);
	for (FMetaTrafficPhase& Phase : Phases)
	{
		if (Phase.SignalStates.IsValidIndex(LinkIndex))
		{
			Phase.SignalStates.RemoveAt(LinkIndex);
		}
	}
	InvalidateResolveCache();
}

int32 UMetaTrafficController::FindSignalLinkIndex(const FGuid& SignalId) const
{
	return Signals.IndexOfByPredicate([&](const FMetaTrafficSignalLink& Link) { return Link.SignalId == SignalId; });
}

int32 UMetaTrafficController::AddPhase(const FString& Name)
{
	FMetaTrafficPhase& Phase = Phases.AddDefaulted_GetRef();
	Phase.Name = Name.IsEmpty() ? FString::Printf(TEXT("Phase %d"), Phases.Num()) : Name;

	if (Phases.Num() > 1)
	{
		Phase.SignalStates = Phases[Phases.Num() - 2].SignalStates;
	}
	else
	{
		Phase.SignalStates.Init(EMetaTrafficSignalState::Red, Signals.Num());
	}
	return Phases.Num() - 1;
}

int32 UMetaTrafficController::DuplicatePhase(int32 PhaseIndex)
{
	if (!Phases.IsValidIndex(PhaseIndex))
	{
		return INDEX_NONE;
	}
	// Copy first: AddDefaulted may reallocate and invalidate a reference into Phases.
	FMetaTrafficPhase Copy = Phases[PhaseIndex];
	Phases.Insert(MoveTemp(Copy), PhaseIndex + 1);
	return PhaseIndex + 1;
}

void UMetaTrafficController::RemovePhaseAt(int32 PhaseIndex)
{
	if (!Phases.IsValidIndex(PhaseIndex))
	{
		return;
	}
	Phases.RemoveAt(PhaseIndex);
	if (CurrentPhaseIndex >= Phases.Num())
	{
		CurrentPhaseIndex = FMath::Max(0, Phases.Num() - 1);
	}
}

void UMetaTrafficController::MovePhase(int32 FromIndex, int32 ToIndex)
{
	if (!Phases.IsValidIndex(FromIndex) || !Phases.IsValidIndex(ToIndex) || FromIndex == ToIndex)
	{
		return;
	}
	FMetaTrafficPhase Phase = MoveTemp(Phases[FromIndex]);
	Phases.RemoveAt(FromIndex);
	Phases.Insert(MoveTemp(Phase), ToIndex);
}

bool UMetaTrafficController::SetSignalStateInPhase(int32 PhaseIndex, int32 LinkIndex, EMetaTrafficSignalState State)
{
	if (!Phases.IsValidIndex(PhaseIndex) || !Signals.IsValidIndex(LinkIndex))
	{
		return false;
	}
	EnsurePhaseArraysSynced();
	Phases[PhaseIndex].SignalStates[LinkIndex] = State;
	return true;
}

EMetaTrafficSignalState UMetaTrafficController::GetSignalStateInPhase(int32 PhaseIndex, int32 LinkIndex) const
{
	if (Phases.IsValidIndex(PhaseIndex) && Phases[PhaseIndex].SignalStates.IsValidIndex(LinkIndex))
	{
		return Phases[PhaseIndex].SignalStates[LinkIndex];
	}
	return EMetaTrafficSignalState::Off;
}

void UMetaTrafficController::EnsurePhaseArraysSynced()
{
	for (FMetaTrafficPhase& Phase : Phases)
	{
		if (Phase.SignalStates.Num() != Signals.Num())
		{
			Phase.SignalStates.SetNum(Signals.Num());
		}
	}
}

// ---------------------------------------------------------------------------
// Runtime phase clock
// ---------------------------------------------------------------------------

void UMetaTrafficController::SetPhase(int32 PhaseIndex)
{
	if (Phases.Num() == 0)
	{
		return;
	}
	CurrentPhaseIndex = ((PhaseIndex % Phases.Num()) + Phases.Num()) % Phases.Num();
	PhaseElapsed = 0.0;
	OnPhaseChanged.Broadcast(this, CurrentPhaseIndex);
}

void UMetaTrafficController::AdvancePhase()
{
	SetPhase(CurrentPhaseIndex + 1);
}

EMetaTrafficSignalState UMetaTrafficController::GetSignalState(const FGuid& SignalId) const
{
	return GetSignalStateInPhase(CurrentPhaseIndex, FindSignalLinkIndex(SignalId));
}

void UMetaTrafficController::BeginPlay()
{
	Super::BeginPlay();

	EnsurePhaseArraysSynced();
	InvalidateResolveCache();

	CurrentPhaseIndex = 0;
	// OSC delay semantics approximated as an initial clock offset: the first phase
	// effectively lasts Duration + Delay on the first cycle.
	PhaseElapsed = -Delay;

	if (Phases.Num() > 0)
	{
		OnPhaseChanged.Broadcast(this, CurrentPhaseIndex);
	}
}

void UMetaTrafficController::TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);

	const UWorld* World = GetWorld();
	if (!World || !World->IsGameWorld() || !bAutoAdvance || Phases.Num() == 0)
	{
		return;
	}

	PhaseElapsed += DeltaTime;

	// Guarded loop: skips through short phases; MinPhaseDuration prevents an infinite
	// cycle when every duration is zero.
	int32 Guard = Phases.Num();
	while (Guard-- > 0)
	{
		const double Duration = FMath::Max(Phases[CurrentPhaseIndex].Duration, TrafficControllerLocal::MinPhaseDuration);
		if (PhaseElapsed < Duration)
		{
			break;
		}
		const double Overflow = PhaseElapsed - Duration;
		AdvancePhase();                 // resets PhaseElapsed to 0
		PhaseElapsed = Overflow;
	}
}

// ---------------------------------------------------------------------------
// Link resolution
// ---------------------------------------------------------------------------

const TArray<FMetaTrafficResolvedSignal>& UMetaTrafficController::GetResolvedSignals() const
{
	if (!bResolveCacheValid)
	{
		ResolveSignals();
		bResolveCacheValid = true;
	}
	return ResolvedSignals;
}

void UMetaTrafficController::ResolveSignals() const
{
	ResolvedSignals.Reset(Signals.Num());

	AActor* Owner = GetOwner();
	for (const FMetaTrafficSignalLink& Link : Signals)
	{
		FMetaTrafficResolvedSignal& Resolved = ResolvedSignals.AddDefaulted_GetRef();
		Resolved.SignalId = Link.SignalId;

		if (!Owner || !Link.SignalId.IsValid())
		{
			continue;
		}

		auto TryResolveIn = [&](URoadSplineComponent& Spline) -> bool
		{
			bool bFound = false;
			MetaRoad::ForEachSignalKey(Spline, [&](int SectionIndex, int LaneIndex, FRoadLaneAttribute&, int KeyIndex, FRoadLaneAttributeValueSignal& Signal)
			{
				if (Signal.SignalId == Link.SignalId)
				{
					Resolved.Spline = &Spline;
					Resolved.SectionIndex = SectionIndex;
					Resolved.LaneIndex = LaneIndex;
					Resolved.KeyIndex = KeyIndex;
					bFound = true;
					return false;
				}
				return true;
			});
			return bFound;
		};

		// Anchor-style resolve order: the stored spline first (valid and same actor), then
		// a guid search across every spline of the owning actor.
		URoadSplineComponent* Preferred = Link.Spline.Get();
		if (Preferred && Preferred->GetOwner() == Owner && TryResolveIn(*Preferred))
		{
			continue;
		}

		MetaRoad::ForEachSignalKey(*Owner, [&](URoadSplineComponent& Spline, int SectionIndex, int LaneIndex, FRoadLaneAttribute&, int KeyIndex, FRoadLaneAttributeValueSignal& Signal)
		{
			if (Signal.SignalId == Link.SignalId)
			{
				Resolved.Spline = &Spline;
				Resolved.SectionIndex = SectionIndex;
				Resolved.LaneIndex = LaneIndex;
				Resolved.KeyIndex = KeyIndex;
				return false;
			}
			return true;
		});
	}
}

void UMetaTrafficController::OnMetaRoadDirty(const FMetaRoadDirtyEvent& Event)
{
	if (Event.Road == GetOwner())
	{
		InvalidateResolveCache();
	}
}

// ---------------------------------------------------------------------------
// Component lifecycle / copy-paste healing
// ---------------------------------------------------------------------------

void UMetaTrafficController::OnRegister()
{
	Super::OnRegister();

	// Backfill identity for controllers created without one (e.g. added in the Blueprint
	// editor SCS) - same idiom as the magnetic-spline guid backfill.
	if (!ControllerId.IsValid())
	{
		ControllerId = FGuid::NewGuid();
	}

#if WITH_EDITOR
	const UWorld* World = GetWorld();
	if (GIsEditor && World && !World->IsGameWorld())
	{
		if (!DirtyDelegateHandle.IsValid())
		{
			DirtyDelegateHandle = FMetaRoadDelegates::OnMetaRoadDirtyDelegate.AddUObject(
				this, &UMetaTrafficController::OnMetaRoadDirty);
		}

		if (bPendingLinkResolve)
		{
			bPendingLinkResolve = false;
			// Defer link healing to the subsystem Tick so every pasted component of the actor
			// is registered (and its signal ids deduped) first.
			if (UMetaRoadSubsystem* Subsystem = World->GetSubsystem<UMetaRoadSubsystem>())
			{
				Subsystem->OnTrafficControllerPostEditImport(this);
			}
		}
	}
#endif
}

void UMetaTrafficController::OnUnregister()
{
#if WITH_EDITOR
	if (DirtyDelegateHandle.IsValid())
	{
		FMetaRoadDelegates::OnMetaRoadDirtyDelegate.Remove(DirtyDelegateHandle);
		DirtyDelegateHandle.Reset();
	}
#endif
	Super::OnUnregister();
}

#if WITH_EDITOR

void UMetaTrafficController::PostEditImport()
{
	Super::PostEditImport();
	// T3D paste: link guids arrive in the serialized text; only the soft-ptr heal is deferred.
	bPendingLinkResolve = true;
}

void UMetaTrafficController::PostDuplicate(bool bDuplicateForPIE)
{
	Super::PostDuplicate(bDuplicateForPIE);
	if (!bDuplicateForPIE)
	{
		bPendingLinkResolve = true;
	}
}

void UMetaTrafficController::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	// Deliberate deviation from the MarkRoadDirty contract: the generated mesh does not
	// depend on controller data, so a full preview rebuild would be pure waste. A viewport
	// redraw is all the visualizer needs.
	InvalidateResolveCache();
	if (GEditor)
	{
		GEditor->RedrawLevelEditingViewports(true);
	}
}

void UMetaTrafficController::PostEditUndo()
{
	Super::PostEditUndo();
	// Undo restores Signals/Phases and possibly the road layout without a MarkRoadDirty broadcast.
	InvalidateResolveCache();
}

void UMetaTrafficController::HealLinksAfterPaste()
{
	AActor* Owner = GetOwner();
	if (!Owner)
	{
		return;
	}

	// No Modify(): runs outside transactions (subsystem Tick), same as EndCopySplineTransaction.

	TMap<FName, URoadSplineComponent*> SplinesByName;
	TInlineComponentArray<URoadSplineComponent*> Splines(Owner);
	for (URoadSplineComponent* Spline : Splines)
	{
		SplinesByName.Add(Spline->GetFName(), Spline);
	}

	for (FMetaTrafficSignalLink& Link : Signals)
	{
		URoadSplineComponent* Current = Link.Spline.Get();
		if (Current && Current->GetOwner() == Owner)
		{
			continue;
		}

		// Name remap inside the pasted actor (anchor resolve order: soft ptr -> name -> guid).
		if (URoadSplineComponent* const* ByName = SplinesByName.Find(Link.SplineName))
		{
			Link.Spline = *ByName;
			continue;
		}

		// Guid search across the whole actor; a miss leaves the link stale (drawn red).
		MetaRoad::ForEachSignalKey(*Owner, [&](URoadSplineComponent& Spline, int, int, FRoadLaneAttribute&, int, FRoadLaneAttributeValueSignal& Signal)
		{
			if (Signal.SignalId == Link.SignalId)
			{
				Link.Spline = &Spline;
				Link.SplineName = Spline.GetFName();
				return false;
			}
			return true;
		});
	}

	// A controller pasted next to its original must not share its identity.
	TInlineComponentArray<UMetaTrafficController*> Controllers(Owner);
	for (UMetaTrafficController* Other : Controllers)
	{
		if (Other != this && Other->ControllerId.IsValid() && Other->ControllerId == ControllerId)
		{
			ControllerId = FGuid::NewGuid();
			break;
		}
	}

	InvalidateResolveCache();
}

#endif // WITH_EDITOR
