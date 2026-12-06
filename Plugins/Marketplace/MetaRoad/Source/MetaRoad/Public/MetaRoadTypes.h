/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "Curves/RichCurve.h"
#include "Curves/CurveFloat.h"
#include "Components/SplineComponent.h"
#include "StructUtils/InstancedStruct.h"
#include "Animation/AttributeCurve.h"
#include "Attributes/RoadLaneAttribute.h"
#include "ZoneGraphTypes.h"
#include "Attributes/RoadLaneAttributeDescriptor.h"
#include "MetaRoadTypes.generated.h"


namespace MetaRoad
{
	/** Zero index of RoadLane */
	constexpr int ZeroLaneIndex = 0;

	constexpr double DefaultRoadLaneWidth = 375.0;

	/** The neutral FRoadLane::TrafficPriority, and the answer a polygon that is not a lane gives when asked.
	 *  Named rather than spelled twice: the two have to agree, or a plain fill would outrank or be outranked by
	 *  an un-authored lane for no reason anybody chose. */
	constexpr double DefaultTrafficPriority = 0.5;
	
	/** Trims Curve to [Time0, Time1]; if bFitBorders, inserts keys at the boundary times preserving values. */
	METAROAD_API void TrimCurveInRang(FRichCurve& Curve, double Time0, double Time1, bool bFitBorders);
	/** Returns a quaternion that represents the opposite lateral direction (negates the R-axis rotation). */
	METAROAD_API FQuat InvertRotation(const FQuat& Quat);

	FORCEINLINE int LaneIndex2SeqIndex(int LeftNum, int LaneIndex)
	{
		check(LaneIndex != MetaRoad::ZeroLaneIndex);
		return LaneIndex + LeftNum + (LaneIndex > 0 ? -1 : 0);
	}

	FORCEINLINE int SeqIndex2LaneIndex(int LeftNum, int SeqIndex)
	{
		check(SeqIndex >= MetaRoad::ZeroLaneIndex);
		return SeqIndex - LeftNum + (SeqIndex >= LeftNum ? +1 : 0);
	}

	/** ComponentTag stamped only on components whose UStaticMesh was CREATED by the bake (road surface
	 *  / decals / sidewalks / curbs / marks / lofting). The re-bake cleanup disposes of the mesh asset
	 *  ONLY for components carrying this tag, so user meshes merely REFERENCED via lane attributes
	 *  (URoadLaneAttributeSplineMeshDescriptor::StaticMesh, component templates) are never trashed or
	 *  deleted — and the Generate attributes refuse it as a user component tag. */
	inline const TCHAR* GeneratedAssetComponentTagName = TEXT("MetaRoadGeneratedAsset");
};

class AMetaRoad;
class URoadSplineComponent;
class URoadConnection;
class ULaneConnection;
class UMaterialInterface;
class FPrimitiveSceneProxy;
class UMarkSplineComponent;
class USidewalkSplineComponent;
struct FAssetOpenArgs; // editor type, referenced by delegate signature only
class UCrosswalkComponent;
struct FRoadLayout;

/**
 * One road-invalidation event: the state of an AMetaRoad (or of one of its components) changed and
 * everything generated from it — first of all the live preview mesh — must be rebuilt.
 *
 * The channel is scoped to the ACTOR, not to the component, because that is the unit the mesh
 * pipeline works with (one FRoadComputePipeline per (AMetaRoad, SubGroup) pair). Source is kept so
 * consumers that genuinely care about the originator — the magnetic splines' auto-follow — can still
 * filter, without every other consumer having to resolve an owner.
 *
 * It is a struct rather than loose parameters so an invalidation reason / layer rebuild tags can be
 * added later (enabling partial rebuilds, the way UMetaRoadBuildSettingsBase::GetOnModified already
 * drives FRoadComputePipeline::HandlePropertyModified) without touching any subscriber signature.
 */
struct FMetaRoadDirtyEvent
{
	/** The invalidated road actor. Always valid — MarkRoadDirty() never broadcasts without one. */
	AMetaRoad* Road = nullptr;

	/** Component that triggered the change; null when the actor itself changed. */
	UActorComponent* Source = nullptr;
};

namespace MetaRoad
{
	/** Canonical invalidation entry point. Resolves the component's owning AMetaRoad and broadcasts
	 *  FMetaRoadDelegates::OnMetaRoadDirtyDelegate. Silently a no-op for a component that does not
	 *  live on an AMetaRoad — per the AMetaRoad-only rule such components never enter the build
	 *  pipeline, so there is nothing to invalidate. */
	METAROAD_API void MarkRoadDirty(UActorComponent* Source);

	/** Actor-level overload. Source is the component that triggered the change, or null when the
	 *  actor itself changed. */
	METAROAD_API void MarkRoadDirty(AMetaRoad* Road, UActorComponent* Source = nullptr);
}

struct FMetaRoadDelegates
{
	DECLARE_MULTICAST_DELEGATE_OneParam(FOnRegisterRoadSplineChanged, URoadSplineComponent*);

	/** Fired after a URoadSplineComponent is registered with MetaRoadSubsystem. */
	static METAROAD_API FOnRegisterRoadSplineChanged OnRoadSplineRegistredDelegate;
	/** Fired after a URoadSplineComponent is unregistered from MetaRoadSubsystem. */
	static METAROAD_API FOnRegisterRoadSplineChanged OnRoadSplineUnregistredDelegate;

	/** Fired when an AMetaRoad or any of its components changed and everything generated from it needs
	 *  a rebuild. Broadcast exclusively through MetaRoad::MarkRoadDirty() — never Broadcast() directly,
	 *  so the owner resolution and the "Road is always valid" invariant hold for every subscriber. */
	DECLARE_MULTICAST_DELEGATE_OneParam(FOnMetaRoadDirty, const FMetaRoadDirtyEvent&);
	static METAROAD_API FOnMetaRoadDirty OnMetaRoadDirtyDelegate;

	/**
	 * "Which OTHER actors does this edit invalidate?" -- the cross-actor half of invalidation, which
	 * MarkRoadDirty cannot do itself because it is actor-scoped by design.
	 *
	 * Two joined roads are two meshes, and each builds its half of the joint from the OTHER road's authored
	 * data (see FRoadExternalSeamFrame / FRoadSplineUVOrigin). So editing road A changes what road B's mesh
	 * should be while changing nothing inside B, and nothing was telling B.
	 *
	 * A DELEGATE, and that is a module-direction fact rather than a preference. Deciding whether a neighbour
	 * really moved means recomputing what its build gathers, which reads UTriangulateRoadToolProperties --
	 * MetaRoadMeshBuild/Private. MeshBuild depends on MetaRoad and the dependency cannot be inverted, so the
	 * rule is bound from there at module startup.
	 *
	 * UNBOUND IS A LEGITIMATE STATE: a packaged game, or a runtime host with no editor build module, simply
	 * gets no cascade. The seam still builds -- it is derived from the authored model, not from this.
	 *
	 * The implementation must decide, not merely enumerate: it is asked for the neighbours that NEED
	 * dirtying, so the digest comparison lives behind it. Returning every neighbour unconditionally would
	 * rebuild the world on every drag.
	 */
	DECLARE_DELEGATE_TwoParams(FGatherSeamDependents, const AMetaRoad& /*Edited*/, TArray<AMetaRoad*>& /*OutNeedRebuild*/);
	static METAROAD_API FGatherSeamDependents GatherSeamDependentsDelegate;

	/** Fired right after a road's snapshot was COMMITTED (AMetaRoad::RoadSnapshot replaced, Revision bumped,
	 *  bStale cleared) — the counterpart of OnMetaRoadDirtyDelegate at the other end of a build, and the ONE
	 *  channel that exists in a packaged game.
	 *
	 *  It is what a RUNTIME consumer subscribes to: the editor's PCG invalidation rides
	 *  UMetaRoadSubsystem::RequestPCGInvalidation, whose deferred property-changed broadcast is editor-only
	 *  machinery (FCoreUObjectDelegates::OnObjectPropertyChanged does not exist outside the editor), so game
	 *  code that must regenerate something off a runtime-built road — its own PCG components, navigation,
	 *  spawners — hooks here instead. Broadcast from IRoadMeshBuildHost::TryCommitRoadSnapshot, i.e. once
	 *  per completed build round per actor, never per input frame. */
	DECLARE_MULTICAST_DELEGATE_OneParam(FOnRoadSnapshotCommitted, AMetaRoad*);
	static METAROAD_API FOnRoadSnapshotCommitted OnRoadSnapshotCommittedDelegate;

