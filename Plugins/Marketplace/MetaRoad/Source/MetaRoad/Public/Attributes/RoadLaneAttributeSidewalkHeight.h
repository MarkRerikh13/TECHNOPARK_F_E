/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "Attributes/RoadLaneAttributePolygonCustomization.h"
#include "RoadLaneAttributeSidewalkHeight.generated.h"



/**
 * Used to set the height of the sidewalk. 
 * This attribute doesn't change the topology of the generated mesh (does not create new triangles and vertices), 
 * but only changes the height of the generated vertices. This means that it doesn't make sense to place keys too closely on a road lane.
 */
USTRUCT(BlueprintType, Blueprintable)
struct METAROAD_API FRoadLaneAttributeSidewalkHeightValue : public FRoadLaneAttributeValue
{
	GENERATED_USTRUCT_BODY()

	virtual ~FRoadLaneAttributeSidewalkHeightValue() {}

	FRoadLaneAttributeSidewalkHeightValue() = default;
	FRoadLaneAttributeSidewalkHeightValue(double Height)
		: Height(Height)
	{
	}

	UPROPERTY(EditAnywhere, Category = AttributeKey, meta = (UIMin = -100, ClampMin = -100, UIMax = 100, ClampMax = 100))
	double Height = 15;

	virtual bool Interpolate(const UScriptStruct* ValueType, const FRoadLaneAttributeValue* Other, float Alpha, FRoadLaneAttributeValue* Out) const override;
	virtual bool CanInterpolate() const { return true; }
};


/**
 * Raises or lowers a sidewalk along its length - for ramps, sloped curb approaches or a pavement that steps
 * down towards a driveway.
 *
 * Each key sets the sidewalk height at its position, and the height is blended SMOOTHLY between keys, so two
 * keys are enough to describe a ramp.
 *
 * It only moves the vertices the road mesh already has; it never adds new ones. Keys placed very close
 * together therefore have nothing to bend between and will look like a hard step - space them out, or add a
 * Curb Cut instead, which does carve its own geometry.
 *
 * Sidewalk lanes only (Road Zone = Sidewalk). It can also go on the centre line of a closed spline whose
 * island fill is a sidewalk, where it drives the height of that island.
 */
UCLASS(BlueprintType, Blueprintable, DisplayName = "Sidewalk Height")
class METAROAD_API URoadLaneAttributeSidewalkHeightDescriptor : public URoadLaneAttributeDescriptor
{
	GENERATED_BODY()

public:

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadAttribute)
	FRoadLaneAttributeSidewalkHeightValue AttributeValueTemplate{};

	virtual TConstStructView<FRoadLaneAttributeValue> GetAttributeValueTemplate() const override { return AttributeValueTemplate; }
#if WITH_EDITOR
	virtual bool CanBeAddedTo(const URoadSplineComponent* Spline, int SectionIndex, int LaneIndex) const override;
#endif

};

