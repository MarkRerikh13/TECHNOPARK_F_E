/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "Attributes/RoadLaneAttributeDescriptor.h"
#include "RoadLaneAttributeSpeed.generated.h"

 /**
 * Used to stores information about road lane speed limits. Can be used for traffic generation purposes.
 */
USTRUCT(BlueprintType, Blueprintable)
struct METAROAD_API FRoadLaneAttributeValueSpeed : public FRoadLaneAttributeValue
{
	GENERATED_USTRUCT_BODY()

	virtual ~FRoadLaneAttributeValueSpeed() {}

	// Maximum allowed speed [meters/second]
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = AttributeKey)
	double MaxSpeed = 15;
};

/**
 * Speed limit along a lane.
 *
 * Each key sets the maximum speed from its position up to the next key (or to the end of the lane) - a
 * stepped value, not a smooth ramp. MaxSpeed is in METRES PER SECOND, not km/h.
 *
 * This is metadata only: it never changes the generated mesh. It is meant to be read by traffic simulation,
 * AI vehicles and HD-map exporters. Can be placed on any lane.
 */
UCLASS(BlueprintType, DisplayName = "Speed")
class METAROAD_API URoadLaneAttributeSpeedDescriptor : public URoadLaneAttributeDescriptor
{
	GENERATED_BODY()

public:

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadAttribute)
	FRoadLaneAttributeValueSpeed AttributeValueTemplate;

	virtual TConstStructView<FRoadLaneAttributeValue> GetAttributeValueTemplate() const override { return AttributeValueTemplate; }
};