	/** Fired from URoadSplineComponent::UpdateLandscape() and UMagneticSplineComponent::UpdateLandscape().
	 *  Handled by the editor module (which owns the editor-only UMetaRoadLandscapeSubsystem), keeping the
	 *  runtime module decoupled from landscape editing. See
	 *  UMetaRoadLandscapeSubsystem::HandleSplineLandscapeUpdateRequest, which resolves the requesting
	 *  component's target ALandscape by casting to the concrete type — hence the USplineComponent*
	 *  parameter, the nearest common base of the two landscape-capable components. */
	DECLARE_DELEGATE_OneParam(FRequestLandscapeUpdate, USplineComponent*);
	static METAROAD_API FRequestLandscapeUpdate RequestLandscapeUpdateDelegate;

	/** Actor-level landscape repaint request — fired from AMetaRoad::PostEditChangeProperty on any
	 *  Landscape-category edit (both fit modes: it is what makes a fit-mode switch or a default edit
	 *  repaint immediately, including ERASING the old imprint when sources stop contributing). Handled
	 *  by the editor module next to RequestLandscapeUpdateDelegate. */
	DECLARE_DELEGATE_OneParam(FRequestActorLandscapeUpdate, AMetaRoad*);
	static METAROAD_API FRequestActorLandscapeUpdate RequestActorLandscapeUpdateDelegate;

	/** Factory for the editor-only schematic scene proxy of a road spline. Bound by the editor module
	 *  (which owns FRoadSplineSceneProxy / FLaneProxy and the RHI schematic code), keeping the runtime
	 *  module free of the editor render types. Returns nullptr when unbound (e.g. packaged game). */
	DECLARE_DELEGATE_RetVal_OneParam(FPrimitiveSceneProxy*, FCreateRoadSplineSceneProxy, URoadSplineComponent*);
	static METAROAD_API FCreateRoadSplineSceneProxy CreateRoadSplineSceneProxyDelegate;

	/** Reports the materials used by the schematic scene proxy (for GetUsedMaterials material relevance).
	 *  Bound by the editor module; the preview materials now live on UMetaRoadEditorSettings. */
	DECLARE_DELEGATE_TwoParams(FGetRoadSplineUsedMaterials, const URoadSplineComponent*, TArray<UMaterialInterface*>&);
	static METAROAD_API FGetRoadSplineUsedMaterials GetRoadSplineUsedMaterialsDelegate;

	/** Factory for the editor-only chevron scene proxy of a mark spline (FMarkSplineSceneProxy).
	 *  Bound by the editor module, same decoupling as CreateRoadSplineSceneProxyDelegate.
	 *  Returns nullptr when unbound (e.g. packaged game). */
	DECLARE_DELEGATE_RetVal_OneParam(FPrimitiveSceneProxy*, FCreateMarkSplineSceneProxy, UMarkSplineComponent*);
	static METAROAD_API FCreateMarkSplineSceneProxy CreateMarkSplineSceneProxyDelegate;

	/** Reports the materials used by the mark-spline scene proxy (for GetUsedMaterials material relevance).
	 *  Bound by the editor module; the preview material lives on UMetaRoadEditorSettings. */
	DECLARE_DELEGATE_TwoParams(FGetMarkSplineUsedMaterials, const UMarkSplineComponent*, TArray<UMaterialInterface*>&);
	static METAROAD_API FGetMarkSplineUsedMaterials GetMarkSplineUsedMaterialsDelegate;

	/** Factory for the editor-only surface scene proxy of a sidewalk spline (FSidewalkSplineSceneProxy).
	 *  Bound by the editor module, same decoupling as CreateMarkSplineSceneProxyDelegate.
	 *  Returns nullptr when unbound (e.g. packaged game). */
	DECLARE_DELEGATE_RetVal_OneParam(FPrimitiveSceneProxy*, FCreateSidewalkSplineSceneProxy, USidewalkSplineComponent*);
	static METAROAD_API FCreateSidewalkSplineSceneProxy CreateSidewalkSplineSceneProxyDelegate;

	/** Reports the materials used by the sidewalk-spline scene proxy (for GetUsedMaterials material relevance).
	 *  Bound by the editor module; the preview material comes from the zone type on UMetaRoadEditorSettings. */
	DECLARE_DELEGATE_TwoParams(FGetSidewalkSplineUsedMaterials, const USidewalkSplineComponent*, TArray<UMaterialInterface*>&);
	static METAROAD_API FGetSidewalkSplineUsedMaterials GetSidewalkSplineUsedMaterialsDelegate;

	/** Opens the Lofting descriptor's custom asset editor (FLoftingDescriptorEditor — an editor toolkit).
	 *  URoadLaneAttributeLoftingDescriptor::OpenCustomAssetEditor forwards here because a dllexported
	 *  class's virtual must be defined in its own module while the toolkit is editor code — the same
	 *  decoupling as the scene-proxy factories above. Second param: the asset to edit (the descriptor, or
	 *  its generating Blueprint). Unbound (packaged game) -> the double-click falls back to the default. */
	DECLARE_DELEGATE_RetVal_TwoParams(bool, FOpenLoftingDescriptorEditor, const FAssetOpenArgs&, UObject*);
	static METAROAD_API FOpenLoftingDescriptorEditor OpenLoftingDescriptorEditorDelegate;

	/** Factory for the editor-only stripe scene proxy of a crosswalk (FCrosswalkSceneProxy).
	 *  Bound by the editor module, same decoupling as the three above — the component moved to the runtime
	 *  module so PCG can read it, and this is what let its proxy stay behind. Null when unbound. */
	DECLARE_DELEGATE_RetVal_OneParam(FPrimitiveSceneProxy*, FCreateCrosswalkSceneProxy, UCrosswalkComponent*);
	static METAROAD_API FCreateCrosswalkSceneProxy CreateCrosswalkSceneProxyDelegate;

	/** Reports the materials used by the crosswalk scene proxy (for GetUsedMaterials material relevance).
	 *  Bound by the editor module; the preview material lives on UMetaRoadEditorSettings. */
	DECLARE_DELEGATE_TwoParams(FGetCrosswalkUsedMaterials, const UCrosswalkComponent*, TArray<UMaterialInterface*>&);
	static METAROAD_API FGetCrosswalkUsedMaterials GetCrosswalkUsedMaterialsDelegate;
};



/**
 * FRoadZoneTypeDetails corresponds to one of the FRoadZoneType.
 */
USTRUCT(BlueprintType, Blueprintable)
struct METAROAD_API FRoadZoneTypeDetails
{
	GENERATED_USTRUCT_BODY()

	FRoadZoneTypeDetails();

#if WITH_EDITORONLY_DATA
	FRoadZoneTypeDetails(
		const FLinearColor& InEditorColor, 
		const TSoftObjectPtr<UMaterialInterface>& InEditorMaterial, 
		const TObjectPtr<UMaterialInterface>& InMeshMaterial,
		const TObjectPtr<UMaterialInterface>& InDecalMateria,
		int InMaterialPriority,
		const FString& InDescription)
		: EditorColor(InEditorColor)
		, EditorMaterial(InEditorMaterial)
		, MeshMaterial(InMeshMaterial)
		, DecalMaterial(InDecalMateria)
		, Description(InDescription)
		, MaterialPriority(InMaterialPriority)
	{
	}
#endif

#if WITH_EDITORONLY_DATA
	UPROPERTY(EditAnywhere, Category = RoadZoneType)
	FLinearColor EditorColor = FLinearColor::White;

	/** This material is used only in editor mode for pre-visualization. */
	UPROPERTY(EditAnywhere, Category = RoadZoneType)
	TSoftObjectPtr<UMaterialInterface> EditorMaterial;

