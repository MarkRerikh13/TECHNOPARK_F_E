/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "MetaRoadMeshBuild/MetaRoadBuildSettings.h"
#include "MetaRoadMeshBuild/ToolPropertySets.h"         // UTriangulateRoadToolProperties + layer property-set classes
#include "MetaRoadMeshBuild/MetaRoadBuildSettingsBase.h"
#include "MetaRoadActor.h"
#include "MetaRoadModule.h"                             // LogMetaRoad, for what the override migration drops
#include "Materials/MaterialInterface.h"                // GetName() on the materials the fold reports
#include "Utils/ObjectUtils.h"                          // MetaRoad::GetArchetypeSubobjectFlags

#include UE_INLINE_GENERATED_CPP_BY_NAME(MetaRoadBuildSettings)

#define LOCTEXT_NAMESPACE "MetaRoadBuildSettings"

UMetaRoadBuildSettingsBase* UMetaRoadBuildSettings::FindPropertySet(const TSubclassOf<UMetaRoadBuildSettingsBase>& PropertySetClass) const
{
	for (const TObjectPtr<UMetaRoadBuildSettingsBase>& Existing : PropertySets)
	{
		if (Existing && Existing->GetClass() == PropertySetClass.Get())
		{
			return Existing;
		}
	}
	return nullptr;
}

UMetaRoadBuildSettingsBase* UMetaRoadBuildSettings::FindOrCreatePropertySet(const TSubclassOf<UMetaRoadBuildSettingsBase>& PropertySetClass)
{
	if (UMetaRoadBuildSettingsBase* Existing = FindPropertySet(PropertySetClass))
	{
		return Existing;
	}

	// A holder under a Blueprint's CDO is an archetype, and so are its sets -- see GetForActor.
	UMetaRoadBuildSettingsBase* NewProps = NewObject<UMetaRoadBuildSettingsBase>(
		this, PropertySetClass, NAME_None, MetaRoad::GetArchetypeSubobjectFlags(this));
	PropertySets.Add(NewProps);
	return NewProps;
}

const TArray<FMetaRoadBuildPropertySetInfo>& UMetaRoadBuildSettings::GetBuildPropertySetInfos()
{
	// Single source of truth (class + Details section + factory key), in pipeline order. PRO gating
	// mirrors FRoadComputeFactoryRegistry::RegisterBuiltinFactories(), which asserts the two agree at startup.
	// Triangulation is first (no factory).
	static const TArray<FMetaRoadBuildPropertySetInfo> Infos = []()
	{
		TArray<FMetaRoadBuildPropertySetInfo> Result;
		Result.Add({ NAME_None,           UTriangulateRoadToolProperties::StaticClass(), LOCTEXT("Sec_Triangulation", "Triangulation"), /*bGroupByCategory*/ true });
		// Grouped: the set went from four rows to fourteen when the two vertex-colour masks landed, which is
		// exactly the threshold the flag exists for (see FMetaRoadBuildPropertySetInfo::bGroupByCategory). Two
		// groups -- "Surface" and "Vertex Color".
		Result.Add({ "RoadSurface",       URoadSurfaceToolProperties::StaticClass(),     LOCTEXT("Sec_DriveSurface", "Drive Surface"), /*bGroupByCategory*/ true });
		Result.Add({ "RoadOverlays",      URoadOverlayToolProperties::StaticClass(),     LOCTEXT("Sec_Overlays", "Overlays") });
		// Grouped for the same reason the surface set is: it now carries a "Vertex Color" group of its own.
		Result.Add({ "RoadDecals",        URoadDecalToolProperties::StaticClass(),       LOCTEXT("Sec_Decals", "Decals"), /*bGroupByCategory*/ true });
		Result.Add({ "RoadSidewalks",     URoadSidewalkToolProperties::StaticClass(),    LOCTEXT("Sec_Sidewalks", "Sidewalks") });
		Result.Add({ "RoadCurbs",         URoadCurbToolProperties::StaticClass(),       LOCTEXT("Sec_Curbs", "Curbs") });
		Result.Add({ "RoadMarks",         URoadMarkToolProperties::StaticClass(),        LOCTEXT("Sec_Marks", "Marks") });
#if METAROAD_PRO
		Result.Add({ "RoadLofting",       ULoftingToolProperties::StaticClass(),         LOCTEXT("Sec_Lofting", "Lofting") });
#endif
		Result.Add({ "RoadSplineMeshes",  URoadAttributesToolProperties::StaticClass(),  LOCTEXT("Sec_SplineMeshes", "Spline Meshes") });
		Result.Add({ "RoadSnapshot",      URoadSnapshotToolProperties::StaticClass(),    LOCTEXT("Sec_Snapshot", "Road Snapshot") });
		return Result;
	}();
	return Infos;
}

