/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "RoadProjectorLibrary.h"

#include "MetaRoadActor.h"

#include "Engine/Engine.h"
#include "Engine/World.h"
#include "EngineUtils.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(RoadProjectorLibrary)

UMetaRoadProjector* UMetaRoadProjector::MakeRoadProjector(const TArray<AMetaRoad*>& Roads)
{
	UMetaRoadProjector* Handle = NewObject<UMetaRoadProjector>();
	for (const AMetaRoad* Road : Roads)
	{
		if (IsValid(Road))
		{
			Handle->Projector.AddRoad(*Road);
		}
	}
	Handle->Projector.Build();
	return Handle;
}

UMetaRoadProjector* UMetaRoadProjector::MakeWorldRoadProjector(const UObject* WorldContextObject)
{
	UMetaRoadProjector* Handle = NewObject<UMetaRoadProjector>();

	UWorld* World = GEngine
		? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull)
		: nullptr;
	if (World)
	{
		for (TActorIterator<AMetaRoad> It(World); It; ++It)
		{
			Handle->Projector.AddRoad(**It);
		}
	}

	Handle->Projector.Build();
	return Handle;
}

FMetaRoadPointInfo UMetaRoadProjector::Project(FVector Location, double MaxDistance) const
{
	return Projector.Project(Location, MaxDistance);
}

void UMetaRoadProjector::SetLaneFromSurface(bool bEnabled)
{
	Projector.SetLaneFromSurface(bEnabled);
}

int32 UMetaRoadProjector::GetNumRoadsWithoutData() const
{
	return Projector.GetNumRoadsWithoutData();
}

int32 UMetaRoadProjector::GetNumSeamSegmentsDropped() const
{
	return Projector.GetNumSeamSegmentsDropped();
}

bool UMetaRoadProjector::IsEmpty() const
{
	return Projector.IsEmpty();
}
