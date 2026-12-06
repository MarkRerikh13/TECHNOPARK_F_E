/*
* Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
* Email: ivzhuk7@gmail.com
*/


#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#include "GameFramework/Actor.h"
#include "Engine/Scene.h"
#include "RoadSnapshot.h"
#include "RoadLandscape.h"

#include "MetaRoadActor.generated.h"

class ALandscape;

/**
 * AMetaRoad
 */
UCLASS(Blueprintable, PrioritizeCategories = ("Meta Road"), HideCategories = (Physics, Navigation, Collision, HLOD, Mobile, RayTracing, Input, Networking, Replication))
class METAROAD_API AMetaRoad : public AActor
{
	GENERATED_UCLASS_BODY()

public:

	/** If true, the previously generated actor and its disk assets are destroyed before each new generation. */
	UPROPERTY(EditAnywhere, Category = "Meta Road", meta = (DisplayName = "Replace on Regenerate"))
	bool bReplaceOnRegenerate = true;

#if WITH_EDITORONLY_DATA
	/**
	 * Reference to the actor produced by the last TriangulateRoadTool Accept. Updated automatically.
	 *
	 * EDITOR-ONLY BECAUSE WORLD PARTITION READS HARD ACTOR REFERENCES, and this one is a bake bookkeeping
	 * note, not runtime data. WP gathers every non-editor-only hard reference into the actor's
	 * FWorldPartitionActorDesc and then requires the two ends to agree on bIsSpatiallyLoaded, forcing BOTH
	 * to always-loaded when they do not (Engine WorldPartitionStreamingGeneration.cpp, IsReferenceGridPlacementValid
	 * -> SetForcedNonSpatiallyLoaded). Editor-only references are exempted (IsEditorOnlyReference), so the
	 * gate on this property is what keeps a baked road streaming — see AMetaRoad::Landscape, which is the
	 * reference that actually triggered it.
	 */
	UPROPERTY(VisibleInstanceOnly, Category = "Meta Road")
	TObjectPtr<AActor> LastGeneratedActor = nullptr;
#endif

	/** Snapshot of the generated road (lane polylines, outer contours, optional landscape mesh), one scope
	 *  per SubGroup. Committed by the build pipeline (live preview / bake / the Details "Update" button);
	 *  bStale is raised by MetaRoad::MarkRoadDirty on any road edit. See RoadSnapshot.h. */
	UPROPERTY()
	FRoadSnapshot RoadSnapshot;

	/**
	 * This road is read by PCG.
	 *
	 * What it actually controls is the SURFACE — the triangulation inside the snapshot's base-mesh channel.
	 * PCG is the only consumer that needs it: `Get Road Surface` samples over it, and `Project To Road` takes
	 * exact heights from it. Without it a point where NO LANE covers the ground (the middle of a junction, a
	 * wide fill) falls back to the nearest lane's edge and can land well below the road, which reads as the
	 * road data being ignored.
	 *
	 * It does NOT control the vertex pool, which is always captured: the contours and the lane borders are
	 * index chains into it, and they answer to no flag (`FRoadProjector::DistanceToEdge` is reachable from
	 * Blueprint on any road). So switching this off costs the surface, roughly 180 KB per actor at Target
	 * Edge Length 100, of a 315 KB channel — not the whole channel.
	 *
	 * ON by default because the failure above is silent and the switch is not discoverable from it. Turn it
	 * OFF on roads nothing scatters over; note the cost grows with the SQUARE of 1/Target Edge Length, so a
	 * mesh twice as fine costs four times as much for the same road.
	 *
	 * The landscape fit forces the channel on regardless of this flag when Landscape Fit Mode is Generated
	 * Mesh: that fit IS a mask over the base mesh, so honouring a false here would silently produce no
	 * imprint at all.
	 */
	UPROPERTY(EditAnywhere, Category = "Snapshot", meta = (DisplayName = "Use With PCG"))
	bool bUseWithPCG = true;

