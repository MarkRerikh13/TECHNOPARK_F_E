/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "RoadLandscape.generated.h"

/**
 * Landscape configuration shared by everything that can deform a landscape.
 *
 * Lives in its own header (rather than in RoadSplineComponent.h, where it started) so
 * UMagneticSplineComponent and AMetaRoad can declare their Landscape categories without pulling in
 * the whole road component. The AUTHORITATIVE configuration lives on AMetaRoad (fit mode + target
 * landscape + the seven value defaults); the two spline component types re-declare the seven value
 * fields as per-component OVERRIDES (bOverrideLandscapeX + value pairs — a UPROPERTY cannot be
 * shared through an interface, and the field names are kept so existing serialized values survive).
 */

/**
 *  Height blending algorithm in case of intersection of two or more splines
 */
UENUM(BlueprintType)
enum class ERoadLandscapeBlendMode : uint8
{
	Default,
	Maximum, // Lower priority: applied first; Legacy splines overwrite its pixels. At the intersection of one or more road splines, the maximum height will be selected.
	Legacy   // Higher priority: applied last; always wins over Maximum at overlapping pixels. Just like standard spline blending in UE landscape (see ELandscapeBlendMode::LSBM_AlphaBlend).
};

/**
 * What geometry the landscape is deformed to fit (AMetaRoad::LandscapeFitMode).
 */
UENUM(BlueprintType)
enum class ERoadLandscapeFitMode : uint8
{
	/** Per-component analytic fitting (the classic behaviour): a ribbon derived from each road
	 *  spline's lane layout, plus a filled area for each closed magnetic spline loop. Updates live
	 *  while editing. */
	Splines,

	/** Fit the landscape to the GENERATED road mesh (the base surface stored in the road snapshot,
	 *  AMetaRoad::RoadSnapshot). Exact — junction seams, edge profiles and ground-snapped heights
	 *  all match the real mesh. Updates when the snapshot commits (preview rebuild completion, bake,
	 *  or the Details "Update" button), not per edit. */
	GeneratedMesh,
};

/**
 * The seven landscape value settings, resolved (actor defaults + per-component overrides + the
 * per-S Landscape lane attribute where applicable). Plain struct — the reflected fields live on
 * AMetaRoad (defaults) and on the components (overrides).
 */
struct FRoadLandscapeSettings
{
	ERoadLandscapeBlendMode BlendMode = ERoadLandscapeBlendMode::Default;
	FName  LayerName;
	float  LayerFactor  = 1.0f;
	float  SideFalloff  = 1000.0f;
	float  SideOffset   = 0.0f;
	float  Resolution   = 512.0f;
	double HeightOffset = 50.0;
};

/**
 * Where an AMetaRoad last WROTE into a landscape edit layer — the region an incremental update has to
 * clear before redrawing, so a road that moved (or was deleted) does not leave its old imprint behind.
 *
 * Serialized, deliberately: deleting a road a week later, in a fresh editor session, must still erase
 * the terrain it flattened. Written only by UMetaRoadLandscapeSubsystem at the end of a successful
 * update, as a plain write (no Modify / MarkPackageDirty) — the same discipline the road-snapshot
 * commit follows, so a live preview never flags the level for saving.
 */
USTRUCT()
struct FRoadLandscapeImprint
{
	GENERATED_BODY()

#if WITH_EDITORONLY_DATA
	/** The landscape actually written into. Soft, and stored separately from AMetaRoad::Landscape: after
	 *  the pointer is re-targeted, the OLD landscape still needs its imprint erased. */
	UPROPERTY()
	TSoftObjectPtr<class ALandscape> Landscape;

	/** World AABB per contributed source, each already expanded by the falloff that was in force when it
	 *  was written. Splines fit: one per landscape-capable component. GeneratedMesh fit: one per scope. */
	UPROPERTY()
	TArray<FBox> SourceBounds;

	/** False = "we do not know where this actor's imprint is" — forces one full rebuild of the layer.
	 *  Set on packages saved before the imprint existed, and by the Details "Rebuild" button. */
	UPROPERTY()
	bool bValid = false;
#endif
};