void UMetaRoadBuildSettings::EnsureDefaultPropertySets()
{
	for (const FMetaRoadBuildPropertySetInfo& Info : GetBuildPropertySetInfos())
	{
		if (Info.PropsClass)
		{
			FindOrCreatePropertySet(Info.PropsClass);
		}
	}
}

#if WITH_EDITORONLY_DATA
namespace
{
	/**
	 * Fold ONE layer's old per-layer override map into the road-wide one.
	 *
	 * Why this is code and not a PropertyRedirect: a redirect renames a property INSIDE the struct being
	 * deserialised, and the destination here is a DIFFERENT object in PropertySets. There is no redirect at
	 * all, and none is needed -- UHT strips the _DEPRECATED suffix, so the saved tag still matches the
	 * property by its old name and this runs with the level's own values in hand.
	 *
	 * FIRST WRITER WINS, in the schema order surface -> overlays -> sidewalks -> decals. Four maps could
	 * disagree about one zone type and one map cannot, so a disagreement means somebody's setting is about
	 * to change; the loser is LOGGED rather than dropped in silence, because "my sidewalk went grey after
	 * the update" with nothing in the log is the failure this migration is most likely to cause.
	 */
	void FoldLayerOverrides(
		const UObject& Owner,
		const TCHAR* LayerName,
		const TMap<FRoadZoneType, TObjectPtr<UMaterialInterface>>& Old,
		bool bDecalSlot,
		TMap<FRoadZoneType, FRoadZoneMaterialOverride>& Out)
	{
		for (const TPair<FRoadZoneType, TObjectPtr<UMaterialInterface>>& Entry : Old)
		{
			if (!Entry.Value)
			{
				// AN EMPTY ROW USED TO MEAN SOMETHING ON THE DECALS LAYER, and it no longer can. Its KEY
				// SET was the "this zone has a decal" switch (FDecalsOp::HasDecalMaterial), so a keyed row
				// with no material turned decal geometry on and left the op to pick a fallback material.
				// The new map has no such state -- the decal slot IS the switch -- so that zone stops
				// building decals, which is a visible change and therefore a warning rather than a skip.
				if (bDecalSlot)
				{
					UE_LOG(LogMetaRoad, Warning,
						TEXT("%s: Road Zone Type '%s' was listed under Decals > Override Materials with no ")
						TEXT("material, which used to force a decal with the op's fallback material. It will ")
						TEXT("no longer build one -- give it a Decal Material under Triangulation > Override ")
						TEXT("Materials to keep it."),
						*Owner.GetPathName(), *Entry.Key.GetName().ToString());
				}
				continue;
			}

			FRoadZoneMaterialOverride& Slot = Out.FindOrAdd(Entry.Key);
			TObjectPtr<UMaterialInterface>& Target = bDecalSlot ? Slot.DecalMaterial : Slot.MeshMaterial;
			if (Target == Entry.Value)
			{
				continue;
			}
			if (Target)
			{
				UE_LOG(LogMetaRoad, Warning,
					TEXT("%s: Road Zone Type '%s' was overridden to '%s' by the %s layer and to '%s' earlier. ")
					TEXT("Override Materials is one road-wide map now, so the first one stands; set it under ")
					TEXT("Triangulation > Override Materials if the other was the one you wanted."),
					*Owner.GetPathName(), *Entry.Key.GetName().ToString(),
					*Entry.Value->GetName(), LayerName, *Target->GetName());
				continue;
			}
			Target = Entry.Value;
		}
	}
}
#endif // WITH_EDITORONLY_DATA