	/**
	 * This road contributes to the ZoneGraph build.
	 *
	 * Purely a gate on the EXPORT — `FZoneGraphBuilder::Build` skips a road with this off. It does NOT affect
	 * what the snapshot captures, and deliberately so: ZoneGraph reads the lane polylines and the contours,
	 * both of which every snapshot carries anyway. There is nothing to save by switching it off except the
	 * zones themselves.
	 *
	 * Use it for roads that should not carry traffic — a service yard, a decorative path, a road authored for
	 * its geometry alone.
	 */
	UPROPERTY(EditAnywhere, Category = "Snapshot", meta = (DisplayName = "Use With ZoneGraph"))
	bool bUseWithZoneGraph = true;

	/**
	 * How much of the snapshot ships in a cooked build.
	 *
	 * It is DERIVED data that cannot be rebuilt in a packaged game, so what ships is a choice: keep the base
	 * mesh only where a runtime consumer needs exact heights off a lane, since it is by far the largest part.
	 * Editor-only itself — the setting is consumed at save time and has nothing to say at runtime.
	 */
	UPROPERTY(EditAnywhere, Category = "Snapshot", meta = (DisplayName = "Cook Mode"))
	ERoadSnapshotCookMode SnapshotCookMode = ERoadSnapshotCookMode::Full;

	/**
	 * Whether the base mesh is SAVED with the level or rebuilt each editor session.
	 *
	 * Transient trades disk for a rebuild: it keeps tens of megabytes of derived data out of the .umap and
	 * out of source control, at the cost of a road that loads with no surface — and therefore, since contours
	 * and lane borders index into that surface, with no contours or borders either. The out-of-date roads
	 * notice in the viewport lists them, so the rebuild is one button away rather than a mystery.
	 *
	 * IGNORED while this road fits a landscape from its generated mesh — see GetEffectiveSurfaceStorage(),
	 * which is what the save path reads.
	 */
	UPROPERTY(EditAnywhere, Category = "Snapshot", meta = (DisplayName = "Surface Storage"))
	ERoadSurfaceStorage SurfaceStorage = ERoadSurfaceStorage::Persistent;

	/**
	 * SurfaceStorage as the SAVE PATH applies it: Persistent whenever dropping the mesh would destroy work the
	 * user has already done, whatever the property says.
	 *
	 * ONE combination forces it, and it is not a preference — it is a contradiction. GeneratedMesh landscape
	 * fitting is DEFINED on the base mesh (the fit is a kept-triangle mask plus a per-vertex offset over it,
	 * resolved as BaseZLocal(VID) - VertexOffset[VID]), so a transient road loads with no fit at all, while
	 * LandscapeImprint — the record of what this actor already wrote into the edit layer — is a separate
	 * property and survives. The landscape subsystem then sees an actor with an imprint and no source, which is
	 * precisely its signature for "this road was DELETED, erase its region", and the terrain flattening is
	 * silently undone — typically on the next edit of some OTHER road, so the cause and the effect are not even
	 * in the same session.
	 *
	 * Excluding just the fit from the strip is not an option: without the pool it indexes, the fit is empty by
	 * construction and IsConsistent() enforces that. So the honest resolution is that the two settings cannot
	 * both apply, and the one that costs disk wins over the one that costs the user's terraforming.
	 */
	ERoadSurfaceStorage GetEffectiveSurfaceStorage() const
	{
		// IsNull(), not Get(): the question is whether the user ASSIGNED a landscape, which decides whether
		// there is an imprint to lose. Whether that landscape happens to be resident right now is a
		// different question, and answering it here would make the save path depend on streaming state.
		return (LandscapeFitMode == ERoadLandscapeFitMode::GeneratedMesh && !Landscape.IsNull())
			? ERoadSurfaceStorage::Persistent
			: SurfaceStorage;
	}

	/**
	 * Monotonic change token for the AUTHORING data, bumped by MetaRoad::MarkRoadDirty on every road edit.
	 * Distinct from FRoadSnapshot::Revision, which only moves when a build COMMITS.
	 *
	 * It exists because consumers outside the mesh pipeline (PCG first of all) need to know that the road
	 * changed, and there is nothing else to ask: hashing the layout the obvious way does not work — the same
	 * trap meta.road.BuildFingerprint documents, where the `inputs` column hashes the spline clones and is
	 * blind to lane widths, ROffset curves and attribute keys, i.e. to exactly the edits a consumer cares
	 * about. One counter in the single invalidation funnel is both cheaper and strictly more correct.
	 *
	 * Written WITHOUT Modify()/MarkPackageDirty, like RoadSnapshot::bStale next to it — this fires per input
	 * frame during a drag and merely previewing must not flag the level for save. A consequence worth keeping:
	 * undo does not roll it back, so it only ever grows. That is the safe direction — an undone edit reads as
	 * "changed again" and consumers rebuild, rather than silently matching a stale cached value.
	 */
	UPROPERTY()
	uint32 AuthoringRevision = 0;

