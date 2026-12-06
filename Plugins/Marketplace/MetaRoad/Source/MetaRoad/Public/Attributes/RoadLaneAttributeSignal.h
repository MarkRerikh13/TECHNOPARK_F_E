/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "Attributes/RoadLaneAttributeDescriptor.h"
#include "RoadLaneAttributeSignal.generated.h"

class AActor;
class UMetaTrafficController;
struct FRoadLaneAttributeValueSignal;

/**
 * Observable state of a traffic signal within one controller phase.
 * Richer than a plain open/closed flag on purpose: Carla operates on R/Y/G,
 * OpenSCENARIO phases carry per-bulb patterns, and MassTraffic distinguishes
 * PrepareToStop/PrepareToGo. An open/closed flag is always derivable
 * (Green -> open), the reverse is not.
 */
UENUM(BlueprintType)
enum class EMetaTrafficSignalState : uint8
{
	Off,
	Red,
	RedYellow,
	Green,
	Yellow,
};

/** What kind of signal head this attribute represents. Drives the default
 *  OpenDRIVE type code and the bulb layout of the exported state strings. */
UENUM(BlueprintType)
enum class EMetaTrafficSignalKind : uint8
{
	// 3-bulb vehicle traffic light (OpenDRIVE type 1000001)
	TrafficLight,
	// 2-bulb pedestrian light (OpenDRIVE type 1000002)
	PedestrianLight,
};

namespace MetaRoad
{
	/** OpenSCENARIO/esmini bulb-pattern string for a signal state, bulbs listed
	 *  top to bottom and separated by ';' (e.g. Green -> "off;off;on"). */
	METAROAD_API FString SignalStateToBulbString(EMetaTrafficSignalKind Kind, EMetaTrafficSignalState State);

	/** True when the state allows vehicles to enter the controlled lane (MassTraffic "open"). */
	inline bool IsSignalStateOpen(EMetaTrafficSignalState State) { return State == EMetaTrafficSignalState::Green; }

	/** Visits every Signal attribute key of the spline (per-lane attributes whose value struct
	 *  derives from FRoadLaneAttributeValueSignal; the centre lane never holds signals).
	 *  The key's SOffset is lane-relative, as stored. Return false from the visitor to stop. */
	METAROAD_API void ForEachSignalKey(URoadSplineComponent& Spline,
		TFunctionRef<bool(int SectionIndex, int LaneIndex, FRoadLaneAttribute& Attribute, int KeyIndex, FRoadLaneAttributeValueSignal& Signal)> Visitor);

	/** Visits every Signal attribute key on every URoadSplineComponent of the actor. */
	METAROAD_API void ForEachSignalKey(AActor& RoadActor,
		TFunctionRef<bool(URoadSplineComponent& Spline, int SectionIndex, int LaneIndex, FRoadLaneAttribute& Attribute, int KeyIndex, FRoadLaneAttributeValueSignal& Signal)> Visitor);

	/** Backfills invalid SignalIds and regenerates ids on `Spline` that collide with a signal id
	 *  already used by ANOTHER component of the same actor (or earlier on this spline): a pasted
	 *  copy loses its ids, the original keeps them - so controller links never jump to the copy.
	 *  Caller owns Modify()/transaction semantics. Returns the number of ids (re)assigned. */
	METAROAD_API int DeduplicateSignalIds(URoadSplineComponent& Spline);

#if WITH_EDITOR
	/** Viewport color of a signal state (shared by descriptor drawing and any host UI). */
	METAROAD_API FColor GetSignalStateColor(EMetaTrafficSignalState State);

	/** World pose of a signal key: Base = anchor on the road surface, Head = Base lifted by
	 *  the signal's ZOffset along the road up-vector. False when the address is stale. */
	METAROAD_API bool GetSignalWorldPose(const URoadSplineComponent& Spline, int SectionIndex, int LaneIndex, int KeyIndex, FVector& OutBase, FVector& OutHead);
#endif
}

/**
 * A dynamic traffic signal (analog of the OpenDRIVE <signal dynamic="yes"> record).
 * Stored as a per-lane stepped attribute: the owning lane defines both the controlled
 * lane and the traffic direction, so OpenDRIVE orientation/<validity> need no fields
 * here - exporters derive them from the lane.
 *
 * SignalId is the stable identity used by UMetaTrafficController links and by future
 * OpenDRIVE/OpenSCENARIO export ids. It survives every duplication path verbatim;
 * uniqueness inside one AMetaRoad is maintained by
 * URoadLaneAttributeSignalDescriptor::InitializeNewKey (fresh id on key creation)
 * and by the paste dedup pass in UMetaRoadSubsystem.
 */
USTRUCT(BlueprintType, Blueprintable)
struct METAROAD_API FRoadLaneAttributeValueSignal : public FRoadLaneAttributeValue
{
	GENERATED_USTRUCT_BODY()