	/** Default material for mesh generation in "Build Mesh" mode. */
	UPROPERTY(EditAnywhere, NonTransactional, Category = RoadZoneType)
	TObjectPtr<UMaterialInterface> MeshMaterial = nullptr;

	/** Default decal material for mesh generation in "Build Mesh" mode. If the value is empty, the decal will not be built for this type of lane.*/
	UPROPERTY(EditAnywhere, NonTransactional, Category = RoadZoneType)
	TObjectPtr<UMaterialInterface> DecalMaterial = nullptr;

	UPROPERTY(EditAnywhere, Category = RoadZoneType)
	FString Description = {};
#endif

	//~ The fields below are CONFIG the build itself consumes (triangle claim priority, UV density) and are
	//~ deliberately OUTSIDE WITH_EDITORONLY_DATA since the build core went runtime (stage A3): without them
	//~ a cooked build's claim sort ran on defaults. Cook cost ~0 — plain config values.
	//~ The MATERIALS above stay editor-only on purpose: a runtime-built road is painted through
	//~ FRoadZone::OverrideMaterial, and shipping a default material per zone type would force-load assets.

	/** Default material priority for mesh generation in "Build Mesh" mode. Used when road lane intersect.
	  * The triangle will be assigned the material with the highest priority. */
	UPROPERTY(EditAnywhere, Category = RoadZoneType)
	int MaterialPriority = 0;

	//~ bIsDecal WAS HERE, and is gone rather than deprecated: a zone type names WHAT a surface is paved with,
	//~ never whether that surface defines the road's shape. That is ERoadSurfaceMode now, carried by each
	//~ producer of a surface (FRoadLayout::LoopedSurfaceMode, UCrosswalkComponent / UMarkSplineComponent /
	//~ FRoadLaneAttributePolygonValue::SurfaceMode). Tying the two together meant a marking could not be
	//~ anything but the Marking type, and put the answer behind a lookup into this config map that can MISS --
	//~ the height pass read `Details ? Details->bIsDecal : true`, so a type name the project does not register
	//~ dropped its surface out of the height solve in silence. Nothing looks anything up any more.
	//~
	//~ No migration and no version guard, by decision: `bIsDecal=True` still sitting in a project's
	//~ Config/DefaultPlugins.ini is unknown text on import and is dropped. See ERoadSurfaceMode for which
	//~ existing content changes behaviour because of that.

	/** Use UVDensity below for every surface of this zone type instead of the road-wide DefaultUVDensity. */
	UPROPERTY(EditAnywhere, Category = RoadZoneType, meta = (InlineEditConditionToggle))
	bool bOverrideUVDensity = false;

	/** Texture density for this zone type [UV units per cm]. REPLACES UTriangulateRoadToolProperties::DefaultUVDensity
	 *  outright -- it is not a multiplier (a shape's own FRoadTextureTransform::Scale still multiplies on top).
	 *  A single FRoadZone can override this again via its own bOverrideUVDensity. */
	UPROPERTY(EditAnywhere, Category = RoadZoneType, meta = (EditCondition = "bOverrideUVDensity", ClampMin = 0.00001, ClampMax = 1))
	double UVDensity = 0.001;

#if WITH_EDITOR
	UMaterialInterface* GetEditorMaterial(bool bUpdateColor = true) const;
	void UpdateEditorColor() const;
	void ResetEditorMaterial();
#endif
private:

#if WITH_EDITORONLY_DATA
	UPROPERTY(Transient)
	mutable TObjectPtr<UMaterialInstanceDynamic> EditorMaterialDynamic = nullptr;
#endif
};

/**
 * Type of road zone (or surface). 
 * Any road surface consists of a set of zones. For example, driveable road lane, sidewolk, mark, tram etc.
 * As a rule, zones are either arbitrary polygons or road lanes.
 * Each FRoadZoneType corresponds to one FRoadZoneTypeDetails.
 */
USTRUCT(BlueprintType, Blueprintable)
struct METAROAD_API FRoadZoneType
{
	GENERATED_USTRUCT_BODY()

	FRoadZoneType()
	{
	}

	FRoadZoneType(const FName InName)
		: TypeName(InName)
	{
	}

	FRoadZoneType(const TCHAR* InName)
		: TypeName(FName(InName))
	{
	}

	FRoadZoneType(const ANSICHAR* InName)
		: TypeName(FName(InName))
	{
	}

	bool IsValid() const
	{
		return TypeName.IsValid() && GetDetails();
	}

	FName GetName() const { return TypeName; }

	friend uint32 GetTypeHash(const FRoadZoneType& RoadZoneType)
	{
		return GetTypeHash(RoadZoneType.TypeName);
	}

	bool operator == (const FRoadZoneType& Other) const
	{
		return TypeName == Other.TypeName;
	}

	const FRoadZoneTypeDetails* GetDetails() const;

private:
	UPROPERTY(EditAnywhere, Category = RoadZoneType)
	FName TypeName{};
};


/**
 * Presets of default RoadZoneTypes. New types can be added in UMetaRoadSettings::RoadZoneTypes
 */
struct ERoadZoneTypes
{
	static METAROAD_API const FRoadZoneType Driving; /**  Describes a "normal" drivable road that is not one of the other types. */
	static METAROAD_API const FRoadZoneType Sidewalk; /** Describes a lane on which pedestrians can walk. */
	static METAROAD_API const FRoadZoneType Shoulder; /** Describes a soft border at the edge of the road.*/
	static METAROAD_API const FRoadZoneType Border; /** Describes a hard border at the edge of the road. It has the same height as the drivable lane. */
	static METAROAD_API const FRoadZoneType Stop; /** Hard shoulder on motorways for emergency stops.*/
	static METAROAD_API const FRoadZoneType Biking; /**  Describes a lane that is reserved for cyclists.*/
	static METAROAD_API const FRoadZoneType Restricted; /** Describes a lane on which cars should not drive. The lane has the same height as drivable lanes. Typically, the lane is separated with lines and often contains dotted lines as well.*/
	static METAROAD_API const FRoadZoneType Parking; /** Describes a lane with parking spaces.*/
	static METAROAD_API const FRoadZoneType Median; /** Describes a lane that sits between driving lanes that lead in opposite directions. It is typically used to separate traffic in towns on large roads. */
	/**
	 * DRIVEABLE surface with no direction of travel: the filled interior of a junction, a parking area, a
	 * forecourt, any polygon a vehicle crosses or manoeuvres on rather than follows.
	 *
	 * "Undirected" is about TRAFFIC, not about geometry — nothing here concerns winding or vertex order.
	 * And it does not mean "the only type without a direction": Sidewalk, Median and Marking have none
	 * either. It is the one for a surface that is DRIVEN ON while naming no direction, which is why its
	 * material and its editor colour sit beside Driving's rather than beside those.
	 *
	 * It is a TYPE NAME, not a zone subtype — an Undirected polygon still carries FRoadZoneDriving (or whichever
	 * subtype its geometry needs), exactly as Shoulder and Parking already do. What the name buys is that the
	 * surface can be told apart downstream: its own material slot, its own UV density, and — deliberately —
	 * no default entry in UMetaRoadEditorSettings::LaneToZoneGraph, since a ZoneGraph lane is directed and
	 * this is the one thing that is not.
	 *
	 * The default of URoadSurfaceToolProperties::IslandZoneType, i.e. what a junction's eye is painted with.
	 */
	static METAROAD_API const FRoadZoneType Undirected;
	static METAROAD_API const FRoadZoneType Marking; /** Marking zones on asphalt created by a separate Looped Road Spine. Typically used for arrows. */
	static METAROAD_API const FRoadZoneType Tram;
	static METAROAD_API const FRoadZoneType Rail;
	static METAROAD_API const FRoadZoneType Bus;
};


/**
 * Used to change lane direction defined in ERoadDirection
 */
UENUM(BlueprintType)
enum class ERoadLaneDirection : uint8
{
	/** Does not change the lane direction defined in ERoadDirection */
	Default,

	/** Inverts the direction of one lane defined in ERoadDirection */
	Invert,
};