	// --- Landscape ---------------------------------------------------------------------------------------
	// The AUTHORITATIVE landscape configuration: target landscape, fit mode and the seven value defaults.
	// URoadSplineComponent / UMagneticSplineComponent re-declare the seven values as per-component
	// overrides (bOverrideLandscapeX pairs); resolution = actor default, unless overridden, unless the
	// per-S Landscape lane attribute replaces it. Pro feature: in the Free edition these fields are inert
	// (and hidden by the actor's details customization).

	/** What the landscape is deformed to fit: per-component analytic splines (live), or the generated
	 *  road mesh from the road snapshot (exact; updates when the snapshot commits). */
	UPROPERTY(EditAnywhere, Category = Landscape, meta = (DisplayName = "Fit Mode"))
	ERoadLandscapeFitMode LandscapeFitMode = ERoadLandscapeFitMode::Splines;

	/**
	 * The landscape this road deforms. None = the road does not touch any landscape.
	 *
	 * SOFT, AND THAT IS WHAT KEEPS THE ROAD STREAMING UNDER WORLD PARTITION. A hard TObjectPtr here lands in
	 * the actor's FWorldPartitionActorDesc references (ActorReferencesUtils gathers every non-editor-only
	 * UObject reference), and WP then requires both ends to agree on bIsSpatiallyLoaded — ALandscape is
	 * hard-coded non-spatially-loaded (it cannot be changed: CanChangeIsSpatiallyLoadedFlag returns false),
	 * so the grid-placement fixup forced the ROAD to always-loaded too, and its _Gen actor after it. Every
	 * landscape-fitted road in a streamed world was therefore resident for the whole session, for one
	 * pointer that only the editor ever dereferences. A soft pointer is not gathered at all: the reference
	 * collector saves, and FArchiveUObject::SerializeSoftObjectPtr writes only the path on a saving archive.
	 *
	 * Migration is free — the engine converts an old ObjectProperty tag into a soft path on load
	 * (FSoftObjectProperty::ConvertFromType, NAME_ObjectProperty branch) — so existing levels keep their
	 * assignment with no redirect and no custom version.
	 *
	 * Read it with .Get() (the target is an always-loaded actor, so in a live world it resolves) and test
	 * assignment with IsNull() — "the user picked a landscape" is a different question from "it is loaded".
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = Landscape)
	TSoftObjectPtr<ALandscape> Landscape;

#if WITH_EDITORONLY_DATA
	/** Where this actor last wrote into the landscape edit layer — what an incremental update must clear
	 *  before redrawing. See FRoadLandscapeImprint.
	 *
	 *  NonTransactional on purpose: it describes what is ACTUALLY in the edit layer, and undo does not roll
	 *  the layer back. Letting it undo would desynchronise the record from the terrain it describes. */
	UPROPERTY(NonTransactional)
	FRoadLandscapeImprint LandscapeImprint;
#endif

	/**
	 *  Height blending algorithm in case of intersection of two or more roads.
	 */
	UPROPERTY(EditAnywhere, Category = Landscape)
	ERoadLandscapeBlendMode LandscapeBlendMode = ERoadLandscapeBlendMode::Default;