	virtual ~FRoadLaneAttributeValueSignal() {}

	// Stable identity for controller links and export ids. Assigned on key creation.
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = AttributeKey, AdvancedDisplay)
	FGuid SignalId;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = AttributeKey)
	EMetaTrafficSignalKind Kind = EMetaTrafficSignalKind::TrafficLight;

	// Height of the signal head above the road surface [cm] (OpenDRIVE zOffset, exported in meters)
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = AttributeKey)
	double ZOffset = 500.0;

	// OpenDRIVE country code override. Empty = derived ("OpenDRIVE" for dynamic signal catalog).
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = AttributeKey, AdvancedDisplay)
	FString Country;

	// OpenDRIVE type code override. Empty = derived from Kind (1000001 / 1000002).
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = AttributeKey, AdvancedDisplay)
	FString Type;

	// OpenDRIVE subtype code override. Empty = derived ("-1").
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = AttributeKey, AdvancedDisplay)
	FString SubType;

	/** Effective OpenDRIVE codes: the override field when set, otherwise the Kind-derived default. */
	FString GetEffectiveCountry() const;
	FString GetEffectiveType() const;
	FString GetEffectiveSubType() const;
};

/**
 * A traffic light or dynamic sign controlling one lane - the stop line's counterpart in the data model.
 *
 * Place a key where the signal governs traffic. The LANE it sits on defines everything else: which lane is
 * controlled, and in which direction it applies - so a signal never needs its own direction settings. Each key
 * covers the stretch from itself to the next key in traffic direction; the viewport draws that association
 * line with an arrowhead.
 *
 * Only the pole marker is drawn in the editor - no mesh is generated. Put the actual light model on the road
 * with a Spline Mesh / Spline Actor attribute, or place it by hand.
 *
 * To make it switch, link the key to a Traffic Controller (right-click the key), which drives its state
 * through the controller's phases. Every signal carries a stable id that survives copy/paste, so those links
 * are not lost when roads are duplicated.
 *
 * Lanes only - it cannot be placed on the section centre line, which has no traffic direction of its own.
 */
UCLASS(BlueprintType, DisplayName = "Signal")
class METAROAD_API URoadLaneAttributeSignalDescriptor : public URoadLaneAttributeDescriptor
{
	GENERATED_BODY()

public:

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadAttribute)
	FRoadLaneAttributeValueSignal AttributeValueTemplate;

	virtual TConstStructView<FRoadLaneAttributeValue> GetAttributeValueTemplate() const override { return AttributeValueTemplate; }

	virtual void InitializeNewKey(FRoadLaneAttributeKey& Key) const override;

#if WITH_EDITOR
	// Signals are per-lane only: the owning lane defines direction and validity,
	// so the centre lane (ZeroLaneIndex) is not a valid target.
	virtual bool CanBeAddedTo(const URoadSplineComponent* Spline, int SectionIndex, int LaneIndex) const override;

	//~ Descriptor-hosted visualization: the SINGLE source of truth for signal rendering,
	//  HUD and context menu. Called both by the Attribute sub-mode visualizer and by the
	//  thin FMetaTrafficControllerVisualizer shell (all state arrives via params;
	//  the previewed phase comes from UMetaTrafficController::EditorPreviewPhaseIndex).

	/** The lane association line over this key's validity segment IN TRAFFIC DIRECTION
	 *  (FAttributeDrawParams::GetRange(true): key -> next key downstream, lane's downstream
	 *  end fallback; reverse lanes mirrored toward decreasing S), arrowhead at the downstream end;
	 *  drawn for every signal, neutral-colored when unlinked. Under the host's segment proxy;
	 *  then the key handle: the STANDARD grab point (DrawStandardKeyHandle) plus the pole
	 *  marker (base point + stem + state-colored head). Deliberately NO base segment strip -
	 *  the association line already communicates the range. */
	virtual void Draw(const FAttributeDrawParams& Params) const override;

	/** Label next to the selected signal. */
	virtual void DrawHUD(const FAttributeHUDParams& Params) const override;

	/** "Link to <controller>" / "Unlink" / "Set State in Phase" section, actions included
	 *  (own transactions). */
	virtual void GenerateContextMenuSections(FMenuBuilder& InMenuBuilder, const FAttributeKeyRef& Key) const override;

	//~ Menu actions (also callable by host code); each opens its own transaction.
	//  LinkSignalAction additionally backfills/uniquifies the key's SignalId in place.
	static void LinkSignalAction(const FAttributeKeyRef& KeyRef, UMetaTrafficController* Controller);
	static void UnlinkSignalAction(const FAttributeKeyRef& KeyRef, UMetaTrafficController* Controller);
	static void SetSignalStateAction(const FAttributeKeyRef& KeyRef, UMetaTrafficController* Controller, EMetaTrafficSignalState State);
#endif
};