/**
 * Specifies which sides of a FRoadLaneSection contain active lane data.
 *
 * Left and right sides can have section boundaries at different SOffset positions
 * (asymmetric layout). When Side is Left or Right, FRoadLayout::UpdateLayout()
 * discards the unused side's lane array. To find the physical section that actually
 * holds lane data for a given side at an arbitrary SOffset, use
 * FRoadLayout::FindSideSection().
 */
UENUM(BlueprintType)
enum class ERoadLaneSectionSide : uint8
{
	Both,   // Both Left[] and Right[] lane arrays are defined
	Left,   // Only Left[] is defined; UpdateLayout() clears Right[]
	Right   // Only Right[] is defined; UpdateLayout() clears Left[]
};

/**
 * ERoadDirection defines the common lanes direction in road spline (URoadSplineComponent).
 */
UENUM(BlueprintType)
enum class ERoadDirection : uint8
{
	/** Left-hand traffic, left lanes (FRoadLaneSection::Left) are aligned with the URoadSplineComponent direction,
	  * while right lanes (FRoadLaneSection::Right) are reverse URoadSplineComponent direction. */
	LeftHand,

	/** Right-hand traffic, right lanes (FRoadLaneSection::Right) are aligned with the URoadSplineComponent directin,
 	  * while left lanes (FRoadLaneSection::Left) are reverse URoadSplineComponent direction. */
	RightHand
};


/**
 * How deeply a filled surface takes part in the road body. A ladder on ONE axis: each step is one step less
 * "part of the road".
 *
 * It is a property of the SURFACE, not of its zone type. It used to be FRoadZoneTypeDetails::bIsDecal, which
 * made "what is this paved with" and "does it define the road's shape" the same decision, and put the answer
 * behind a lookup into a config map that can miss -- a type name the project does not register resolved to
 * nullptr and the surface then silently left the height solve. Each producer of a surface now carries its own
 * value, so there is nothing to look up and nothing to miss.
 *
 * NOT the DECALS LAYER. FDecalsOp / DecalMaterial / DecalOffset / URoadDecalToolProperties are a different
 * thing entirely: a lifted copy of already-claimed surface triangles, gated on a zone type naming a decal
 * MATERIAL. The two were never connected -- Marking, the one built-in type that used to set bIsDecal, ships
 * with DecalMaterial = nullptr and therefore builds no decal geometry at all. That collision of names is why
 * the third value here is Overlay rather than "Decal"; do not reintroduce the word.
 *
 * THERE IS NO MIGRATION FROM bIsDecal -- a deliberate decision, not an omission, so the two places existing
 * content changes are listed here rather than discovered:
 *  - a LOOPED ZONE (FRoadLayout::LoopedRoadZone) typed Marking -- an arrow or a hatched area painted on
 *    asphalt -- loads as Surface and starts AUTHORING height, i.e. embossing a crease under itself. Set it
 *    to Inlay or Overlay by hand. It cannot default the other way: the same field fills refuge islands and
 *    pedestrian platforms, which are real ground.
 *  - a LANE typed Marking (or a RoadZone attribute span naming it) is now always Surface. A lane IS the road
 *    surface where it lies, and there is no longer a field on it to say otherwise.
 * Crosswalks, mark splines and Polygon-attribute fills are unaffected: their producers default to Overlay,
 * which is what they already did.
 */
UENUM(BlueprintType)
enum class ERoadSurfaceMode : uint8
{
	/** The road body here. Inserted into the arrangement, claims triangles, and AUTHORS the height of every
	 *  vertex it shares with its neighbours. A carriageway, a pavement, a junction's filled interior. */
	Surface,

	/** Set flush INTO the body: inserted into the arrangement and claiming triangles exactly like Surface, but
	 *  never a source of a shared vertex's Z, and never a source for the overlap blend. A stop line or an
	 *  arrow painted on the asphalt does not emboss a crease under itself.
	 *
	 *  This is what the removed FRoadZoneTypeDetails::bIsDecal meant. */
	Inlay,

	/** Laid ON TOP: never enters the arrangement at all. Stamped onto the FINISHED base mesh as its own lifted
	 *  layer (RoadOverlays), so it cuts no lane edge, adds no vertex, claims no triangle and owns no shared
	 *  vertex -- and so it may cross a kerb, a lane seam or a zone boundary with nothing to reconcile. */
	Overlay,
};


/**
 * FRoadZone is a base class for storing road zone (surface) data.
 * While FRoadZoneType + FRoadZoneTypeDetails provide global information about road zones, FRoadZone is data that is assigned to a specific road zone (FRoadLane or Polygon).
 */
USTRUCT(BlueprintType, Blueprintable)
struct METAROAD_API FRoadZone
{
	GENERATED_USTRUCT_BODY()

	FRoadZone();

	virtual ~FRoadZone() {}

	/** Lane surface type. It is primarily used to determine the lane material. However, it can also be used for any other purpose. */
	UPROPERTY(EditAnywhere, Category = RoadLane)
	FRoadZoneType ZoneType{};

	/** Whether to override material from ZoneType */
	UPROPERTY(EditAnywhere, Category = RoadLane, meta = (InlineEditConditionToggle))
	bool bOverrideMaterial = false;

	/** Whether to override decal material from ZoneType */
	UPROPERTY(EditAnywhere, Category = RoadLane, meta = (InlineEditConditionToggle))
	bool bOverrideDecal = false;

	/** Whether to override material priority from ZoneType */
	UPROPERTY(EditAnywhere, Category = RoadLane, meta = (InlineEditConditionToggle))
	bool bOverridePriority = false;

	/** Whether to override UV density from ZoneType */
	UPROPERTY(EditAnywhere, Category = RoadLane, meta = (InlineEditConditionToggle))
	bool bOverrideUVDensity = false;

	/** Override default material from the ZoneType */
	UPROPERTY(EditAnywhere, Category = RoadLane, meta = (EditCondition = "bOverrideMaterial"))
	TObjectPtr<UMaterialInterface> OverrideMaterial = nullptr;

	/** Override default decal material from the ZoneType */
	UPROPERTY(EditAnywhere, Category = RoadLane, meta = (EditCondition = "bOverrideDecal"))
	TObjectPtr<UMaterialInterface> OverrideDecal = nullptr;

	/** Override default material priority from the ZoneType */
	UPROPERTY(EditAnywhere, Category = RoadLane, meta = (EditCondition = "bOverridePriority"))
	int OverridePriority = 0;

	/** Override the texture density for THIS surface only [UV units per cm]. Wins over the zone type's UVDensity,
	 *  which in turn wins over the road-wide DefaultUVDensity. A shape's FRoadTextureTransform::Scale still
	 *  multiplies on top of whichever wins. */
	UPROPERTY(EditAnywhere, Category = RoadLane, meta = (EditCondition = "bOverrideUVDensity", ClampMin = 0.00001, ClampMax = 1))
	double OverrideUVDensity = 0.001;

	//~ ==================================== Curb ====================================
	//
	// A curb belongs to a SURFACE'S BOUNDARY, not to one kind of surface, so it lives here rather than on
	// FRoadZoneSidewalk (where it used to). What differs between the subtypes is only where the sweep is
	// ANCHORED, and that falls out of geometry the ops already resolve: FCurbsOp puts the profile's top at
	// the boundary polyline's Z + 0.5 cm and hangs the rest of the profile DOWNWARD (CurbsOp.cpp, MakeCurb).
	// That polyline sits on the zone's own surface -- lifted by FRoadVertexInfo::HeightOffset on a sidewalk,
	// which is 0 on every other subtype. So:
	//   - Sidewalk: top at kerb level, profile falls to the carriageway. The familiar kerb.
	//   - Driving (and anything else): top FLUSH with the lane, profile falls below it. The edge of the road
	//     slab -- what a bridge deck, an elevated carriageway or a road edge over open ground wants.
	// Neither needs a height of its own; do not add one.
	//
	// DEFAULTS ARE OFF HERE ON PURPOSE. FRoadZoneSidewalk's constructor turns the two side flags back on, so
	// existing sidewalks keep their curbs while every other subtype -- which never had these fields and so
	// carries no serialized value for them -- stays curb-free. Flipping bInsideCurb/bOutsideCurb to true here
	// would grow curbs on both edges of every driving lane in every existing project.
	//
	// NOT overridable by the RoadZone lane attribute, unlike the four override pairs above: the sweep runs per
	// POLYGON while that attribute resolves per S-span, so there is nothing for a mid-lane profile change to
	// build. See MetaRoad::ApplyRoadZoneOverride.

