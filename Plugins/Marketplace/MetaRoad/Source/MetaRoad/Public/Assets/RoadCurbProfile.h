/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "Curves/CurveFloat.h"
#include "RoadCurbProfile.generated.h"

class UMaterialInterface;

/**
 * Contains curb profile for the "Build Mesh Tool". Referenced by FRoadZone::CurbProfile -- any surface zone,
 * not just a sidewalk. FCurbsOp anchors the curve's HIGHEST point at the host surface and hangs the rest of the
 * profile downward from there, so the same asset reads as a kerb on a sidewalk (top at kerb level, face down to
 * the carriageway) and as a slab edge on a driving lane (top flush with the lane).
 */
UCLASS(BlueprintType, MinimalAPI)
class URoadCurbProfile : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = CurblProfile)
	FRuntimeFloatCurve CurbCurve;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = CurblProfile)
	float Width = 15;
	
	UPROPERTY(EditAnywhere, NonTransactional, Category = CurblProfile)
	TObjectPtr<UMaterialInterface> DefaultMaterial;
};
