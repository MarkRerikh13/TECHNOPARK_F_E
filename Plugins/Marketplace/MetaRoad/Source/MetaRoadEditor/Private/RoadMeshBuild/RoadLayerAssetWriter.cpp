/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Copyright Epic Games, Inc. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

//~ The ASSET-WRITING rung of the output ladder (see RoadLayerMeshResult.h) — the shared editor body behind
//~ the asset-writing hosts' IRoadMeshBuildHost::WriteLayerMesh overrides. The unpacking (compute shutdown,
//~ transforms, group split, material remap) happens ONCE in the build core; this receives one ready piece
//~ and only decides the asset half: name prefix and type from the triangulation settings, the asset via
//~ AssetUtils::CreateMeshObject, slot names, and the collision profile from the layer's property set.

#include "RoadMeshBuild/RoadLayerAssetWriter.h"
#include "MetaRoadMeshBuild/RoadLayerMeshResult.h"
#include "MetaRoadMeshBuild/IRoadMeshBuildHost.h"
#include "MetaRoadMeshBuild/MetaRoadBuildSettings.h"
#include "MetaRoadMeshBuild/ToolPropertySets.h"
#include "Utils/AssetUtils.h"
#include "MetaRoadModule.h"
#include "ModelingObjectsCreationAPI.h"
#include "Engine/CollisionProfile.h" // UCollisionProfile::CustomCollisionProfileName
#include "Engine/StaticMesh.h"

using namespace UE::Geometry;

namespace
{
	// The SOURCE actor's build settings — the road the layer was built from, not the actor it is written to.
	UMetaRoadBuildSettings* ResolveBuildSettings(IRoadMeshBuildHost& Host, const MetaRoad::FRoadLayerMeshResult& Result)
	{
		return Host.GetBuildSettingsForActor(Result.SourceActor.Get());
	}

	// GetDefault, not GetMutableDefault: this is the process-wide CDO, and a writable pointer to it is one
	// stray assignment away from re-defaulting every actor in the project.
	const UTriangulateRoadToolProperties* GetEffectiveTriangulationProperties(IRoadMeshBuildHost& Host, const MetaRoad::FRoadLayerMeshResult& Result)
	{
		if (UMetaRoadBuildSettings* Settings = ResolveBuildSettings(Host, Result))
		{
			if (UTriangulateRoadToolProperties* Props = Settings->Find<UTriangulateRoadToolProperties>())
			{
				return Props;
			}
		}
		return GetDefault<UTriangulateRoadToolProperties>();
	}

	// The layer's property set, resolved by its factory key through the canonical schema — feeds ONLY the
	// collision profile of the created component. Game thread — FindOrCreatePropertySet allocates a UObject.
	UMetaRoadBuildSettingsBase* ResolveLayerPropertySet(IRoadMeshBuildHost& Host, const MetaRoad::FRoadLayerMeshResult& Result)
	{
		if (UMetaRoadBuildSettings* Settings = ResolveBuildSettings(Host, Result))
		{
			for (const FMetaRoadBuildPropertySetInfo& Info : UMetaRoadBuildSettings::GetBuildPropertySetInfos())
			{
				if (!Info.Key.IsNone() && Info.Key == Result.LayerKey)
				{
					return Settings->FindOrCreatePropertySet(Info.PropsClass);
				}
			}
		}
		return nullptr;
	}
}

bool MetaRoad::WriteLayerMeshToActor(IRoadMeshBuildHost& Host, FRoadLayerMeshResult&& Result, AActor* TargetActor)
{
	const UTriangulateRoadToolProperties* TriProps = GetEffectiveTriangulationProperties(Host, Result);
	const bool bStaticMesh = TriProps->OutputMeshType == ECreateRoadObjectType::StaticMesh;
	const FString AssetName = (bStaticMesh ? TEXT("SM_") : TEXT("DM_")) + Result.BaseAssetName + TEXT("_") + FString::FromInt(Result.PieceIndex);

	FCreateMeshObjectParams NewMeshObjectParams;
	NewMeshObjectParams.TargetWorld = TargetActor->GetWorld();
	NewMeshObjectParams.Transform = FTransform(FRotator::ZeroRotator, FVector(Result.PivotOffset));
	NewMeshObjectParams.BaseName = Result.BaseAssetName;
	NewMeshObjectParams.Materials.Reserve(Result.Materials.Num());
	for (const TObjectPtr<UMaterialInterface>& Material : Result.Materials)
	{
		NewMeshObjectParams.Materials.Add(Material.Get());
	}
	NewMeshObjectParams.SetMesh(&Result.Mesh);
	NewMeshObjectParams.bEnableCollision = true;
	NewMeshObjectParams.CollisionMode = ECollisionTraceFlag::CTF_UseComplexAsSimple;
	NewMeshObjectParams.TypeHint = bStaticMesh ? ECreateObjectTypeHint::StaticMesh : ECreateObjectTypeHint::DynamicMeshActor;

	const bool bTransientOutput = Host.WantsTransientMeshOutput();
	FCreateMeshObjectResult Res = AssetUtils::CreateMeshObject(MoveTemp(NewMeshObjectParams), TargetActor->GetRootComponent(), AssetName, bTransientOutput);
	if (!Res.IsOK())
	{
		UE_LOG(LogMetaRoad, Error, TEXT("MetaRoad: can't generate asset \"%s\" for actor \"%s\" code:\"%i\""), *AssetName, *TargetActor->GetActorNameOrLabel(), Res.ResultCode);
		return false;
	}

	// Stamp the generated component so the re-bake cleanup knows this mesh was CREATED by the bake and
	// may be disposed of. Attribute components (URoadLaneAttributeSplineMeshDescriptor, etc.) never get this tag,
	// so their user-referenced meshes are protected. See MetaRoad::GeneratedAssetComponentTagName.
	if (Res.NewComponent)
	{
		Res.NewComponent->ComponentTags.AddUnique(FName(MetaRoad::GeneratedAssetComponentTagName));
	}

	if (UStaticMesh* StaticMesh = Cast<UStaticMesh>(Res.NewAsset))
	{
		auto& StaticMaterials = StaticMesh->GetStaticMaterials();
		check(StaticMaterials.Num() == Result.MaterialSlotNames.Num());
		for (int j = 0; j < StaticMaterials.Num(); ++j)
		{
			StaticMaterials[j].MaterialSlotName = Result.MaterialSlotNames[j];
		}

		if (Res.NewComponent)
		{
			if (auto* PhysInterface = Cast<IInteractiveToolPropertyPhysInterface>(ResolveLayerPropertySet(Host, Result)))
			{
				auto& BodyInstance = PhysInterface->GetBodyInstance();
				if (BodyInstance.GetCollisionProfileName() == UCollisionProfile::CustomCollisionProfileName)
				{
					Res.NewComponent->SetCollisionEnabled(BodyInstance.GetCollisionEnabled());
					Res.NewComponent->SetCollisionObjectType(BodyInstance.GetObjectType());
					Res.NewComponent->SetCollisionResponseToChannels(BodyInstance.GetResponseToChannels());
				}
				else
				{
					Res.NewComponent->SetCollisionProfileName(BodyInstance.GetCollisionProfileName());
				}
			}
		}
	}

	return true;
}