	/** Whether to build the inside curb (in the direction of the spline) when using procedural generation for this road lane  */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Curb)
	bool bInsideCurb = false;

	/** Whether to build the outside curb (in the direction of the spline) when using procedural generation for this road lane  */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Curb)
	bool bOutsideCurb = false;

	/** Whether to build the begining  cap curb (in the direction of the spline) when using procedural generation for this road lane.
	 *
	 *  It also RESHAPES THE SURFACE: the lane's start cap becomes BeginCapCurve (a semicircle by default) and both
	 *  boundary polylines are trimmed back by MaxValue * LaneWidth -- see FProceduralPolygon_RoadLane::BuildLaneContour.
	 *  On a driving lane that means a rounded end to the carriageway, which is why it is off by default. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Curb)
	bool bBeginCurb = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Curb, meta = (EditCondition = "bBeginCurb", EditConditionHides))
	FRuntimeFloatCurve BeginCapCurve;

	/** Whether to build the ending cap curb (in the direction of the spline) when using procedural generation for this road lane.
	 *  Reshapes the lane's end cap the same way bBeginCurb reshapes its start. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Curb)
	bool bEndCurb = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Curb, meta = (EditCondition = "bEndCurb", EditConditionHides))
	FRuntimeFloatCurve EndCapCurve;

	/** Cross-section swept along the ticked edges. Defaults to the plugin's DefaultCurb (set in the constructor
	 *  as a soft path — see there), so ticking an edge flag is enough; CLEARING it silently builds no curb, and
	 *  FCurbsOp warns about exactly that. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Curb)
	TSoftObjectPtr<class URoadCurbProfile> CurbProfile;

	UPROPERTY(EditAnywhere, Category = Curb, meta = (InlineEditConditionToggle))
	bool bOverrideCurbMaterial = false;

	/** Override default material from profile */
	UPROPERTY(EditAnywhere, Category = Curb, meta = (EditCondition = "bOverrideCurbMaterial"))
	TObjectPtr<UMaterialInterface> OverrideCurbMaterial = nullptr;
};


/**
 * FRoadZoneDriving describes the road zone (surface) on which vehicles may potentially move. 
 * For example: a regular road, a shoulder, a bike lane, a tram lane, etc.
 * During procedural mesh generation, all FRoadZoneDriving zones are treated as a single mesh, but with different materialIDs.
 */
USTRUCT(BlueprintType, Blueprintable)
struct METAROAD_API FRoadZoneDriving : public FRoadZone
{
	GENERATED_USTRUCT_BODY()

public:
	FRoadZoneDriving()
	{
		ZoneType = ERoadZoneTypes::Driving;
	}
	
	// Invert U coordinate for UV0 for procedure generation
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadLane)
	bool bInvertUV0 = false;
};

/**
 * FRoadZoneSidewalk describes the road zone (surface) on which only pedestrians can move.
 * During procedural mesh generation, all FRoadZoneSidewalk zones are treated as a single mesh, but with different materialIDs.
 *
 * The curb configuration lives on FRoadZone (any surface may carry a curb); what this subtype adds is the LIFT
 * that puts that curb above the carriageway -- DefaultHeight, resolved per vertex into FRoadVertexInfo::HeightOffset
 * and read by FSidewalksOp and by the curb sweep alike. Its constructor re-enables the two side curb flags, which
 * default to off on the base struct.
 */
USTRUCT(BlueprintType, Blueprintable)
struct METAROAD_API FRoadZoneSidewalk : public FRoadZone
{
	GENERATED_USTRUCT_BODY()

public:
	FRoadZoneSidewalk();

	/** Default height, can be overrided by the "Sidewalk Height Attribute". See URoadLaneAttributeSidewalkHeightDescriptor */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadLane)
	double DefaultHeight = 15;

	//TODO. Not supported yet
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadLane)
	bool bIsSoftBorder = false;

	//UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadLane)
	//double CurbWidth = 15;
};


/**
 * Determines road lanes within a FRoadLaneSection.
 * Lanes are attached to the road reference spline (URoadSplineComponent) and are defined from inside to outside.
 *  Each lane has an index within the FRoadLaneSection:
 *    - Indexes > 0 are to the right of the reference spline. 
 *    - Indexes < 0 are to the left of the reference spline.
 *    - Indexes == 0 (or MetaRoad::ZeroLaneIndex) are invalid but denote the centerline of the FRoadLaneSection.
 * See https://unrealdrive.readthedocs.io/en/latest/RoadModel.html#road-lanes 
 */
USTRUCT(BlueprintType, Blueprintable)
struct METAROAD_API FRoadLane
{
	GENERATED_USTRUCT_BODY()

	friend FRoadLayout;

	FRoadLane();

	UPROPERTY(EditAnywhere, NoClear, BlueprintReadWrite, Category = RoadLane, Export)
	TInstancedStruct<FRoadZone> RoadZone;

	/** 
	 * Attributes are arbitrary metadata that can be assigned along the road lane.
	 * See https://unrealdrive.readthedocs.io/en/latest/RoadModel.html#lane-attributes */
	UPROPERTY(EditAnywhere, NoClear, BlueprintReadWrite, Category = RoadLane)
	TMap<TSoftClassPtr<URoadLaneAttributeDescriptor>, FRoadLaneAttribute> Attributes;

	/** Lane width curve */
	UPROPERTY(EditAnywhere, Category = RoadLane)
	FRichCurve Width;

	/** Direction of the road lane. See https://unrealdrive.readthedocs.io/en/latest/RoadModel.html#lane-direction */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadLane)
	ERoadLaneDirection Direction = ERoadLaneDirection::Default;

	/** Skip procedural generation for this lane */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadLane)
	bool bSkipProceduralGeneration = false;

	/**
	 * How much this lane's surface matters against the lanes that overlap it. Higher wins.
	 *
	 * THREE THINGS IN THIS MODEL ARE CALLED A PRIORITY AND THEY DECIDE DIFFERENT QUESTIONS. Read this before
	 * reaching for one:
	 *
	 *   - TrafficPriority (this one) -- the importance of the MOVEMENT. It decides WHICH decals are shown
	 *     where several land on one triangle, i.e. who survives the Max Overlapping Decals budget.
	 *   - FRoadZone::MaterialPriority -- decides WHO OWNS a triangle claimed by several polygons, and thus
	 *     which material paints it. Sorts the claim; nothing to do with movement.
	 *   - FRoadZone::bOverridePriority -- an override OF that material priority for one surface.
	 *
	 * The default is the middle of the range, not an end: it leaves room to move a lane either way, and makes
	 * "every lane is equal until somebody says otherwise" the visible starting state rather than an accident
	 * of everything sitting at the maximum.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadLane, meta = (ClampMin = "0.0", ClampMax = "1.0"))
	double TrafficPriority = MetaRoad::DefaultTrafficPriority;

	/** Used for any user purpose */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadLane)
	TMap<FString, FString> StringTags;

	/** Used for any user purpose */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadLane)
	TMap<FString, double> FloatTags;

	/** Used for any user purpose and for generate zone graph */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadLane)
	FZoneGraphTagMask ZoneTags;

	/**  Used for any user purpose (mostly debugging) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadLane)
	FString Label{};

	/** 
	 * Used to organize link between the FRoadLane and others URoadSplineComponent.
	 * See https://unrealdrive.readthedocs.io/en/latest/RoadModel.html#intersections-and-junctions */
	UPROPERTY(VisibleAnywhere, AdvancedDisplay, BlueprintReadOnly, Export, Category = RoadLane)
	TObjectPtr< ULaneConnection> PredecessorConnection;

	/** 
	 * Used to organize link between the FRoadLane and others URoadSplineComponent.
	 * See https://unrealdrive.readthedocs.io/en/latest/RoadModel.html#intersections-and-junctions */
	UPROPERTY(VisibleAnywhere, AdvancedDisplay, BlueprintReadOnly, Export, Category = RoadLane)
	TObjectPtr< ULaneConnection> SuccessorConnection;

	/** End SOffset position (from the beginning of the spline) of this lane. This value set from URoadSplineComponent::UpdateLaneSectionBounds() */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = RoadLane)
	double SOffsetEnd_Cached = 0;

