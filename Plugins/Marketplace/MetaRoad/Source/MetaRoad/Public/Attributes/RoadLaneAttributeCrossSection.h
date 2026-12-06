/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "Attributes/RoadLaneAttributeDescriptor.h"
#include "RoadEdgeProfile.h" // FRoadEdgeProfileParams
#include "MetaRoadTypes.h"                 // MetaRoad::ZeroLaneIndex
#include "RoadLaneAttributeCrossSection.generated.h"

/**
 * FRoadLaneAttributeCrossSectionValue
 */
USTRUCT(BlueprintType, Blueprintable)
struct METAROAD_API FRoadLaneAttributeCrossSectionValue : public FRoadLaneAttributeValue
{
	GENERATED_USTRUCT_BODY()

	virtual ~FRoadLaneAttributeCrossSectionValue() {}

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = CrossSection, meta = (ShowOnlyInnerProperties))
	FRoadEdgeProfileParams Profile;

	virtual bool CanInterpolate() const override { return true; }
	virtual bool Interpolate(const UScriptStruct* ValueType, const FRoadLaneAttributeValue* Other, float Alpha, FRoadLaneAttributeValue* Out) const override;
};

namespace MetaRoad
{
	/**
	 * The "no profile here" value, handed to FRoadLaneAttribute::Evaluate as its fallback -- which is what an
	 * attribute that EXISTS but holds no keys resolves to.
	 *
	 * Depth is zeroed EXPLICITLY instead of being left to the struct's own default. The sentinel's meaning must
	 * not ride on FRoadEdgeProfileParams::Depth, which is an authoring convenience and free to change: while the
	 * two were tied, raising that default from 0 silently carved a full-depth gutter into every road carrying an
	 * empty Cross Section attribute, and set bAnyActiveProfile so the whole pass ran where it used to bail.
	 */
	inline FRoadLaneAttributeCrossSectionValue MakeEdgeProfileOff()
	{
		FRoadLaneAttributeCrossSectionValue Off;
		Off.Profile.Depth = 0.0;
		return Off;
	}
}

/**
 * Lowers the edges of the driving surface, varying along the road.
 *
 * The road surface is otherwise flat across its width. This attribute sinks it towards the edge of the
 * driveable area - a gutter, so water runs off instead of standing on the lane:
 *   Depth         - how far the surface is lowered right AT the edge [cm]. 0 = flat, no profile.
 *   Falloff Width - how far the drop reaches inward from the edge [cm]; beyond it the surface stays flat.
 *   Exponent      - the shape: 1 = a straight wedge, 2 = gentle inboard and steep at the edge, 0.5 = the reverse.
 * Values blend SMOOTHLY between keys, so the gutter deepens and fades gradually rather than in steps.
 *
 * It applies to the WHOLE driveable area of the actor, not to one lane: the edges it finds are the edges of
 * the merged asphalt, so a lane boundary in the middle of a junction is not an edge and is left flat. Where
 * several roads meet, each contributes its own settings near its own edge and they blend in between. A road
 * end connected to a spline in another AMetaRoad takes that road's settings, so the two meshes join smoothly.
 *
 * Section CENTRE LINE only: the profile describes the whole cross-section, not a single lane.
 *
 * NOTE it needs interior vertices to bend: set Triangulation > Surface Density Mode to something other than
 * None, and keep Target Edge Length well below Falloff Width (e.g. 50 against 150). Otherwise a lane has only
 * its two edges and the profile comes out as one straight wedge whatever the Exponent.
 */
UCLASS(BlueprintType, DisplayName = "Cross Section")
class METAROAD_API URoadLaneAttributeCrossSectionDescriptor : public URoadLaneAttributeDescriptor
{
	GENERATED_BODY()

public:

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadAttribute)
	FRoadLaneAttributeCrossSectionValue AttributeValueTemplate;

	virtual TConstStructView<FRoadLaneAttributeValue> GetAttributeValueTemplate() const override { return AttributeValueTemplate; }

#if WITH_EDITOR
	virtual bool CanBeAddedTo(const URoadSplineComponent* Spline, int SectionIndex, int LaneIndex) const override
	{
		// Centre-line-only: the profile shapes the whole cross-section of the road, not one lane. Putting it
		// per lane would let two lanes disagree about the same shared vertex.
		return Super::CanBeAddedTo(Spline, SectionIndex, LaneIndex) && (LaneIndex == MetaRoad::ZeroLaneIndex);
	}
#endif
};
