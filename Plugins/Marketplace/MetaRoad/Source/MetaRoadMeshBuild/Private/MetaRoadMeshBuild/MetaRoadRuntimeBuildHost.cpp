/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "MetaRoadMeshBuild/MetaRoadRuntimeBuildHost.h"
#include "MetaRoadMeshBuild/RoadComputePipeline.h"
#include "MetaRoadMeshBuild/RoadLayerMeshResult.h"
#include "MetaRoadMeshBuild/RoadLayerMeshWriters.h"
#include "MetaRoadMeshBuild/MetaRoadBuildSettings.h"
#include "MetaRoadMeshBuild/SplineMeshSegments.h" // MetaRoad::FGeneratedAssetPassScope
#include "MetaRoadActor.h"
#include "MetaRoadModule.h"
#include "Engine/World.h"
#include "Engine/Engine.h" // GEngine->GetWorldFromContextObject (the BP WorldContext resolve)
#include "GameFramework/Actor.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MetaRoadRuntimeBuildHost)

AMetaRoad* UMetaRoadRuntimeBuildHost::SpawnRuntimeRoad(UObject* WorldContextObject, const FTransform& Transform)
{
	UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::LogAndReturnNull) : nullptr;
	if (!World)
	{
		return nullptr;
	}

	AMetaRoad* Road = World->SpawnActor<AMetaRoad>(AMetaRoad::StaticClass(), Transform);
	if (Road)
	{
		// Before anything can build it: the flag is what the commit gate reads, and a road that reaches a
		// build without it silently produces no snapshot.
		Road->MarkAsRuntimeAuthored();
	}
	return Road;
}

bool UMetaRoadRuntimeBuildHost::BuildRoad(AMetaRoad* Road, AActor* TargetActor)
{
	if (!IsValid(Road))
	{
		return false;
	}
	World = Road->GetWorld();
	if (!World.IsValid())
	{
		return false;
	}
	if (!IsValid(TargetActor))
	{
		// The road carries its own mesh by default — a runtime road has no bake output actor to speak of,
		// and keeping the components on the road is what makes destroying it destroy its surface too.
		TargetActor = Road;
	}

	// The build reads the actor's authored settings through the interface default (FillBuildParams ->
	// FillParamsFromBuildSettings). Ensuring the holder here means a road spawned in code with no settings
	// at all builds on the CDO defaults rather than not at all.
	if (UMetaRoadBuildSettings* Settings = UMetaRoadBuildSettings::GetForActor(Road, /*bCreateIfMissing=*/true))
	{
		Settings->EnsureDefaultPropertySets();
	}

	SetSplineActors({ TWeakObjectPtr<AMetaRoad>(Road) });
	InitializePipelines();
	BuildAllSynchronous();

	// ActorToWorld = the ROAD's transform: the ops bake into that local space, so a TargetActor sitting
	// anywhere else still receives geometry positioned relative to the road it was built from.
	const FTransform3d ActorToWorld = (FTransform3d)Road->GetActorTransform();

	// EVERY write succeeded, which is not the same as "something was drawn": a layer switched off writes
	// nothing and reports success, and a road whose only product is its snapshot (MeshOutput None) is the
	// normal case rather than a failure.
	bool bAllWritesOk = true;
	{
		// One pass for the whole actor, exactly as the bake and the FBX host do: every SubGroup pipeline
		// writes into this one TargetActor, so a descriptor's Begin/EndGenerateAsset() fires once.
		MetaRoad::FGeneratedAssetPassScope GeneratePass(TargetActor, /*bIsPreview=*/false);
		for (const TSharedPtr<MetaRoad::FRoadComputePipeline>& Pipeline : GetPipelines())
		{
			if (Pipeline.IsValid())
			{
				bAllWritesOk &= Pipeline->GenerateAssets(TargetActor, ActorToWorld);
			}
		}
	}

	// The snapshot was already offered to the actor by each finished snapshot compute (TryCommitRoadSnapshot,
	// through CanCommitSnapshotForActor below) — nothing to do here but let go of the pipelines.
	ResetPipelines();

	return bAllWritesOk;
}

bool UMetaRoadRuntimeBuildHost::WriteLayerMesh(MetaRoad::FRoadLayerMeshResult&& Result, AActor* TargetActor)
{
	// The hook wins when set: it is the rung of the ladder that sees the raw mesh.
	if (LayerMeshWriter)
	{
		return LayerMeshWriter(MoveTemp(Result), TargetActor);
	}

	switch (MeshOutput)
	{
	case ERoadRuntimeMeshOutput::DynamicMeshComponent:
		return MetaRoad::CreateLayerDynamicMeshComponent(MoveTemp(Result), TargetActor) != nullptr;

	case ERoadRuntimeMeshOutput::TransientStaticMesh:
		return MetaRoad::CreateLayerTransientStaticMesh(MoveTemp(Result), TargetActor) != nullptr;

	case ERoadRuntimeMeshOutput::None:
		// Asked for and therefore not a failure: the data (the snapshot) is the product here.
		return true;
	}
	return false;
}

bool UMetaRoadRuntimeBuildHost::CanCommitSnapshotForActor(AMetaRoad* Actor) const
{
	if (!bRequireRuntimeAuthored || (Actor && Actor->bRuntimeAuthored))
	{
		return true;
	}

	// Said out loud, once per attempt: a refused commit looks exactly like a build that produced no data,
	// and the fix (spawn through SpawnRuntimeRoad / call MarkAsRuntimeAuthored) is not guessable from a
	// road that otherwise built perfectly well.
	UE_LOG(LogMetaRoad, Warning,
		TEXT("MetaRoad runtime build: '%s' was not created at runtime, so its stored snapshot is left alone — "
		     "an editor-authored road cannot be faithfully rebuilt in a game (editor-only features and "
		     "attributes are absent). Spawn roads with SpawnRuntimeRoad, or clear Require Runtime Authored "
		     "if overwriting really is intended."),
		Actor ? *Actor->GetName() : TEXT("<null>"));
	return false;
}