private:
	/** Set from URoadSplineComponent::UpdateRoadLayout() */
	TWeakPtr<FRoadLayout*> OwnedRoadLayout {};

	/** Set from URoadSplineComponent::UpdateRoadLayout() */
	UPROPERTY(VisibleAnywhere, Category = RoadLane, Transient)
	int StartSectionIndex = INDEX_NONE;

	/** Set from URoadSplineComponent::UpdateRoadLayout() */
	UPROPERTY(VisibleAnywhere, Category = RoadLane, Transient)
	int EndSectionIndex = INDEX_NONE; 

	/** Set from URoadSplineComponent::UpdateRoadLayout() */
	UPROPERTY(VisibleAnywhere, Category = RoadLane, Transient)
	int LaneIndex = MetaRoad::ZeroLaneIndex;


public:

	FRoadZoneType GetType() const;

	bool IsLaneValid() const;
	bool IsForwardLane() const;

	int GetStartSectionIndex() const { return StartSectionIndex; }
	int GetEndSectionIndex() const { return EndSectionIndex; }
	int GetLaneIndex() const { return LaneIndex; }

	const FRoadLaneSection& GetStartSection() const;
	FRoadLaneSection& GetStartSection();

	const FRoadLaneSection& GetEndSection() const;
	FRoadLaneSection& GetEndSection();

	double GetStartOffset() const;
	double GetEndOffset() const { return SOffsetEnd_Cached; }

	/** Clips Width curve and Attributes to the section's SOffset bounds.
	 *  bFitWidth — if true, inserts boundary keys at the section edges before clipping. */
	void Trim(bool bFitWidth);
};


/**
 * Container for road lanes (FRoadLane) starting at a fixed SOffset along URoadSplineComponent.
 * Sections are stored in FRoadLayout::Sections[] in ascending SOffset order.
 *
 * Asymmetric layout: when Side == Left or Side == Right, only that side's lane
 * array is valid. This allows the left and right sides to have section boundaries
 * at different SOffset positions. For example, a Right-only section at S=500
 * introduces new right-side lanes there while the left side continues using lanes
 * from the previous Both/Left section. To get the actual lane data for a given
 * side at an arbitrary SOffset, use FRoadLayout::FindSideSection() or
 * FRoadLayout::GetLeftRighLanes() — do NOT assume Left[]/Right[] are populated
 * in every section.
 *
 * See https://unrealdrive.readthedocs.io/en/latest/RoadModel.html#lane-sections
 */
USTRUCT(BlueprintType, Blueprintable)
struct METAROAD_API FRoadLaneSection
{
	GENERATED_USTRUCT_BODY();

	friend FRoadLayout;

	FRoadLaneSection();
	~FRoadLaneSection();

	FRoadLaneSection(FRoadLaneSection&& Other) noexcept;
	FRoadLaneSection& operator = (FRoadLaneSection&& Other) noexcept;

	FRoadLaneSection(const FRoadLaneSection& Other) noexcept;
	FRoadLaneSection& operator = (const FRoadLaneSection& Other) noexcept;

	/** Which lane arrays are active in this section.
	 *  Both  — Left[] and Right[] are both populated (normal case).
	 *  Left  — only Left[] is populated; UpdateLayout() discards Right[].
	 *  Right — only Right[] is populated; UpdateLayout() discards Left[].
	 *  Use FRoadLayout::FindSideSection() to resolve asymmetric layouts. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = LaneSection)
	ERoadLaneSectionSide Side = ERoadLaneSectionSide::Both;

	/** 
	 * Road lanes on the left side of the URoadSplineComponent. 
	 * See https://unrealdrive.readthedocs.io/en/latest/RoadModel.html#lane-groups */
	UPROPERTY(EditAnywhere, NoClear, BlueprintReadWrite, Export, Category = LaneSection)
	TArray<FRoadLane> Left;

	/** 
	 * Road lanes on the right side of the URoadSplineComponent.
	 * See https://unrealdrive.readthedocs.io/en/latest/RoadModel.html#lane-groups */
	UPROPERTY(EditAnywhere, NoClear, BlueprintReadWrite, Export, Category = LaneSection)
	TArray<FRoadLane> Right;

	/** 
	 * Center lane attributes.
	 * See https://unrealdrive.readthedocs.io/en/latest/RoadModel.html#lane-attributes */
	UPROPERTY(EditAnywhere, NoClear, BlueprintReadWrite, Category = LaneSection)
	TMap<TSoftClassPtr<URoadLaneAttributeDescriptor>, FRoadLaneAttribute> Attributes;

	/** SOffset position (from the beginning of the spline) of this section. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = LaneSection)
	double SOffset = 0;

	/** End SOffset position (from the beginning of the spline) of this section. This value automatically calucated in the UpdateLaneSectionBounds() */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = LaneSection)
	double SOffsetEnd_Cached = 0;

	/** Used for any user purpose (mostly debugging) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = LaneSection)
	FString Label{};

	/** Skip landscape deformation for this entire section. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = LaneSection)
	bool bSkipLandscape = false;

	bool IsSectionValid() const;
	const FRoadLane& GetLaneByIndex(int LaneIndex) const;
	FRoadLane& GetLaneByIndex(int LaneIndex);
	bool CheckLaneIndex(int LaneIndex) const;
	const FRoadLaneAttribute* FindAttribute(int LaneIndex, const TSubclassOf<URoadLaneAttributeDescriptor>& Attribute) const;
	FRoadLaneAttribute* FindAttribute(int LaneIndex, const TSubclassOf<URoadLaneAttributeDescriptor>& Attribute);

	/** Fit Width and Attributes to far all lane of the this section bounds */
	void Trim(bool bFitWidth);

	/**
	 * Returns the R-axis offset of the outer edge of lane LaneIndex at position SOffset.
	 * @param LaneIndex  >0 = right lane, <0 = left lane (MetaRoad::ZeroLaneIndex is invalid)
	 * @param SOffset    Arc-length distance from spline start
	 * @param Alpha      Edge selector: 0.0 = inner edge (nearest center), 1.0 = outer edge (default)
	 */
	double EvalLaneROffset(int LaneIndex, double SOffset, double Alpha = 1.0) const;

	/**
	 * Outer-edge R-offsets of this section's leftmost and rightmost lanes at position SOffset.
	 * Uses this section's own Left/Right arrays (NOT the asymmetric GetLeftRighLanes resolution),
	 * returning 0.0 for an empty side. Result: { LeftR (<= 0), RightR (>= 0) }.
	 * Shared by the centre-lane (ZeroLaneIndex) anchor logic in the editor and the mesh pipeline.
	 */
	TPair<double, double> GetCenterLaneEdgeROffsets(double InSOffset) const;

	inline bool operator < (const FRoadLaneSection& Other) const { return SOffset < Other.SOffset; }

	inline bool IsSectionEmpty() const { return Left.IsEmpty() && Right.IsEmpty(); }

private:
	/** Set from FRoadLayout::UpdateLayout() */
	TWeakPtr<FRoadLayout*> OwnedRoadLayout{}; 

	/** Set from FRoadLayout::UpdateLayout() */
	UPROPERTY(VisibleAnywhere, Category = LaneSection, Transient)
	int SectionIndex = INDEX_NONE; 
};

/**
 * FRoadTextureTransform — the per-shape UV placement of a generated surface fill: rotation, density multiplier and
 * world offset. ONE type shared by every producer of a filled polygon (FRoadPolygonData, FRoadLayout's looped fill,
 * chevrons, crosswalks, sidewalk splines, polygon profiles and the two draw tools), so their UV controls cannot drift
 * apart and adding a knob here reaches all of them at once.
 *
 * Consumed by FProceduralPolygon_RoadLoop / _Simple: the UV origin sits at the shape's own centre displaced by Shift,
 * the plane is scaled by (DefaultUVDensity * Scale) and rotated by Angle about that origin.
 */
