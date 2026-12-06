/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "UObject/Object.h"
#include "Templates/SubclassOf.h"
#include "MetaRoadBuildSettings.generated.h"

class UTriangulateRoadToolProperties;
class UMetaRoadBuildSettingsBase;
class AMetaRoad;

/**
 * One build property-set "slot" — the single source of truth for which property sets a road's build
 * settings contain, their Details section label, and (for layers) the matching RoadComputeFactories key.
 * Triangulation is the first entry (Key == NAME_None — it drives the base op, not a layer factory).
 */
struct FMetaRoadBuildPropertySetInfo
{
	FName Key;                                              // matches RoadComputeFactories key; NAME_None for Triangulation
	TSubclassOf<UMetaRoadBuildSettingsBase> PropsClass;
	FText SectionName;                                      // Details category label

	/**
	 * Show the set's own UPROPERTY categories as collapsible sub-groups instead of one flat list.
	 *
	 * Off for the layer sets, which hold three or four properties each -- a group header per property is
	 * noise. On for Triangulation, which holds thirty: sampling, density, cross-section, UVs, ground,
	 * smoothing and output all landed in one unscrollable wall, and finding a field meant knowing it existed.
	 */
	bool bGroupByCategory = false;
};

/**
 * UMetaRoadBuildSettings
 *
 * Per-actor road-mesh build settings holder, owned by an AMetaRoad. It lives HERE, in MetaRoadMeshBuild,
 * for one reason and it is a dependency one: the property-set classes it holds are declared in this module,
 * and this module depends on MetaRoad — not the other way round. So AMetaRoad cannot name the type and
 * stores it as a bare TObjectPtr<UObject> (MetaRoadActor.h, "Build Settings"), casting through GetForActor().
 *
 * NOT EDITOR-ONLY, and the distinction is load-bearing. Stage A3 moved the build core — this class with it —
 * from the editor module to Runtime, so the actor's property is unguarded and these settings SERIALIZE INTO A
 * COOKED BUILD. That is what lets a packaged game rebuild a road the way it was authored: the runtime host
 * reads them through GetForActor(Road, bCreateIfMissing = true) before it builds
 * (MetaRoadRuntimeBuildHost.cpp). Guarding anything here with WITH_EDITOR breaks the runtime build path.
 *
 * The instances are owned PER-ACTOR rather than per-host: the pipeline sources them from the scope's target
 * actor, so preview, bake and profile preview all read one authored set instead of three host copies.
 */
UCLASS(EditInlineNew)
class METAROADMESHBUILD_API UMetaRoadBuildSettings : public UObject
{
	GENERATED_BODY()

public:
	/** All build property sets for this road, keyed by class — triangulation params and every layer set,
	 *  stored uniformly (see GetBuildPropertySetInfos() for the canonical schema). */
	UPROPERTY(EditAnywhere, Instanced, Category = "Build Settings")
	TArray<TObjectPtr<UMetaRoadBuildSettingsBase>> PropertySets;

	/** Find an existing property set of the given class (no creation — safe on any thread). */
	UMetaRoadBuildSettingsBase* FindPropertySet(const TSubclassOf<UMetaRoadBuildSettingsBase>& PropertySetClass) const;

	/** Find-or-create a property set of the given class (game thread only — allocates a UObject). */
	UMetaRoadBuildSettingsBase* FindOrCreatePropertySet(const TSubclassOf<UMetaRoadBuildSettingsBase>& PropertySetClass);

	template <typename T> T* Find() const { return Cast<T>(FindPropertySet(T::StaticClass())); }

	/** Create any missing property sets from the canonical schema so all sections are present (e.g. for the
	 *  actor Details, or before a background build reads them — call on the game thread). */
	void EnsureDefaultPropertySets();

	/** Single source of truth for the build property sets: class, Details section label and matching
	 *  RoadComputeFactories key, in pipeline order (triangulation first). PRO gating mirrors
	 *  FRoadComputeFactoryRegistry::RegisterBuiltinFactories(), which asserts at startup both that every key
	 *  here has a factory and that every Rebuild* tag these classes carry is claimed by a layer -- so adding an
	 *  operator and forgetting one half now fails loudly instead of silently never rebuilding. */
	static const TArray<FMetaRoadBuildPropertySetInfo>& GetBuildPropertySetInfos();

	/** Get (and optionally create) the build settings holder owned by the given AMetaRoad actor.
	 *  Returns null when Actor is null or (bCreateIfMissing is false and none exists). */
	static UMetaRoadBuildSettings* GetForActor(AMetaRoad* Actor, bool bCreateIfMissing);

	// UObject
	virtual void PostLoad() override;

private:
#if WITH_EDITORONLY_DATA
	/** Deprecated: triangulation params used to live in a dedicated field; migrated into PropertySets in
	 *  PostLoad() after storage unification. */
	UPROPERTY()
	TObjectPtr<UTriangulateRoadToolProperties> TriangulateProperties_DEPRECATED;
#endif
};
