/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "UObject/Interface.h"
#include "Components/RoadComponent.h"          // IRoadComponent — the base contract (SubGroup)
#include "MetaRoadTypes.h"          // FRoadZone (surface-polygon zone) + TInstancedStruct
#include "Components/RoadSplineComponent.h"    // FRoadPosition (feature-line vertices; base of FMark/FCurbRoadPosition)
#include "RoadCurbCut.h"            // FRoadCurbCutPlacement (curb cuts carried on a fill's boundary ring)
#include "Attributes/RoadLaneAttributeMark.h" // ERoadLaneMarkProfile + FRoadLaneMarkProfile (FRoadMarkData)
#include "RoadFeature.generated.h"

class URoadCurbProfile;
class URoadMarkProfile;
class UMaterialInterface;
class URoadSplineComponent;

/**
 * One magnetized span of a producer's boundary/line: the index range [StartIndex, EndIndex] into the owning Vertices
 * array. Those Vertices are only an APPROXIMATION of the target (a Hermite tangent fit); the editor-side mesh build
 * uses them as a QUERY to find the real arrangement path underneath (MetaRoad::ArrangementMatch) and follows that
 * instead — which is what picks up the curb-cut / crossing vertices created during triangulation. No path found =>
 * the Vertices are used as-is.
 *
 * The span carries no target identity on purpose: matching is geometric, so it needs no runtime->editor mapping and
 * works against any geometry in the arrangement rather than road lanes only.
 */
USTRUCT()
struct METAROAD_API FMagneticSpan
{
	GENERATED_BODY()

	UPROPERTY()
	int32 StartIndex = 0;

	UPROPERTY()
	int32 EndIndex = 0;
};

/**
 * One inner contour of a fill: world space, ring order, NO closing duplicate -- exactly the convention
 * FRoadPolygonData::Vertices uses.
 *
 * A wrapper struct rather than a bare TArray<TArray<FVector>> because UHT rejects nested containers, and this has
 * to stay reflected: FRoadPolygonData crosses the Blueprint boundary through IRoadFeatureInterface::ReceiveGeneratePolygons.
 */
USTRUCT(BlueprintType)
struct FRoadPolygonRing
{
	GENERATED_BODY()

	/** In World space */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadPolygonData)
	TArray<FVector> Vertices{};
};

/** Polygon data for prcedure generation (a filled surface region contributed by a component). */
USTRUCT(BlueprintType)
struct FRoadPolygonData
{
	GENERATED_BODY()

	/** In World space */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadPolygonData)
	TArray<FVector> Vertices{};

	/**
	 * Inner contours carved out of Vertices (world space, same winding-agnostic ring convention). Empty => a solid
	 * fill, bit for bit as before.
	 *
	 * A SEPARATE array and not more entries in Vertices, on purpose: VertexHeights is 1:1 with Vertices,
	 * MagneticSpans index into it, and CurbCuts are arc-length offsets ALONG it. All three are properties of the
	 * OUTER ring only and would be silently corrupted by appending hole vertices to it.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadPolygonData)
	TArray<FRoadPolygonRing> Holes{};

	/** Optional per-vertex surface height [cm], 1:1 with Vertices. Empty => flat zone DefaultHeight (today's
	 *  behaviour). Consumed by FProceduralPolygon_Simple to ramp a sidewalk fill between per-node heights. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadPolygonData)
	TArray<double> VertexHeights{};

	/** Magnetized boundary spans (index ranges into Vertices) that should reuse road-lane arrangement geometry
	 *  instead of the sampled Vertices. Empty => the whole ring is triangulated from Vertices as today. */
	UPROPERTY()
	TArray<FMagneticSpan> MagneticSpans;

	/** Curb cuts placed on this fill's boundary ring, by arc length along Vertices. The producer has already
	 *  baked them into VertexHeights (so the curb follows); these drive the INTERIOR ramp and the extra
	 *  arrangement geometry it needs. Empty => no cuts (today's behaviour, bit for bit). */
	UPROPERTY()
	TArray<FRoadCurbCutPlacement> CurbCuts;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadPolygonData)
	TInstancedStruct<FRoadZone> RoadZone{};

	/** UV placement of this fill (angle / density multiplier / world shift) — see FRoadTextureTransform. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadPolygonData)
	FRoadTextureTransform Texture;

	/**
	 * How deeply this fill takes part in the road body -- see ERoadSurfaceMode.
	 *
	 * THIS FIELD IS TRANSPORT, NOT STORAGE. FRoadPolygonData is built fresh by GeneratePolygons on every build
	 * and is never serialized, so there is nothing here to migrate; the persistent value lives on the producer
	 * (UCrosswalkComponent::SurfaceMode, UMarkSplineComponent::SurfaceMode,
	 * FRoadLaneAttributePolygonValue::SurfaceMode) and is copied in.
	 *
	 * Surface by default because the default has to be the one that is safe when a producer says nothing: a
	 * Blueprint fill, or USidewalkSplineComponent's, IS the ground it covers. Defaulting the struct to Overlay
	 * would take a sidewalk spline's surface -- heights, curb cuts and all -- out of the road in silence.
	 * Each native producer of a marking sets this explicitly instead.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadPolygonData)
	ERoadSurfaceMode SurfaceMode = ERoadSurfaceMode::Surface;
};

/**
 * Mark-profile selection, lifted from FRoadLaneMark: pick a preset URoadMarkProfile asset (Profile) or an inline
 * custom FRoadLaneMarkProfile (CustomProfile), with an optional material override. GetProfile() resolves the
 * active TInstancedStruct<FRoadLaneMarkProfile> (the preset asset's LaneMarkProfiles or the custom one). Used by
 * UMarkSplineComponent (base + per-node override) and by FRoadFeatureMark (the spline mark-stripe contribution).
 */