USTRUCT(BlueprintType)
struct METAROAD_API FRoadTextureTransform
{
	GENERATED_BODY()

	/** Rotation of the UV frame about the shape's centre [deg]. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Texture)
	double Angle = 0.0;

	/** MULTIPLIER on the road-wide UTriangulateRoadToolProperties::DefaultUVDensity; 1.0 = exactly the texture
	 *  density of the road surface, 2.0 = twice as many tiles on this shape. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Texture, meta = (ClampMin = 0.0001))
	double Scale = 1.0;

	/** Offset of the UV origin in WORLD centimetres, applied BEFORE the density scaling — so the texture slides by
	 *  this many cm on the ground and stays put when DefaultUVDensity or Scale change. Along world X/Y (not the
	 *  rotated frame), so it is independent of Angle. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Texture)
	FVector2D Shift = FVector2D::ZeroVector;

	// Needed by UInteractiveToolPropertySet::WatchProperty, which caches a copy and compares with !=.
	bool operator==(const FRoadTextureTransform& Other) const
	{
		return Angle == Other.Angle && Scale == Other.Scale && Shift == Other.Shift;
	}
	bool operator!=(const FRoadTextureTransform& Other) const { return !(*this == Other); }
};

/**
 * FRoadLayout determine the scope of all road lanes for URoadSplineComponent.
 */
USTRUCT(BlueprintType, Blueprintable)
struct METAROAD_API FRoadLayout
{
	GENERATED_USTRUCT_BODY();

	FRoadLayout();

	FRoadLayout(FRoadLayout&& Other) noexcept;
	FRoadLayout& operator = (FRoadLayout&& Other) noexcept;

	FRoadLayout(const FRoadLayout& Other) noexcept;
	FRoadLayout& operator = (const FRoadLayout& Other) noexcept;

	/** Sections sorted in ascending SOffset order. Left and right sides may have
	 *  section boundaries at different positions (asymmetric layout, Side != Both).
	 *  Always call UpdateLayout() after any structural change to this array. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = RoadLayout)
	TArray<FRoadLaneSection> Sections;

	/** Right offset of the road layout relative to URoadSplineComponent.
	  * See https://unrealdrive.readthedocs.io/en/latest/RoadModel.html#lane-offset */
	UPROPERTY(EditAnywhere, Category = RoadLayout)
	FRichCurve ROffset;

	/** Common direction of the road.  */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = RoadLayout)
	ERoadDirection Direction = ERoadDirection::RightHand;

	/** Supported only for closed splines (URoadSplineComponent::bClosedLoop == true). 
	  * Fill the outline formed by the closed URoadSplineComponent with this RoadZone.
	  * Mainly used for procedural generation to draw the refuge islands or pedestrian crossings. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = LoopedRoadZone)
	TInstancedStruct<FRoadZone> LoopedRoadZone;

	/** UV placement of the LoopedRoadZone fill. Used for procedure generation only. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = LoopedRoadZone, meta = (DisplayName = "Texture"))
	FRoadTextureTransform LoopedTexture;

	/**
	 * How deeply the LoopedRoadZone fill takes part in the road body -- see ERoadSurfaceMode.
	 *
	 * Surface by default, because this fill is BOTH things in practice: a refuge island or a pedestrian
	 * platform is real ground, while an arrow or a hatched area painted on asphalt is not. Only the author
	 * knows which, so the default is the one that cannot be wrong about what the ROAD is.
	 *
	 * There is no migration from the zone type's removed bIsDecal, so a looped zone typed Marking in an
	 * existing level loads as Surface and must be set to Inlay or Overlay by hand -- see ERoadSurfaceMode.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = LoopedRoadZone, meta = (DisplayName = "Surface Mode"))
	ERoadSurfaceMode LoopedSurfaceMode = ERoadSurfaceMode::Surface;

	/** Used for debug or inner purpose */
	UPROPERTY(EditAnywhere, AdvancedDisplay, BlueprintReadWrite, Category = LoopedRoadZone)
	bool bDontCreateLaneConnections = false;

	/** Rebuilds internal back-pointers (OwnedRoadLayout, SectionIndex, LaneIndex) for all
	 *  sections and lanes. Must be called after any structural change to Sections[]. */
	void UpdateLayout(URoadSplineComponent* OwnedRoadSpline);

	/** Recomputes SOffsetEnd_Cached for all sections and lanes based on SplineLength.
	 *  Called automatically by UpdateLayout(); call directly when only spline length changes. */
	void UpdateBounds(double SplineLength);

	/** Removes sections and lanes that fall outside [0, SplineLength] and clips
	 *  Width/Attribute curves to their section bounds. Call after UpdateLayout(). */
	void TrimSections(double SplineLength, double Tolerance, URoadSplineComponent* OwnedRoadSpline);

	double EvalROffset(double S) const;

	/** Walks backwards from SectionIndex to find the nearest section that has active
	 *  lane data for the requested Side (i.e. its Side equals Both or the requested side).
	 *
	 *  Required for asymmetric layouts: a Right-only section has no Left data, so the
	 *  effective left lanes come from an earlier Both/Left section. Returns 0 if no
	 *  matching section is found before the beginning of the array.
	 *  @param Side  Must be Left or Right — not Both. */
	int FindSideSection(int SectionIndex, ERoadLaneSectionSide Side) const;

	int FindSectionAtSOffset(double S) const;

	/** Returns {leftSection, rightSection} — the sections that actually contain Left[]
	 *  and Right[] lane data for SectionIndex, resolving asymmetric layouts via
	 *  FindSideSection(). The two references may point to different, earlier sections
	 *  when the sides have independent section boundaries. */
	TPair<FRoadLaneSection&, FRoadLaneSection&> GetLeftRighSections(int SectionIndex);
	TPair<const FRoadLaneSection&, const FRoadLaneSection&> GetLeftRighSections(int SectionIndex) const;

	/** Returns {leftSection.Left, rightSection.Right} — the lane arrays for both sides
	 *  at SectionIndex. Resolves asymmetric layouts via GetLeftRighSections().
	 *  Prefer this over accessing Left[]/Right[] directly. */
	TPair<TArray<FRoadLane>&, TArray<FRoadLane>&> GetLeftRighLanes(int SectionIndex);
	TPair<const TArray<FRoadLane>&, const TArray<FRoadLane>&> GetLeftRighLanes(int SectionIndex) const;

private:
	TSharedPtr<FRoadLayout*> ThisShared;
};

/**
 * Spline-level connection endpoint. One `URoadConnection` sits at the start and one at the end of
 * every `URoadSplineComponent`. It represents the whole-road side of an intersection link and holds
 * a soft pointer to exactly one `ULaneConnection` on the other road ("outer" = the far side).
 *
 * Relationship: URoadConnection (1) ←→ (1) ULaneConnection
 * Direction: forward transform co-directed with the owning URoadSplineComponent.
 *
 * Copy/paste: before any T3D or binary duplication, `RefreshConnectionGuids()` sets `LaneConnectionGuid` to the
 * current `Guid` of the connected `ULaneConnection`. After paste, `UMetaRoadSubsystem::EndCopySplineTransaction`
 * uses this value to re-link the copy to the matching `ULaneConnection` copy.
 *
 * See https://unrealdrive.readthedocs.io/en/latest/RoadModel.html#intersections-and-junctions
 */
UCLASS()
class METAROAD_API URoadConnection: public UObject
{
	GENERATED_UCLASS_BODY()

	friend URoadSplineComponent;

public:
	/** The ULaneConnection on the far road that this endpoint is linked to. Null when unconnected. */
	UPROPERTY(VisibleAnywhere, Category = RoadConnection)
	TSoftObjectPtr<ULaneConnection> OuterLaneConnection;

