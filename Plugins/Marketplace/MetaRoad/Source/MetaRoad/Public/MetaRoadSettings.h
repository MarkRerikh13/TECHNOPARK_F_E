/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#include "UObject/Object.h"
#include "Engine/TextureDefines.h"
#include "Engine/DeveloperSettings.h"
#include "Components/RoadSplineComponent.h"
#include "MetaRoadTypes.h"
#include "RoadSurfaceNoise.h"
#include "MetaRoadSettings.generated.h"

UCLASS(config = Plugins, defaultconfig, meta=(DisplayName="Meta Road"))
class METAROAD_API UMetaRoadSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	UMetaRoadSettings(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());


	virtual FName GetContainerName() const override { return TEXT("Project"); }
	virtual FName GetCategoryName() const override { return TEXT("Plugins"); }
	virtual FName GetSectionName() const override { return TEXT("MetaRoad"); }

#if WITH_EDITOR
	virtual FText GetSectionText() const override;
	virtual FText GetSectionDescription() const override;
#endif

	UPROPERTY(EditAnywhere, config, Category = Base)
	TMap<FName, FRoadZoneTypeDetails> RoadZoneTypes;

	// The shape of the surface noise for the WHOLE WORLD -- how far apart the humps are and how grainy they
	// get, but not how tall: the height is per road (Surface Noise Amplitude, in the road's build settings).
	//
	// It is one field for the whole project so that two roads meeting at a junction agree about the ground
	// they share. Give one road a field of its own (Override Surface Noise Field) and it will step against
	// every neighbour it touches.
	//
	// NOTE editing this does NOT rebuild anything. Roads pick it up on their next Update or bake, exactly like
	// the zone-type settings above.
	UPROPERTY(EditAnywhere, config, Category = "Surface Noise")
	FRoadSurfaceNoiseField SurfaceNoise;

#if WITH_EDITORONLY_DATA

	UPROPERTY(EditAnywhere, config, Category = LookAndFeel, AdvancedDisplay, meta = (ClampMin = "2", ClampMax = "100"))
	int NumPointPerSegmaent = 20;

	UPROPERTY(EditAnywhere, config, Category = LookAndFeel, AdvancedDisplay, meta = (ClampMin = "2", ClampMax = "100"))
	int NumPointPerSection = 20;
#endif

protected:
#if WITH_EDITOR
	virtual void PostEditChangeChainProperty(FPropertyChangedChainEvent& PropertyChangedEvent) override;
#endif
};