USTRUCT(BlueprintType)
struct METAROAD_API FRoadMarkData
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = MarkProfile)
	ERoadLaneMarkProfile ProfileSource = ERoadLaneMarkProfile::UsePreset;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = MarkProfile, meta = (EditCondition = "ProfileSource == ERoadLaneMarkProfile::UsePreset", EditConditionHides))
	TSoftObjectPtr<class URoadMarkProfile> Profile;

	UPROPERTY(EditAnywhere, Category = MarkProfile, meta = (InlineEditConditionToggle))
	bool bOverrideMaterial = false;

	/** Override default material from profile */
	UPROPERTY(EditAnywhere, Category = MarkProfile, meta = (EditCondition = "ProfileSource == ERoadLaneMarkProfile::UsePreset && bOverrideMaterial", EditConditionHides))
	TObjectPtr<UMaterialInterface> OverrideMaterial = nullptr;

	/**
	 * Use a custom profile if ProfileSource = ERoadLaneMarkProfile::UseCustom.
	 * ATTENTION BUG: If this option is disabled in UI, just reselect the item. This is a UE bug. Hope it will be fixed in future versions of UE
	 */
	UPROPERTY(EditAnywhere, Category = MarkProfile, Meta = (ExcludeBaseStruct, EditCondition = "ProfileSource == ERoadLaneMarkProfile::UseCustom", EditConditionHides))
	TInstancedStruct<FRoadLaneMarkProfile> CustomProfile;

	/** Resolve the active profile: the preset asset's LaneMarkProfiles (LoadSynchronous on the game thread, .Get()
	 *  off-thread) when ProfileSource==UsePreset, else the inline CustomProfile. Mirrors FRoadLaneMark::GetProfile(). */
	const TInstancedStruct<FRoadLaneMarkProfile>& GetProfile() const;
	TInstancedStruct<FRoadLaneMarkProfile>& GetProfile();
};

/**
 * FRoadFeature — polymorphic base for a "feature along a line" contribution (curb sweep, mark stripe, ...).
 * Same idiom as FRoadZone: mesh ops self-select by Feature.GetPtr<Concrete>(). Concrete types add profile data.
 */
USTRUCT(BlueprintType, Blueprintable)
struct METAROAD_API FRoadFeature
{
	GENERATED_BODY()

	virtual ~FRoadFeature() {}
};

/** A curb swept along a boundary line: a URoadCurbProfile with optional material override + orientation flip. */
USTRUCT(BlueprintType, Blueprintable)
struct METAROAD_API FRoadFeatureCurb : public FRoadFeature
{
	GENERATED_BODY()

	/** Soft ref resolved on the game thread by FCurbsOp::PreloadProfiles (worker gather copies it unresolved). */
	UPROPERTY()
	TSoftObjectPtr<URoadCurbProfile> CurbProfile;

	UPROPERTY()
	bool bOverrideMaterial = false;

	UPROPERTY()
	TObjectPtr<UMaterialInterface> OverrideMaterial = nullptr;

	/** Inside/outside orientation override, applied as Algo::Reverse on top of the producer's winding normalization. */
	UPROPERTY()
	bool bFlip = false;
};

/** A road marking (mark stripe) swept along a spline: the FRoadMarkData profile selection + optional Z lift. */
USTRUCT(BlueprintType, Blueprintable)
struct METAROAD_API FRoadFeatureMark : public FRoadFeature
{
	GENERATED_BODY()

	/** Mark profile selection; GetProfile() resolves the drawn FRoadLaneMarkProfile (preset asset or inline custom). */
	UPROPERTY()
	FRoadMarkData Mark;