	/**
	 * Name of blend layer to paint when applying the road to the landscape.
	 * If "none", no layer is painted.
	 */
	UPROPERTY(EditAnywhere, Category = Landscape)
	FName LandscapeLayerName;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = Landscape, meta = (UIMin = 0, ClampMin = 0, UIMax = 1, ClampMax = 1))
	float LandscapeLayerFactor = 1.0;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = Landscape, meta = (UIMin = 0, ClampMin = 0))
	float LandscapeSideFalloff = 1000;

	/** Signed [cm]: positive widens the flattened band outward from the outermost lane edges, NEGATIVE narrows
	 *  it inward. Deliberately unclamped (UIMin/UIMax only bound the slider) — past half the road width the two
	 *  edges would cross, so the raster collapses the band to the centreline instead of inverting it.
	 *  Negative values are unsupported in Generated Mesh fit mode (treated as 0 — the mesh cannot be eroded). */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = Landscape, meta = (UIMin = -1000, UIMax = 1000))
	float LandscapeSideOffset = 0;

	/** Sampling step / chord cap for the analytic Splines fit [cm]. Unused in Generated Mesh fit mode
	 *  (the mesh tessellation is given by the build). */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = Landscape, meta = (UIMin = 0, ClampMin = 0))
	float LandscapeResolution = 512;

	// Z Offset
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = Landscape, meta = (UIMin = 0, ClampMin = 0))
	double LandscapeOffset = 50;

	/** The seven value defaults as one struct — the base every per-component override applies on top of. */
	FRoadLandscapeSettings GetLandscapeDefaults() const
	{
		FRoadLandscapeSettings Settings;
		Settings.BlendMode = LandscapeBlendMode;
		Settings.LayerName = LandscapeLayerName;
		Settings.LayerFactor = LandscapeLayerFactor;
		Settings.SideFalloff = LandscapeSideFalloff;
		Settings.SideOffset = LandscapeSideOffset;
		Settings.Resolution = LandscapeResolution;
		Settings.HeightOffset = LandscapeOffset;
		return Settings;
	}

	/** Per-actor road-mesh build settings (a UMetaRoadBuildSettings — typed as UObject because that class
	 *  lives in MetaRoadMeshBuild, which depends on this module). NO LONGER editor-only (stage A3):
	 *  the settings class went runtime with the build core, so they serialize into a cooked build too —
	 *  which is what lets a runtime rebuild honour what the road was authored with. Edited in this
	 *  actor's Details. */
	UPROPERTY(EditAnywhere, Instanced, Category = "Meta Road", meta = (DisplayName = "Build Settings"))
	TObjectPtr<UObject> BuildSettings;

	/**
	 * This road was CREATED AT RUNTIME (by game code / a Blueprint), not authored in the editor — the
	 * provenance a runtime build checks before it may commit a snapshot onto this actor.
	 *
	 * THE RULE IT SERVES: an editor-authored road's snapshot is stored USER DATA, and a packaged game cannot
	 * reproduce it — editor-only features, 8 of 12 attribute types and the zone-type materials simply are not
	 * there to rebuild from, so a runtime rebuild of such a road would produce a DIFFERENT, poorer surface and
	 * overwrite the real one. Refusing per actor is what lets one runtime host build a mixed set safely.
	 *
	 * TRANSIENT on purpose, and that is the guarantee rather than a saving: a level-placed road cannot carry
	 * it however the level was edited, so the protection cannot be lost to a stray property write. Set it via
	 * MarkAsRuntimeAuthored() right after spawning (UMetaRoadRuntimeBuildHost::SpawnRuntimeRoad does).
	 */
	UPROPERTY(Transient, BlueprintReadOnly, Category = "Meta Road")
	bool bRuntimeAuthored = false;

	/** Declare this actor a runtime-created road — see bRuntimeAuthored. Call once, after spawning and
	 *  before building; a road that skips it builds fine but commits no snapshot. */
	UFUNCTION(BlueprintCallable, Category = "Meta Road")
	void MarkAsRuntimeAuthored() { bRuntimeAuthored = true; }

#if WITH_EDITOR
	/** Move every URoadSplineComponent's local origin to the center of the combined bounding box,
	 *  shifting spline control points so world-space geometry is unchanged. */
	UFUNCTION(BlueprintCallable, CallInEditor, Category = "Meta Road", meta = (DisplayName = "Center Spline Origins"))
	void CenterSplineOrigins();

	/** Actor-level end of the invalidation contract: an edit to the road actor's own state rebuilds
	 *  everything generated from it, exactly like an edit to one of its components. The components
	 *  invalidate themselves (see MetaRoad::MarkRoadDirty), so this covers only the actor's properties. */
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
#endif

	virtual void Serialize(FArchive& Ar) override;
	virtual void PostLoad() override;
	virtual void PostDuplicate(bool bDuplicateForPIE) override;
};
