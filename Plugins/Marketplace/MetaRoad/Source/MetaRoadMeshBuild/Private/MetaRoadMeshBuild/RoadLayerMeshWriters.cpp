/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "MetaRoadMeshBuild/RoadLayerMeshWriters.h"
#include "MetaRoadMeshBuild/RoadLayerMeshResult.h"
#include "MetaRoadTypes.h" // MetaRoad::GeneratedAssetComponentTagName
#include "MetaRoadModule.h"
#include "Utils/ObjectUtils.h" // MetaRoad::GenerateValidComponentName
#include "Components/DynamicMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "PhysicsEngine/BodySetup.h"
#include "GameFramework/Actor.h"
#include "UObject/Package.h" // GetTransientPackage() must be a COMPLETE UPackage for the NewObject overload
#include "DynamicMeshToMeshDescription.h"
#include "StaticMeshAttributes.h"
#include "MeshDescription.h"

using namespace UE::Geometry;

namespace
{
	/** The shared component plumbing of both writers: name, mobility, attach at the piece's pivot, the
	 *  cleanup tag. Deliberately does NOT register — the caller fills the component in first and calls
	 *  FinishLayerComponent, because configuring a REGISTERED primitive rebuilds its render state for
	 *  nothing and is the shape that trips warnings on a Static parent. */
	template <typename ComponentType>
	ComponentType* CreateLayerComponent(const MetaRoad::FRoadLayerMeshResult& Result, AActor* TargetActor, const TCHAR* NamePrefix)
	{
		const FString NameBase = FString::Printf(TEXT("%s%s_%d"), NamePrefix, *Result.BaseAssetName, Result.PieceIndex);
		auto* Component = NewObject<ComponentType>(TargetActor, *MetaRoad::GenerateValidComponentName(NameBase, TargetActor), RF_Transactional);
		// MOBILITY FROM THE PARENT, not a constant: a STATIC child under a MOVABLE root is illegal and the
		// attach is refused — and a road spawned at runtime has a Movable root, which is exactly this
		// writer's case. Matching also keeps a Static level road's layers Static, where that is free.
		if (const USceneComponent* Root = TargetActor->GetRootComponent())
		{
			Component->SetMobility(Root->Mobility);
		}
		Component->SetupAttachment(TargetActor->GetRootComponent());
		Component->SetRelativeLocation(FVector(Result.PivotOffset));
		// The cleanup tag: this mesh was CREATED by the build and may be disposed of on regeneration —
		// the same contract as the bake's asset components.
		Component->ComponentTags.AddUnique(FName(MetaRoad::GeneratedAssetComponentTagName));
		return Component;
	}

	/** Put a filled-in layer component into the world. */
	void FinishLayerComponent(USceneComponent* Component, AActor* TargetActor)
	{
		TargetActor->AddInstanceComponent(Component);
		Component->RegisterComponent();
	}

	bool ValidateWriterInput(const MetaRoad::FRoadLayerMeshResult& Result, const AActor* TargetActor, const TCHAR* WriterName)
	{
		if (!IsValid(TargetActor))
		{
			UE_LOG(LogMetaRoad, Warning, TEXT("%s: TargetActor is null — dropping layer \"%s\"."), WriterName, *Result.BaseAssetName);
			return false;
		}
		if (Result.Mesh.TriangleCount() == 0)
		{
			// Not an error: the core only forwards non-empty results, so this is a guard for direct callers.
			return false;
		}
		return true;
	}
}

UDynamicMeshComponent* MetaRoad::CreateLayerDynamicMeshComponent(FRoadLayerMeshResult&& Result, AActor* TargetActor)
{
	if (!ValidateWriterInput(Result, TargetActor, TEXT("CreateLayerDynamicMeshComponent")))
	{
		return nullptr;
	}

	UDynamicMeshComponent* Component = CreateLayerComponent<UDynamicMeshComponent>(Result, TargetActor, TEXT("DM_"));
	Component->SetTangentsType(EDynamicMeshComponentTangentsMode::AutoCalculated);
	Component->SetMesh(MoveTemp(Result.Mesh));

	for (int32 i = 0; i < Result.Materials.Num(); ++i)
	{
		Component->SetMaterial(i, Result.Materials[i]);
	}

	// Collision straight from the mesh — the reason this writer is the runtime default. bUpdateNow is false
	// because the component is not registered yet; registration below builds the physics state once.
	Component->SetComplexAsSimpleCollisionEnabled(true, /*bUpdateNow=*/false);
	Component->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);

	FinishLayerComponent(Component, TargetActor);
	return Component;
}

UStaticMeshComponent* MetaRoad::CreateLayerTransientStaticMesh(FRoadLayerMeshResult&& Result, AActor* TargetActor)
{
	if (!ValidateWriterInput(Result, TargetActor, TEXT("CreateLayerTransientStaticMesh")))
	{
		return nullptr;
	}

	// The TRANSIENT static mesh: lives in GetTransientPackage() — no disk asset, no asset registry, gone
	// with the process. The right storage for a runtime-generated road: what must persist is the snapshot
	// on the AMetaRoad, and the mesh is rebuilt the same way it was built.
	UStaticMesh* StaticMesh = NewObject<UStaticMesh>(GetTransientPackage(), UStaticMesh::StaticClass(), NAME_None, RF_Transient);
	for (int32 i = 0; i < Result.Materials.Num(); ++i)
	{
		FStaticMaterial& Slot = StaticMesh->GetStaticMaterials().Emplace_GetRef(Result.Materials[i]);
		Slot.MaterialSlotName = Result.MaterialSlotNames.IsValidIndex(i) ? Result.MaterialSlotNames[i] : NAME_None;
		Slot.UVChannelData = FMeshUVChannelInfo(1.f); // silence the "no UV densities" ensure on runtime builds
	}

	FMeshDescription MeshDescription;
	FStaticMeshAttributes Attributes(MeshDescription);
	Attributes.Register();
	FDynamicMeshToMeshDescription Converter;
	Converter.Convert(&Result.Mesh, MeshDescription, /*bCopyTangents=*/true);

	UStaticMesh::FBuildMeshDescriptionsParams BuildParams;
	BuildParams.bFastBuild = true;            // the only build mode legal outside the editor
	BuildParams.bAllowCpuAccess = true;       // lets physics runtime-cook the complex collision below
	BuildParams.bBuildSimpleCollision = false;
	BuildParams.bMarkPackageDirty = false;
	if (!StaticMesh->BuildFromMeshDescriptions({ &MeshDescription }, BuildParams))
	{
		UE_LOG(LogMetaRoad, Error, TEXT("CreateLayerTransientStaticMesh: BuildFromMeshDescriptions failed for layer \"%s\"."), *Result.BaseAssetName);
		return nullptr;
	}
	if (UBodySetup* BodySetup = StaticMesh->GetBodySetup())
	{
		BodySetup->CollisionTraceFlag = ECollisionTraceFlag::CTF_UseComplexAsSimple;
	}

	UStaticMeshComponent* Component = CreateLayerComponent<UStaticMeshComponent>(Result, TargetActor, TEXT("SM_"));
	Component->SetStaticMesh(StaticMesh);
	FinishLayerComponent(Component, TargetActor);
	return Component;
}