	/** Z lift of the stripe [cm]; 0 => the op's default MarkOffset. */
	UPROPERTY()
	double MarkOffset = 0.0;
};

/**
 * How a feature line (curb / mark) relates to the base mesh -- the three mutually-exclusive ways its swept
 * centerline is placed. See the "hug spectrum" in the plugin CLAUDE.md. Replaces the old bMagnetized/bWeldToSurface
 * bool pair (which could express invalid combinations). FRoadFeatureLine is transient build data, never serialized,
 * so this enum needs no migration.
 */
UENUM()
enum class EFeatureHugMode : uint8
{
	/** Sweep the producer's OWN authored vertices, draping only Z onto the surface (height-only hug). The default
	 *  and the fallback when a weld/magnetize path can't be built. */
	Drape,

	/** Match the line's approximation against PRE-EXISTING arrangement geometry (a lane edge it tracks) and sweep
	 *  that real path -- inserts NOTHING (a near-duplicate insert would strand slivers). Open lines only. */
	Magnetize,

	/** INSERT this line's own 2D segments into the arrangement as constrained edges (GID = GUIFlags::CenterLine:
	 *  walkable for the matcher, not a surface boundary, so no fill), then sweep the exact recovered VID chain -- so
	 *  the mark/curb follows the mesh EXACTLY, through every crossing vertex. This line is authoritative geometry. */
	Weld,
};

/**
 * FRoadFeatureLine — one profile-follows-spline contribution: a world-space polyline + a polymorphic feature
 * payload. Gathered from components alongside FRoadPolygonData and consumed directly by the sweep ops
 * (FCurbsOp / FMarksOp) — it is NOT run through the 2D triangulation arrangement.
 */
USTRUCT(BlueprintType)
struct METAROAD_API FRoadFeatureLine
{
	GENERATED_BODY()

	/** World-space polyline. FRoadPosition (Location + up-Quat + SOffset) slice-upcasts to FCurb/FMarkRoadPosition. */
	UPROPERTY()
	TArray<FRoadPosition> Vertices;

	/** Closed ring (sweep wraps the seam) vs open run (free endpoints, stitchable in the op's feature arrangement). */
	UPROPERTY()
	bool bClosed = false;

	/** Optional per-vertex height [cm] (1:1 with Vertices); the curb top tracks the sidewalk surface height. Empty = flat. */
	UPROPERTY()
	TArray<double> VertexHeights;

	/** How this line's swept centerline is placed relative to the base mesh (Drape / Magnetize / Weld). A feature
	 *  line is a WHOLE unit -- the producers split runs at mode changes -- so unlike FRoadPolygonData there is no
	 *  span list here (a span would always be [0, Num-1]). Weld/Magnetize apply only to OPEN lines (the matcher /
	 *  recovery needs distinct endpoints); a closed line effectively drapes. */
	UPROPERTY()
	EFeatureHugMode HugMode = EFeatureHugMode::Drape;

	/** Polymorphic feature payload; ops route by Feature.GetPtr<Concrete>(). */
	UPROPERTY()
	TInstancedStruct<FRoadFeature> Feature;
};


UINTERFACE(MinimalAPI, Blueprintable)
class URoadFeatureInterface : public URoadComponent
{
    GENERATED_BODY()
};

/**
 * A component implementing this interface contributes to procedural road-mesh generation: filled surface
 * polygons (GeneratePolygons) and/or profile-follows-spline feature lines (GenerateFeatureLines).
 *
 * Derives from IRoadComponent, so a feature IS a road component and carries a SubGroup: one
 * GetComponentsByInterface(URoadComponent::StaticClass()) query gathers road splines and features alike.
 */
class METAROAD_API IRoadFeatureInterface : public IRoadComponent
{
    GENERATED_BODY()

public:

	virtual bool GeneratePolygons(TArray<FRoadPolygonData>& OutPolygons) const
	{
		return ReceiveGeneratePolygons(OutPolygons);
	}

	UFUNCTION(BlueprintCallable, BlueprintImplementableEvent, Category = "Road Polygon", meta = (DisplayName = "GeneratePolygons"))
	bool ReceiveGeneratePolygons(TArray<FRoadPolygonData>& OutPolygons) const;

	/**
	 * Feature lines (curb sweeps, mark stripes) that follow the component's spline. Default: none. Gathered on a
	 * WORKER thread alongside GeneratePolygons — copy soft profile refs only, never LoadSynchronous / mutate
	 * metadata here (guard per-node reads with IsValidIndex).
	 */
	virtual void GenerateFeatureLines(TArray<FRoadFeatureLine>& OutLines) const {}
};
