/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "ToolPropertySets.h"
#include "Engine/CollisionProfile.h"
#include "MetaRoadSettings.h"
#include "MetaRoadMeshBuild/Refine/RoadDensityParams.h" // FRoadDensityParams::MaxGradingSlope

#if WITH_EDITOR
void UTriangulateRoadToolProperties::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	// The floor, and the ONE place it is now applied. See the header for why this is a constraint rather than
	// a build-time warning.
	//
	// It only ever RAISES: a user who set a generous transition keeps it when the sizes later move closer
	// together. Narrowing it back would silently discard a number they chose.
	if (bEdgeDensity)
	{
		const double Drop = TriangleSize - EdgeTriangleSize;
		if (Drop > 0.0)
		{
			const double Floor = Drop / MetaRoad::FRoadDensityParams::MaxGradingSlope;
			EdgeSizeBlendDistance = FMath::Max(EdgeSizeBlendDistance, Floor);
		}
	}

	// LAST, not first: the base broadcasts "something changed" and that kicks off the rebuild, so the value has
	// to be final before it goes out. Broadcasting first would rebuild with the number the user typed and then
	// leave the panel showing the corrected one -- exactly the mismatch this replaced.
	Super::PostEditChangeProperty(PropertyChangedEvent);
}
#endif

FRoadSurfaceNoiseField UTriangulateRoadToolProperties::GetEffectiveSurfaceNoiseField() const
{
	// NOT gated on bSurfaceNoise: this answers "which field WOULD this road use", which is what the
	// connected-neighbour check needs to compare. Whether the road uses it at all is the caller's question,
	// and folding the two here would make a road with the pass switched off compare as "no field" and match
	// every neighbour.
	if (bOverrideSurfaceNoiseField)
	{
		return SurfaceNoiseField;
	}
	return GetDefault<UMetaRoadSettings>()->SurfaceNoise;
}

URoadSurfaceToolProperties::URoadSurfaceToolProperties(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	BodyInstance.SetCollisionProfileName(UCollisionProfile::BlockAllDynamic_ProfileName);

	// The two masks share one struct, whose own defaults are the RUT mask's -- so the patch mask's three
	// differences are applied here, from the single place that authors them. FRoadSurfaceLayerParams does the
	// same, which is what keeps the bundle's defaults equal to this CDO's as its header requires.
	Patch = FRoadVertexMaskChannel::PatchDefaults();
}

#if WITH_EDITOR
void URoadSurfaceToolProperties::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	// Each mask writes ONE component, and the writer applies them in order -- so sharing a component would let
	// the patch mask silently overwrite the rut mask there. Four components against two claimants, so a free one
	// always exists and the wrong state is simply made unrepresentable.
	//
	// The PATCH mask is the one that moves, deliberately: the rut mask is on by default and is what an existing
	// road already uses, so the newcomer yields.
	if (Rut.bCompute && Patch.bCompute && Patch.Component == Rut.Component)
	{
		for (uint8 i = 0; i < 4; ++i)
		{
			const ERoadVertexColorComponent Candidate = static_cast<ERoadVertexColorComponent>(i);
			if (Candidate != Rut.Component)
			{
				Patch.Component = Candidate;
				break;
			}
		}
	}

	// LAST, for the reason spelled out on UTriangulateRoadToolProperties::PostEditChangeProperty above: the base
	// broadcasts "something changed" and that kicks off the rebuild, so the value has to be final before it goes
	// out. Arbitrating after Super would rebuild with the component the user picked and leave the panel showing
	// the corrected one.
	Super::PostEditChangeProperty(PropertyChangedEvent);
}
#endif

URoadOverlayToolProperties::URoadOverlayToolProperties(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	// Paint on a road is not something anything collides with -- same answer as the decal layer next door.
	BodyInstance.SetCollisionProfileName(UCollisionProfile::NoCollision_ProfileName);
}

URoadDecalToolProperties::URoadDecalToolProperties(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	BodyInstance.SetCollisionProfileName(UCollisionProfile::NoCollision_ProfileName);
}


URoadSidewalkToolProperties::URoadSidewalkToolProperties(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	BodyInstance.SetCollisionProfileName(UCollisionProfile::BlockAllDynamic_ProfileName);
}

URoadCurbToolProperties::URoadCurbToolProperties(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	BodyInstance.SetCollisionProfileName(UCollisionProfile::BlockAllDynamic_ProfileName);

}

URoadMarkToolProperties::URoadMarkToolProperties(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	BodyInstance.SetCollisionProfileName(UCollisionProfile::NoCollision_ProfileName);
}

ULoftingToolProperties::ULoftingToolProperties(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	BodyInstance.SetCollisionProfileName(UCollisionProfile::BlockAllDynamic_ProfileName);
}

TMap<FName, TObjectPtr<UMaterialInterface>> MetaRoad::MakeZoneMaterialsMap(
	const TMap<FRoadZoneType, FRoadZoneMaterialOverride>& OverrideMaterials,
	bool bUseDecal)
{
	auto& ZoneTypes = GetDefault<UMetaRoadSettings>()->RoadZoneTypes;
	TMap<FName, TObjectPtr<UMaterialInterface>> Ret;
	for (auto& ZoneType : ZoneTypes)
	{
		// PER SLOT, not per entry. An entry that overrides only one of the two slots leaves the other one to
		// Project Settings -- which is what makes it safe for the surface and the decal over it to read the
		// same map: filling in a mesh material says nothing about whether that zone has a decal.
		const FRoadZoneMaterialOverride* Override = OverrideMaterials.Find(ZoneType.Key);
		if (TObjectPtr<UMaterialInterface> Slot = Override ? (bUseDecal ? Override->DecalMaterial : Override->MeshMaterial) : nullptr)
		{
			Ret.Add(ZoneType.Key, Slot);
			continue;
		}

#if WITH_EDITORONLY_DATA
		Ret.Add(ZoneType.Key, bUseDecal ? ZoneType.Value.DecalMaterial : ZoneType.Value.MeshMaterial);
#else
		// Zone-type DEFAULT materials are editor data (shipping one would force-load an asset per
		// zone type); a runtime build paints through FRoadZone overrides, so the slot stays null
		// and the ops' own fallbacks apply.
		Ret.Add(ZoneType.Key, nullptr);
#endif
	}
	return Ret;
}