	/** Used for any user purpose (mostly debugging) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadConnection)
	FString Label{};

	/**
	 * Snapshot of the connected ULaneConnection::Guid taken by URoadSplineComponent::RefreshConnectionGuids()
	 * before T3D/binary duplication. After paste, EndCopySplineTransaction matches this value against
	 * the pasted ULaneConnection::Guid values to re-establish the connection in the copy.
	 * Valid only transiently around a copy/paste operation; not meaningful at runtime.
	 */
	UPROPERTY()
	FGuid LaneConnectionGuid{};

public:
	URoadSplineComponent* GetOwnedRoadSpline() const;
	URoadSplineComponent* GetOwnedRoadSplineChecked() const;
	virtual bool IsConnectionValid() const;

	virtual bool ConnectTo(ULaneConnection* OuterLaneConnection);
	virtual bool CanConnectTo(const ULaneConnection* OuterLaneConnection, bool bLog=false) const;
	virtual void Disconnect();
	virtual bool IsConnected() const;
	virtual bool IsConnectionFree() const;
	virtual ULaneConnection* GetOuterConnection() const { return OuterLaneConnection.Get(); }

	virtual void InitConnection();

	virtual bool CanTransform() const;
	virtual const FTransform GetTransform(ESplineCoordinateSpace::Type Space) const;
	virtual bool SetTransform(const FTransform& Transform, bool bUpdateSpline, ESplineCoordinateSpace::Type Space);

	/** Pulls transform from the connected ULaneConnection and applies it to this connection. */
	virtual bool SetTransformFormOuter(bool bUpdateSpline=true);

	/** Pushes this connection's transform to the connected ULaneConnection. */
	virtual bool SetTransformToOuter();

	virtual bool IsSuccessorConnection() const;
	virtual bool IsPredecessorConnection() const;

public:
	virtual void BeginDestroy() override;
	virtual void Serialize(FArchive& Ar) override;
	//virtual void PostInitProperties() override;
	virtual void PostLoad() override;
	virtual void PreDuplicate(FObjectDuplicationParameters& DupParams) override;

	virtual void ExportCustomProperties(FOutputDevice& Out, uint32 Indent) override;
	virtual void ImportCustomProperties(const TCHAR* SourceText, FFeedbackContext* Warn) override;

	static int32 GlobalTransformMagic;

private:
	/** Used to prevent recursive SetTransform() */
	mutable int32 TransformMagic = 0;
};


/**
 * Lane-level connection endpoint. One `ULaneConnection` sits at the start and one at the end of
 * every `FRoadLane`. It is the "inner" (owned) side of an intersection link: multiple roads can
 * connect their `URoadConnection` endpoints to the same `ULaneConnection` (many-to-one).
 *
 * Relationship: ULaneConnection (1) ←→ (N) URoadConnection  (stored in OuterRoadConnections)
 * Direction: forward transform co-directed with the owning FRoadLane.
 * Back-pointers (OwnedRoadSpline / SectionIndex / LaneIndex) are set by FRoadLayout::UpdateLayout()
 * and must not be written directly.
 *
 * Copy/paste identity: each ULaneConnection carries a stable `Guid`. `GetAndUpdateGuid()` refreshes
 * it once per engine frame (frame-dedup via GuidFrameCounter) so that all callers within the same
 * duplication operation see the same value. EndCopySplineTransaction uses {Guid → ULaneConnection}
 * to match pasted URoadConnection::LaneConnectionGuid values and restore links in the copy.
 *
 * See https://unrealdrive.readthedocs.io/en/latest/RoadModel.html#intersections-and-junctions
 */
UCLASS(BlueprintType, Blueprintable)
class METAROAD_API ULaneConnection: public UObject
{
	GENERATED_UCLASS_BODY()

	friend FRoadLayout;
	friend URoadSplineComponent;

public:
	/** All URoadConnections currently linked to this lane endpoint (opposite side of the link). Transient — rebuilt at runtime. */
	UPROPERTY(Transient, DuplicateTransient)
	TSet<TWeakObjectPtr< URoadConnection>>  OuterRoadConnections;

	/** Used for any user purpose (mostly debugging) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = LaneConnection)
	FString Label{};

	UPROPERTY(Transient)
	FTransform CashedTransform{};

public:
	URoadSplineComponent* GetOwnedRoadSpline() const { return OwnedRoadSpline.Get(); }
	URoadSplineComponent* GetOwnedRoadSplineChecked() const { check(OwnedRoadSpline.IsValid()); return OwnedRoadSpline.Get(); }
	int GetSectionIndex() const { return SectionIndex; }
	int GetLaneIndex() const { return LaneIndex; }

	const FRoadLane & GetOwnedRoadLane() const;
	FRoadLane& GetOwnedRoadLane();

	virtual bool IsConnectionValid() const;

	virtual bool IsConnected() const;
	//virtual bool ConnectTo(URoadConnection* RoadConnection);
	virtual void DisconnectAll();

	/**
	 * @param Alpha see FRoadLaneSection::EvalLaneROffset(). By default Alpha=0.0
	 */
	virtual const FTransform EvalTransform(double Alpha, ESplineCoordinateSpace::Type Space) const;

	/** Arc-length S of the lane end this connection sits at (accounts for reversed lanes).
	 *  Shares the S selection logic with EvalTransform(). Requires IsConnectionValid(). */
	virtual double EvalSOffset() const;

	/** Set transform from this connection to all connected URoadConnection */
	virtual void SetTransformToOuter();

	/** Moves the lane endpoint by adjusting the owning spline's start or end control point.
	 *  Only valid when this connection is at the spline's very start or end; mid-spline
	 *  connections cannot be moved without solving for new tangents (not yet implemented).
	 *  The resulting transform may differ from the requested one due to spline constraints. */
	virtual bool SetTransform(const FTransform& Transform, bool bUpdateSpline, ESplineCoordinateSpace::Type Space);

	virtual bool CanTransform() const;

	bool IsSuccessorConnection() const;
	inline bool IsRoadSuccessorConnection() const;
	inline bool IsRoadPredecessorConnection() const;

	/** Returns Guid, regenerating it with FGuid::NewGuid() at most once per engine frame (GuidFrameCounter dedup). */
	const FGuid& GetAndUpdateGuid();

	const FGuid& GetGuid() const { return Guid; }

public:
	//virtual bool Modify(bool bAlwaysMarkDirty = true) override;
	virtual void BeginDestroy() override;
	virtual void Serialize(FArchive& Ar) override;
	virtual void PostEditImport() override;
	virtual void PreDuplicate(FObjectDuplicationParameters& DupParams) override;

	virtual void ExportCustomProperties(FOutputDevice& Out, uint32 Indent) override;
	virtual void ImportCustomProperties(const TCHAR* SourceText, FFeedbackContext* Warn) override;

private:
	mutable int32 TransformMagic = 0;

	/** Back-pointer to the owning spline. Set by FRoadLayout::UpdateLayout(); do not write directly. */
	UPROPERTY(VisibleAnywhere, Category = LaneConnection, Transient)
	TWeakObjectPtr<URoadSplineComponent> OwnedRoadSpline;

	/** Index into URoadSplineComponent::RoadLayout.Sections[]. Set by FRoadLayout::UpdateLayout(); do not write directly. */
	UPROPERTY(VisibleAnywhere, Category = LaneConnection, Transient)
	int SectionIndex = INDEX_NONE;

	/** Lane index (signed, 0 = invalid). Set by FRoadLayout::UpdateLayout(); do not write directly. */
	UPROPERTY(VisibleAnywhere, Category = LaneConnection, Transient)
	int LaneIndex = MetaRoad::ZeroLaneIndex;

	/**
	 * Stable identity Guid used to re-link connections after copy/paste and duplication.
	 * Refreshed by GetAndUpdateGuid() (once per frame). NOT marked Transient so that it survives
	 * T3D serialization — the T3D copy carries this value, which EndCopySplineTransaction matches
	 * against URoadConnection::LaneConnectionGuid to restore links in the pasted copy.
	 */
	UPROPERTY()
	FGuid Guid{};

	/** GFrameCounter value at the last GetAndUpdateGuid() call; prevents multiple Guid changes per duplication frame. */
	UPROPERTY()
	uint64 GuidFrameCounter;
};


