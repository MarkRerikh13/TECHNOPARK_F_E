/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "MetaRoadTypes.h"
#include "Attributes/RoadLaneAttributeDescriptor.h"
#include "RoadLaneAttributeZone.generated.h"

/**
 * Overrides part of FRoadLane::RoadZone from this key up to the next one (or to the lane end):
 * ZoneType plus the four override pairs (material / decal / priority / UV density; see the caveat
 * on RoadZone below - the decal pair is inert plugin-wide). That list is the whole contract, and it
 * is SMALLER than "the base struct" - see ApplyRoadZoneOverride.
 *
 * Nothing that drives GEOMETRY is overridable, and that is what makes this attribute free of any
 * geometry split: everything it touches is already resolved per triangle, while the mesh pipeline
 * routes a polygon into a layer per polygon. Left alone on purpose:
 *   - the concrete SUBTYPE (FRoadZoneDriving::bInvertUV0, FRoadZoneSidewalk::DefaultHeight) - the
 *     subtype picks which surface op claims the polygon and how far its surface is lifted;
 *   - the base CURB block (CurbProfile, the curb flags, the cap curves) - FCurbsOp sweeps one curb
 *     per polygon, so a per-span profile has no line to be swept along.
 * Changing Driving <-> Sidewalk, or the curb, along a lane still needs a separate FRoadLaneSection.
 *
 * Stepped by design (CanInterpolate() stays false): a surface type cannot be blended.
 */
USTRUCT(BlueprintType, Blueprintable)
struct METAROAD_API FRoadLaneAttributeValueZone : public FRoadLaneAttributeValue
{
	GENERATED_USTRUCT_BODY()

	virtual ~FRoadLaneAttributeValueZone() {}

	/** An UNSET ZoneType (None) keeps the lane's own type and applies only the override pairs.
	 *
	 *  Caveat inherited from FRoadZone itself: bOverrideDecal / OverrideDecal are copied faithfully but have
	 *  NO consumer anywhere in the plugin -- the decal material comes from FRoadZoneTypeDetails::DecalMaterial.
	 *  Nothing to do with this attribute; do not expect those two fields to do anything. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = AttributeKey)
	FRoadZone RoadZone;
};


/**
 * Changes the surface a lane is made of over a stretch of its length - without splitting the road into more
 * lane sections.
 *
 * Each key replaces the lane's Road Zone from its position up to the next key: the Zone Type (and with it the
 * material and colour), and the per-surface overrides for material, priority and texture density. Leave Zone
 * Type empty to keep the lane's own type and change only the overrides. Values are stepped - a surface type
 * does not blend.
 *
 * Typical use: a patch of different asphalt, a painted or paved stretch inside an ordinary lane, or a length
 * that needs its own texture density.
 *
 * The KIND of surface cannot be changed: a driving lane stays driving and a sidewalk stays a sidewalk, keeping
 * its height, curb profile and curb flags. To turn part of a lane into a sidewalk with curbs, add a lane
 * section instead.
 *
 * Visible in the Schematic view (recoloured by Zone Type), in Preview and after Bake. Lanes only - the section
 * centre line has no surface to override.
 */
UCLASS(BlueprintType, Blueprintable, DisplayName = "Road Zone")
class METAROAD_API URoadLaneAttributeZoneDescriptor : public URoadLaneAttributeDescriptor
{
	GENERATED_BODY()

	//~ Must stay non-Abstract: the editor discovers descriptors by reflection
	//  (AssetUtils::GetAllClassesOfSubClass), which skips abstract classes.

public:

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadAttribute)
	FRoadLaneAttributeValueZone AttributeValueTemplate{};

	virtual TConstStructView<FRoadLaneAttributeValue> GetAttributeValueTemplate() const override { return AttributeValueTemplate; }

#if WITH_EDITOR
	/** Real lanes only - the centre line owns no surface polygon (FProceduralPolygon_RoadLane::GetRoadZone
	 *  returns an invalid dummy for MetaRoad::ZeroLaneIndex), so a key there would have nothing to override. */
	virtual bool CanBeAddedTo(const URoadSplineComponent* Spline, int SectionIndex, int LaneIndex) const override;
#endif
};


namespace MetaRoad
{
	/**
	 * Copy ZoneType + the four override pairs of Override onto Dst IN PLACE, keeping Dst's concrete
	 * subtype, all of its subtype-specific fields AND the base curb block. ZoneType is copied only when
	 * Override actually names one. No-op when Dst holds no zone.
	 *
	 * Field-by-field on purpose, and no longer merely as a style choice: the copied set is a SUBSET of
	 * FRoadZone's own fields, so assigning the base slice (FRoadZone& = const FRoadZone&) would now be
	 * actively wrong - it would drag the curb configuration across as well. The impl says why.
	 */
	METAROAD_API void ApplyRoadZoneOverride(TInstancedStruct<FRoadZone>& Dst, const FRoadZone& Override);

	/** One stretch of a lane over which a single resolved FRoadZone is in effect. S values are ABSOLUTE
	 *  arc length along the spline, matching FRoadPosition::SOffset. */
	struct FRoadLaneZoneSpan
	{
		double S0 = 0.0;
		double S1 = 0.0;
		TInstancedStruct<FRoadZone> Zone;
	};

	/**
	 * Build one span per FRoadLaneAttributeValueZone key on the lane: [LaneS0 + Key.SOffset, next key
	 * or LaneS1), each carrying the lane zone already merged with that key's override. Spans are sorted by
	 * S0 and never overlap; S before the first span keeps the lane's own zone.
	 *
	 * Attribute key SOffsets are LANE-RELATIVE (FRoadLane::Trim clips them to [0, End - Start]), hence the
	 * LaneS0 rebase - the same one FProceduralPolygon_RoadLane does for the sidewalk-height attribute.
	 *
	 * Out is emptied first. It stays EMPTY when the lane has no such attribute, when no key falls inside
	 * [LaneS0, LaneS1), or when the lane carries no zone at all - callers can then take their existing
	 * whole-lane path unchanged.
	 */
	METAROAD_API void BuildRoadLaneZoneSpans(const FRoadLane& Lane, double LaneS0, double LaneS1, TArray<FRoadLaneZoneSpan>& Out);

	/**
	 * Just the S positions BuildRoadLaneZoneSpans would produce (ascending, deduplicated) — the boundaries a
	 * mesh builder has to turn into real vertices. Shares the collection pass with the span builder ON
	 * PURPOSE: a boundary vertex sampled at a different S than the span it bounds is a crack.
	 */
	METAROAD_API void GetRoadLaneZoneBoundaryOffsets(const FRoadLane& Lane, double LaneS0, double LaneS1, TArray<double>& Out);

	/** Index of the span containing SOffset, or INDEX_NONE. Spans must come from BuildRoadLaneZoneSpans. */
	METAROAD_API int32 FindRoadLaneZoneSpan(const TArray<FRoadLaneZoneSpan>& Spans, double SOffset);
}