void UMetaRoadBuildSettings::PostLoad()
{
	Super::PostLoad();

	// A holder saved under a Blueprint's CDO before it was created public: give it and its own sets the flags
	// back, or a level holding an instance of that Blueprint cannot be saved (see GetForActor). Self FIRST --
	// the sets are judged by their outer, and so is any set the migration below creates. The sets are handled
	// after it, so a migrated one is covered too.
	MetaRoad::ApplyArchetypeSubobjectFlags(this);

#if WITH_EDITORONLY_DATA
	// Migrate the old dedicated triangulation field into the unified PropertySets array.
	if (TriangulateProperties_DEPRECATED)
	{
		if (!FindPropertySet(UTriangulateRoadToolProperties::StaticClass()))
		{
			PropertySets.Add(TriangulateProperties_DEPRECATED);
		}
		TriangulateProperties_DEPRECATED = nullptr;
	}

	//~ Fold the four per-layer Override Materials maps into the road-wide one. Deliberately does NOT create
	//~ the triangulation set when there is nothing to move: a road saved after the change, or one that never
	//~ overrode a material, must come out of PostLoad exactly as it went in.
	{
		URoadSurfaceToolProperties*  Surface  = Find<URoadSurfaceToolProperties>();
		URoadOverlayToolProperties*  Overlay  = Find<URoadOverlayToolProperties>();
		URoadSidewalkToolProperties* Sidewalk = Find<URoadSidewalkToolProperties>();
		URoadDecalToolProperties*    Decal    = Find<URoadDecalToolProperties>();

		const bool bAnything =
			(Surface  && Surface->OverrideMaterials_DEPRECATED.Num()  > 0) ||
			(Overlay  && Overlay->OverrideMaterials_DEPRECATED.Num()  > 0) ||
			(Sidewalk && Sidewalk->OverrideMaterials_DEPRECATED.Num() > 0) ||
			(Decal    && Decal->OverrideMaterials_DEPRECATED.Num()    > 0);

		if (bAnything)
		{
			auto* Tri = Cast<UTriangulateRoadToolProperties>(
				FindOrCreatePropertySet(UTriangulateRoadToolProperties::StaticClass()));

			// Order IS the tie-break rule -- see FoldLayerOverrides. The three mesh layers first, in the
			// order the Details panel lists them, then the decal slot, which cannot collide with any of them.
			if (Tri && Surface)
			{
				FoldLayerOverrides(*this, TEXT("Drive Surface"), Surface->OverrideMaterials_DEPRECATED,
					/*bDecalSlot=*/false, Tri->OverrideMaterials);
				Surface->OverrideMaterials_DEPRECATED.Empty();
			}
			if (Tri && Overlay)
			{
				FoldLayerOverrides(*this, TEXT("Overlays"), Overlay->OverrideMaterials_DEPRECATED,
					/*bDecalSlot=*/false, Tri->OverrideMaterials);
				Overlay->OverrideMaterials_DEPRECATED.Empty();
			}
			if (Tri && Sidewalk)
			{
				FoldLayerOverrides(*this, TEXT("Sidewalks"), Sidewalk->OverrideMaterials_DEPRECATED,
					/*bDecalSlot=*/false, Tri->OverrideMaterials);
				Sidewalk->OverrideMaterials_DEPRECATED.Empty();
			}
			if (Tri && Decal)
			{
				FoldLayerOverrides(*this, TEXT("Decals"), Decal->OverrideMaterials_DEPRECATED,
					/*bDecalSlot=*/true, Tri->OverrideMaterials);
				Decal->OverrideMaterials_DEPRECATED.Empty();
			}
		}
	}
#endif

	// Only the sets this holder OWNS -- publishing someone else's object would legalise exactly the
	// cross-package reference the save check exists to catch.
	for (UMetaRoadBuildSettingsBase* Set : PropertySets)
	{
		if (Set && Set->GetOuter() == this)
		{
			MetaRoad::ApplyArchetypeSubobjectFlags(Set);
		}
	}
}

UMetaRoadBuildSettings* UMetaRoadBuildSettings::GetForActor(AMetaRoad* Road, bool bCreateIfMissing)
{
	if (!Road)
	{
		return nullptr;
	}

	UMetaRoadBuildSettings* Settings = Cast<UMetaRoadBuildSettings>(Road->BuildSettings);
	if (!Settings && bCreateIfMissing)
	{
		// Road may be a Blueprint's CDO: the actor Details (FMetaRoadActorDetails) ask for the holder on Class
		// Defaults too. Every placed instance then gets a copy of it under the SAME name, whose archetype this
		// becomes -- so it has to be a public archetype, or the level holding the instance cannot be saved
		// (MetaRoad::GetArchetypeSubobjectFlags).
		Settings = NewObject<UMetaRoadBuildSettings>(
			Road, UMetaRoadBuildSettings::StaticClass(), NAME_None, MetaRoad::GetArchetypeSubobjectFlags(Road));
		Road->BuildSettings = Settings;
		// Intentionally not marking the package dirty here: merely previewing/selecting a road should not
		// flag the level for save. Editing a setting in the Details panel dirties it via PostEditChange.
	}
	return Settings;
}

#undef LOCTEXT_NAMESPACE
