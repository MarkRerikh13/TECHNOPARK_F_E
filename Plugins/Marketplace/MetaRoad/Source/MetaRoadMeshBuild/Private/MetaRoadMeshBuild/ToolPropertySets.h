/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "MetaRoadMeshBuild/MetaRoadBuildSettingsBase.h"
#include "MetaRoadTypes.h" // FRoadZoneType (was pulled transitively via the old tool header)
#include "MetaRoadMeshBuild/RoadSurfaceDensity.h" // ESurfaceDensityMode
#include "MetaRoadMeshBuild/RoadBuildSettings.h" // ERoadOverlapStrategy
#include "RoadSurfaceNoise.h" // FRoadSurfaceNoiseField
#include "PhysicsEngine/BodyInstance.h"
#include "ToolPropertySets.generated.h"

// ===================== Triangulation properties (base op) =====================

UENUM(BlueprintType)
enum class ECreateRoadObjectType : uint8
{
	StaticMesh = 0,
	DynamicMesh = 1
};

//~ ERoadOverlapStrategy moved to MetaRoadMeshBuild/RoadBuildSettings.h (included above) — the build core needs
//~ it and must not depend on this property-set header. Same module, so the /Script path is unchanged.

/**
 * One road's override of a Road Zone Type's materials -- BOTH slots, because a zone type has both.
 *
 * TWO SLOTS AND NOT ONE, and that is the whole reason this struct exists. The override used to be a bare
 * UMaterialInterface repeated on four layer property sets, and the four did not mean the same thing: three
 * of them (surface, overlays, sidewalks) meant the MESH material, the fourth (decals) meant the DECAL
 * material. One key, two answers. A zone that has both a surface and a decal over it needs both, so the flat
 * map could never have been merged into one -- it had to grow the second slot first.
 *
 * It mirrors FRoadZoneTypeDetails (MetaRoadTypes.h), which has had MeshMaterial and DecalMaterial side by
 * side all along: this is the per-road override OF THAT PROFILE, and now it has the same shape as the thing
 * it overrides. A slot left null is not an override -- the zone type's own value stands.
 *
 * Not editor-only, unlike the profile's two slots: zone-type defaults are editor data, so in a cooked build
 * this map is the ONLY source of a zone's materials.
 */
USTRUCT()
struct METAROADMESHBUILD_API FRoadZoneMaterialOverride
{
	GENERATED_BODY()

	/** Replaces FRoadZoneTypeDetails::MeshMaterial for this road: the drive surface, overlays and sidewalks. */
	UPROPERTY(EditAnywhere, Category = Materials)
	TObjectPtr<UMaterialInterface> MeshMaterial = nullptr;

	/** Replaces FRoadZoneTypeDetails::DecalMaterial for this road.
	 *
	 *  IT IS ALSO THE SWITCH. The decals layer builds for a zone only where SOMETHING names a decal material,
	 *  and this is one of the two things that can (the zone type's own DecalMaterial is the other) -- see
	 *  FDecalsOp's HasDecalMaterial. Filling it in turns decal geometry ON for that zone; leaving it null
	 *  leaves the decision to Project Settings. That is why the slot is separate from MeshMaterial rather
	 *  than one field serving both: overriding a zone's asphalt must not conjure a decal over it.
	 */
	UPROPERTY(EditAnywhere, Category = Materials)
	TObjectPtr<UMaterialInterface> DecalMaterial = nullptr;
};

/**
 * Parameters for controlling the spline triangulation
 */
UCLASS()
class METAROADMESHBUILD_API UTriangulateRoadToolProperties
	: public UMetaRoadBuildSettingsBase
{
	GENERATED_BODY()
public:

	UTriangulateRoadToolProperties() {}

#if WITH_EDITOR
	/**
	 * Raises Edge Size Blend Distance to the narrowest transition the quality floor allows, whenever any of the
	 * three sizes changes.
	 *
	 * THE PANEL SHOWS WHAT WILL BE BUILT. The build used to clamp this itself and report the override as a
	 * warning per rebuild -- but the condition is a pure function of three numbers on this one object, with no
	 * geometry in it, so it was knowable the moment the number was typed. A diagnostic that could have been a
	 * constraint is a diagnostic in the wrong place: it repeated once per sub-group, it landed among findings
	 * that ARE about a particular spot on the road, and it described a value the panel went on showing wrongly.
	 *
	 * Enforcing it here makes the wrong state unrepresentable instead, which is why the warning is gone rather
	 * than reworded. The field visibly jumps when you type a value under the floor -- that is the honest
	 * version of what the build was already doing silently.
	 */
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
#endif

	//~ ---------------------------------------------------------------------------------------------------------
	//~ NAMING RULE FOR THIS CLASS: "Edge" means an edge OF THE ROAD -- the kerb, the border of the asphalt. It
	//~ never means an edge of a mesh triangle. The mesh's own resolution is "Triangle Size".
	//~
	//~ That rule is not cosmetic. The two meanings collided once and produced TargetEdgeLength alongside
	//~ EdgeTargetEdgeLength, a pair nobody could read without opening the source. Renamed with property
	//~ redirects in Config/Engine.ini, so existing presets and assets keep their values.
	//~
	//~ AND NO DisplayName WITHOUT A REASON. A label that differs from the identifier is a second name for the
	//~ same thing, and the two drift: the grading warning went out citing "Edge Density Falloff" and "Edge
	//~ Target Edge Length" after both had been renamed, sending the reader to look for fields that no longer
	//~ existed. Rename the property until its generated label reads right, and add a redirect. The two left in
	//~ this file earn it -- "Collision" for the engine-idiomatic BodyInstance member, and a label carrying a
	//~ unit no identifier can spell ("Chord Tolerance (cm2)").
	//~ ---------------------------------------------------------------------------------------------------------

	// Split the road(s) into several components, placing each road section in a separate component.
	UPROPERTY(EditAnywhere, Category = Output, meta = (RebuildAll))
	bool bSplitBySections = false;

	// If the SplitBySections is set, then road sections smaller than the MergeSectionsAreaThreshold will be merged with adjacent ones [m^2].
	UPROPERTY(EditAnywhere, Category = Output, meta = (RebuildAll, EditCondition="bSplitBySections"))
	double MergeSectionsAreaThreshold = 100;

	// How far a sampled road boundary may deviate from the true spline curve before another point is added [cm].
	// Lower = outlines that hug tight curves more closely, at the cost of more vertices.
	UPROPERTY(EditAnywhere, Category = Sampling, meta = (ClampMin = 0.1, ClampMax = 100, RebuildAll))
	double ErrorTolerance = 5.0;

	// The same tolerance for the curved cap at the end of a sidewalk [cm], which is usually authored tighter
	// than the road itself.
	UPROPERTY(EditAnywhere, Category = Sampling, meta = (ClampMin = 0.1, ClampMax = 100, RebuildAll))
	double SidewalkCapErrorTolerance = 2.0;

	// The LONGEST a sampled segment may be [cm]: the spline is subdivided until every piece is at or below this,
	// so a dead-straight lane still gets a point at least this often.
	//
	// It works ALONG the road only -- it shapes the boundary outlines. Filling the surface across the road is
	// Triangle Size, and the two are independent.
	UPROPERTY(EditAnywhere, Category = Sampling, meta = (ClampMin = 0.1, RebuildAll))
	double MaxSegmentLength = 375;

	// Whether the road surface is filled with generated vertices, and how.
	//
	// None - no fill at all: each lane stays a strip of edge-to-edge triangles, exactly as before this setting
	// existed. Nothing can drape, smooth or carry a gutter.
	// Refined (Delaunay) - well-shaped triangles everywhere. The safe choice, and the one to use wherever
	// splines cross.
	// Aligned rows (S-R) - rows running with the road, which reads better on a single spline, but degenerates
	// into thin triangles at junctions and costs about 1.66x the vertices.
	//
	// Triangle Size keeps its value while this is None, so switching off and back on costs nothing.
	UPROPERTY(EditAnywhere, Category = Density, meta = (RebuildAll))
	ESurfaceDensityMode SurfaceDensityMode = ESurfaceDensityMode::None;

	// How big a triangle on the road surface should be [cm] -- the one dial for how dense the mesh is.
	// Smaller = finer mesh, more vertices.
	//
	// Unlike Max Segment Length, which only samples ALONG the road, this applies in every direction: long
	// boundary edges are split down to it too.
	//
	// Triangles come out at or below this size with no angle under 30 degrees, except where the road itself
	// forces one -- two splines crossing at a shallow angle, a marking welded a few centimetres off a lane
	// edge, or a lane tapering to zero width.
	//
	// Beware of pairing a small value with Overlap Strategy = Snap to Ground: draping traces once per vertex
	// on the game thread and will stall the editor on every rebuild.
	UPROPERTY(EditAnywhere, Category = Density, meta = (ClampMin = 50, RebuildAll, EditCondition = "SurfaceDensityMode != ESurfaceDensityMode::None"))
	double TriangleSize = 150.0;

	// Use a FINER triangle size near the edges of the driving surface than in the middle.
	//
	// Off = one size everywhere. On, the mesh is refined where the surface actually bends -- the gutter, the
	// kerb -- and left coarse across the middle of the carriageway. It usually LOWERS the total vertex count,
	// because the middle stops paying for the edge.
	//
	// "Edge" is the border of the DRIVING surface, the same one the gutter uses: the kerb against a sidewalk,
	// or the outer border where there is none. A lane boundary inside the carriageway is not an edge, and
	// neither is a spline end -- the road continues there.
	UPROPERTY(EditAnywhere, Category = Density, meta = (RebuildAll, EditCondition = "SurfaceDensityMode != ESurfaceDensityMode::None"))
	bool bEdgeDensity = false;

	// Triangle size AT the edges [cm]. Below Triangle Size, or the setting does nothing.
	UPROPERTY(EditAnywhere, Category = Density, meta = (ClampMin = 10, RebuildAll, EditCondition = "SurfaceDensityMode != ESurfaceDensityMode::None && bEdgeDensity"))
	double EdgeTriangleSize = 50.0;

	// How far from the edge the fine size relaxes back to Triangle Size [cm].
	//
	// This is the one quality knob of the transition, and it has a hard floor: triangles keep a minimum angle
	// of 30 degrees only while the size is constant, and a SHORTER transition trades away more of that. The
	// build will not go below (Triangle Size - Triangle Size At Edges) / 0.5 -- it widens the transition
	// instead and warns.
	//
	// It spreads BOTH ways from the edge, because distance does. On a road with sidewalks that means the
	// sidewalk beside the kerb is refined too, and the only way to narrow that band is to bring the two sizes
	// closer together.
	UPROPERTY(EditAnywhere, Category = Density, meta = (ClampMin = 10, RebuildAll, EditCondition = "SurfaceDensityMode != ESurfaceDensityMode::None && bEdgeDensity"))
	double EdgeSizeBlendDistance = 300.0;

	// Lower the driving surface towards its edges -- a gutter, so water runs off instead of standing on the lane.
	// Off = flat across the width.
	//
	// This is only the master switch for the road. How deep and how wide is authored per spline by the Cross
	// Section attribute, on the section centre line, so a road can be built with or without the gutter without
	// touching its attributes.
	//
	// It needs interior vertices to bend, so Surface Density Mode must not be None and Triangle Size should sit
	// well below the attribute's Falloff Width -- or set Triangle Size At Edges instead, which buys exactly that
	// without refining the whole road.
	//
	// The edges it finds are those of the merged driveable area of the whole road: a lane boundary in the middle
	// of a junction is not an edge and stays flat, and a spline end is a joint rather than an edge.
	UPROPERTY(EditAnywhere, Category = "Cross Section", meta = (RebuildAll))
	bool bEdgeProfile = false;

	// Off = automatic: the blend radius is the largest Falloff Width found on the contour, which is the width the
	// drop itself reaches and therefore the width over which a handover cannot leave a step. Turn it on only to
	// widen the handover between roads deliberately.
	//
	// A ROW OF ITS OWN, not an InlineEditConditionToggle. That meta only produces the inline checkbox when the
	// gated property's EditCondition is a SIMPLE expression naming this one bool; with a compound condition the
	// engine builds no inline widget AND suppresses the bool's own row, so the value sits permanently greyed
	// out with no way to enable it. The bEdgeDensity / EdgeTriangleSize pair below uses plain rows for the same
	// reason.
	UPROPERTY(EditAnywhere, Category = "Cross Section", meta = (RebuildAll, EditCondition = "bEdgeProfile"))
	bool bOverrideEdgeProfileBlendRadius = false;

	// How far apart two roads' settings blend along the edge [cm]. Raise it to smear the handover between roads
	// meeting in a junction -- it is the lever for a visible step where two roads with different Depth face each
	// other across a gap. Lower it to keep each road's gutter sharply its own.
	//
	// This used to carry "0 = auto" inside the number, which cost all three things that convention costs: the
	// field could not be clamped to its real minimum, the UI could not grey out what depends on it, and a user
	// typing 0 to mean "no smearing at all" got the widest possible smearing instead.
	UPROPERTY(EditAnywhere, Category = "Cross Section", meta = (ClampMin = 1, RebuildAll, EditCondition = "bEdgeProfile && bOverrideEdgeProfileBlendRadius"))
	double EdgeProfileBlendRadius = 300.0;

	// Whether a lane that simply runs out mid-road counts as an edge of the asphalt and gets a gutter across its
	// cut. On is the honest answer: there is no driving surface beside that cut.
	//
	// Turn it off only where such cuts are deliberate (the end of a lay-by, a technological edge) AND the road
	// otherwise has none -- otherwise the ground just past the cut drops while the asphalt beside it does not,
	// which is a step. The cleaner fix is usually to taper the lane instead, opening its Width curve from zero,
	// so no cut exists at all.
	//
	// Spline ends are never treated as edges either way: the road continues there.
	//
	// It ALSO steers mesh density, which is why it is not gated on Edge Profile alone: the size field excuses the
	// same cap polylines from attracting density, so that fine triangles land where the surface actually bends.
	// Gated on the gutter only, the field went grey while still deciding whether a fine band appears across every
	// lane cut -- a setting that reads as inert and is not.
	UPROPERTY(EditAnywhere, Category = "Cross Section", meta = (RebuildAll, EditCondition = "bEdgeProfile || SurfaceDensityMode != ESurfaceDensityMode::None"))
	bool bLaneCutsAreEdges = true;

	// Roughen the road surface in height -- the settled, worn look of an old or unpaved road, instead of a
	// machined-flat plane. Off = the surface is exactly as built.
	//
	// The PATTERN is one field for the whole world (Project Settings > Plugins > Meta Road > Surface Noise), so
	// roads that meet share the ground between them with no step and no setting up. This road decides only how
	// STRONG the effect is.
	//
	// Like the gutter above, it needs interior vertices to move: with Surface Density Mode at None a lane has
	// only its two edges, and the build says so.
	UPROPERTY(EditAnywhere, Category = "Surface Noise", meta = (RebuildAll))
	bool bSurfaceNoise = false;

	// How far the surface rises and falls [cm] -- the peak, so the road spans about twice this. A worn asphalt
	// road wants 2-5; a dirt track 10-20.
	//
	// 0 means flat, honestly and with no hidden mode: the pass simply moves nothing.
	//
	// Two connected roads may carry DIFFERENT amplitudes on purpose (asphalt running into a dirt track) and the
	// build does not object -- but the step where they meet is the difference between them, so put the change
	// where a change of surface is meant to be visible.
	UPROPERTY(EditAnywhere, Category = "Surface Noise", meta = (ClampMin = 0, UIMax = 50, RebuildAll, EditCondition = "bSurfaceNoise"))
	double SurfaceNoiseAmplitude = 5.0;

	// Give THIS road a noise pattern of its own instead of the world's.
	//
	// It is the one way to break the guarantee the feature is built on. The world field is shared so that
	// neighbouring roads agree about the ground they share; a road with its own field steps against every road
	// it touches, and the step shows up on the NEIGHBOUR rather than here. The build warns when two connected
	// roads resolve different fields, which is the only reason that mistake is findable at all.
	//
	// A ROW OF ITS OWN, not an InlineEditConditionToggle -- see the note on bOverrideEdgeProfileBlendRadius:
	// the gated property's EditCondition is compound, and the engine then builds no inline widget while still
	// suppressing this bool's own row.
	UPROPERTY(EditAnywhere, Category = "Surface Noise", meta = (RebuildAll, EditCondition = "bSurfaceNoise"))
	bool bOverrideSurfaceNoiseField = false;

	// This road's own noise pattern, used instead of the world's. See the warning above.
	UPROPERTY(EditAnywhere, Category = "Surface Noise", meta = (RebuildAll, EditCondition = "bSurfaceNoise && bOverrideSurfaceNoiseField"))
	FRoadSurfaceNoiseField SurfaceNoiseField;

	/**
	 * The noise field this road is actually built with: its own override, or the world's.
	 *
	 * THE ONE PLACE THAT CHOICE IS MADE. Two callers need it -- the params cut that hands the field to the
	 * worker, and the connected-neighbour check that compares two roads' fields -- and a second spelling of
	 * "which field wins" would let the build use one and the diagnostic judge the other, so the warning would
	 * fire on agreeing roads or stay silent on disagreeing ones.
	 *
	 * Game thread only: it reads the settings CDO.
	 */
	FRoadSurfaceNoiseField GetEffectiveSurfaceNoiseField() const;

	// Two points closer together than this are welded into one vertex [cm]. Raise it if boundaries that should
	// meet come out as two separate edges; lower it if detail is being collapsed away.
	UPROPERTY(EditAnywhere, Category = Sampling, meta = (ClampMin = 0.001, ClampMax = 100, RebuildAll))
	double VertexSnapTolerance = 0.01;

	// Texture density of the whole generated surface: UV units per centimetre. Both axes share it, which is what
	// keeps the texels square. The default 0.003 means one texture tile per about 333 cm; halving it doubles
	// every tile everywhere.
	//
	// Drives UV2 of the road lanes and every UV layer of the filled shapes (crosswalks, chevrons, islands,
	// sidewalk fills, polygon stamps). Each shape's own Texture > Scale multiplies on top of it, and a Road Zone
	// or a Zone Type can override the density outright. Curbs and lofted cross-sections have their own scales
	// and are not affected.
	UPROPERTY(EditAnywhere, Category = UV, meta = (ClampMin = 0.00001, ClampMax = 1, RebuildAll))
	double DefaultUVDensity = 0.003;

	// Along-the-road density of UV0, in UV units per centimetre. UV0 runs across a single LANE (0 to 1 edge to
	// edge), so it suits textures that follow one lane: ruts, tram tracks, wear in the wheel path.
	UPROPERTY(EditAnywhere, Category = UV, meta = (ClampMin = 0.0001, ClampMax = 10, RebuildAll))
	double UV0Scale = 0.0025;

	// Along-the-road density of UV1, in UV units per centimetre. UV1 runs across the WHOLE road (0 to 1 from the
	// left edge to the right), so it suits full-width overlays: patches, repairs, puddles.
	UPROPERTY(EditAnywhere, Category = UV, meta = (ClampMin = 0.0001, ClampMax = 10, RebuildAll))
	double UV1Scale = 0.001;

	// How many texture tiles the along-the-road coordinate is allowed to run before it wraps back to the start.
	// It keeps UVs on a very long road inside a range floating point can still represent precisely; a seam
	// appears where the wrap happens, so raise it if you see one and your textures tile cleanly.
	UPROPERTY(EditAnywhere, Category = UV, meta = (ClampMin = 1, ClampMax = 100, RebuildAll))
	int UVWrapPeriod = 13;

	// How the surface height is resolved where several splines pass over the same place: the highest wins, the
	// lowest wins, or every generated vertex is draped onto the landscape below it.
	UPROPERTY(EditAnywhere, Category = Ground, meta = (RebuildAll))
	ERoadOverlapStrategy OverlapStrategy = ERoadOverlapStrategy::UseMaxZ;

	// How far from a crossing the two surfaces blend into each other [cm], so the joint is a ramp rather than a
	// step. See Overlap Strategy.
	UPROPERTY(EditAnywhere, Category = Ground, meta = (ClampMin = 0, ClampMax = 5000, RebuildAll))
	double OverlapRadius = 500;

	// How far apart two surfaces may be, in HEIGHT, and still be treated as one surface [cm].
	//
	// Where several roads meet, each gives the shared point its own height. Overlap Strategy says the highest
	// wins -- right for a bridge over a road, but at a junction the roads are trying to BE one surface and
	// disagree only by their cross-slopes, so picking the highest builds a ridge that the smoothing then has
	// to work back out. Within this height they are averaged instead; further apart, the strategy decides.
	//
	// Measured on a real junction: shared points disagreed by 29 cm on average and 228 cm at worst, which is
	// exactly the split this separates. 0 disables blending entirely and restores "the highest always wins".
	UPROPERTY(EditAnywhere, Category = Ground, meta = (ClampMin = 0, ClampMax = 1000, EditCondition = "OverlapStrategy != ERoadOverlapStrategy::SnapToGround", RebuildAll))
	double OverlapBlendHeight = 60;

	// Collision channel the Snap to Ground trace tests against (landscape & world geometry under the road).
	UPROPERTY(EditAnywhere, Category = Ground, meta = (EditCondition = "OverlapStrategy == ERoadOverlapStrategy::SnapToGround", RebuildAll))
	TEnumAsByte<ECollisionChannel> SnapTraceChannel = ECC_WorldStatic;

	// How far above each vertex the downward Snap to Ground trace starts [cm].
	UPROPERTY(EditAnywhere, Category = Ground, meta = (ClampMin = 0, ClampMax = 100000, EditCondition = "OverlapStrategy == ERoadOverlapStrategy::SnapToGround", RebuildAll))
	double SnapTraceHeightAbove = 1000;

	// How far below each vertex the downward Snap to Ground trace reaches [cm].
	UPROPERTY(EditAnywhere, Category = Ground, meta = (ClampMin = 0, ClampMax = 1000000, EditCondition = "OverlapStrategy == ERoadOverlapStrategy::SnapToGround", RebuildAll))
	double SnapTraceDepthBelow = 10000;

	// Vertical offset applied above the hit point [cm] (negative sinks the road into the ground).
	UPROPERTY(EditAnywhere, Category = Ground, meta = (ClampMin = -1000, ClampMax = 1000, EditCondition = "OverlapStrategy == ERoadOverlapStrategy::SnapToGround", RebuildAll))
	double SnapGroundOffset = 0;

	// Trace against complex (per-poly) collision. Off = simple collision (faster).
	UPROPERTY(EditAnywhere, Category = Ground, meta = (EditCondition = "OverlapStrategy == ERoadOverlapStrategy::SnapToGround", RebuildAll))
	bool bSnapTraceComplex = true;

	// Re-smooth the surface height after draping, so the road follows the terrain gently instead of capturing
	// every bump under it.
	UPROPERTY(EditAnywhere, Category = Ground, meta = (EditCondition = "OverlapStrategy == ERoadOverlapStrategy::SnapToGround", RebuildAll))
	bool bSmoothAfterSnap = false;

	// Smooth the surface height where several splines meet, removing the creases at their seams. It affects
	// height only -- the road outline is unchanged.
	UPROPERTY(EditAnywhere, Category = Smoothing, meta = (RebuildAll))
	bool bSmooth = true;

	/** Smoothing speed */
	//UPROPERTY(EditAnywhere, Category = Mesh, meta = (UIMin = "0.0", UIMax = "1.0", ClampMin = "0.0", ClampMax = "1.0"))
	UPROPERTY(meta=(EditCondition = "bSmooth", RebuildAll))
	float SmoothSpeed = 0.1f;

	/** Desired Smoothness. This is not a linear quantity, but larger numbers produce smoother results */
	UPROPERTY(EditAnywhere, Category = Smoothing, meta = (UIMin = "0.0", UIMax = "1.0", ClampMin = "0.0", ClampMax = "100.0", EditCondition = "bSmooth", RebuildAll))
	float Smoothness = 0.5f;

	// Smooth ONLY around the seams where splines actually meet, instead of filtering the whole surface. Off,
	// the pass has no idea where the seams are and bends the road everywhere -- most visibly on roads with big
	// height changes, and on two roads in one actor that never touch, where there is no seam to remove at all.
	// On, anything further than the radius below from a seam keeps its authored height exactly.
	UPROPERTY(EditAnywhere, Category = Smoothing, meta = (EditCondition = "bSmooth", RebuildAll))
	bool bSmoothSeamsOnly = false;

	// How far from a seam the smoothing still reaches [cm].
	UPROPERTY(EditAnywhere, Category = Smoothing, meta = (ClampMin = "1.0", UIMin = "100.0", UIMax = "5000.0", EditCondition = "bSmooth && bSmoothSeamsOnly", RebuildAll))
	double SmoothSeamRadius = 1000.0;

	// What the bake writes out: a Static Mesh, or a Dynamic Mesh actor. Static Mesh is the normal choice and the
	// only one that needs no plugin at runtime.
	UPROPERTY(EditAnywhere, Category = Output)
	ECreateRoadObjectType OutputMeshType = ECreateRoadObjectType::StaticMesh;

	//~ ---------------------------------------------------------------------------------------------------------
	//~ MATERIALS. Road-wide, and in the Triangulation section rather than a layer's, because there is ONE
	//~ answer per zone type for the whole road -- the same reason Drive Surface > Island Zone Type is authored
	//~ once and copied to every layer that reads it.
	//~
	//~ It used to be four identical maps, one per layer (surface, overlays, decals, sidewalks). Four maps let
	//~ a zone wear one material on the asphalt and another where an overlay lay on that same asphalt, which is
	//~ not a feature anybody asked for and is a bug every time it happens by accident. bForceAssignMaterial
	//~ below already called them "the material overrides from these build settings", singular, while they sat
	//~ in four other sections.
	//~ ---------------------------------------------------------------------------------------------------------

	// Replace a Road Zone Type's materials for this road only. Anything left unset keeps the material from the
	// Zone Type in Project Settings. Read by the drive surface, the overlays, the decals and the sidewalks.
	//
	// FOUR REBUILD TAGS AND NOT RebuildAll, unlike every other property on this class: a material is not
	// geometry, so retriangulating the road to change one would be seconds of work to move a pointer. The four
	// are the four layers that read it -- a tag left off does not fail loudly, that layer simply keeps the OLD
	// material until something else invalidates it (see the tag table in RoadComputeFactoryRegistry.cpp).
	UPROPERTY(EditAnywhere, Category = Materials, NonTransactional,
		meta = (RebuildDriveSurface, RebuildOverlays, RebuildDecals, RebuildSidewalks))
	TMap<FRoadZoneType, FRoadZoneMaterialOverride> OverrideMaterials;

	// Always use the material overrides from these build settings, ignoring any override set on an individual
	// Road Zone. Mainly a debugging aid, for seeing the whole road in one material.
	UPROPERTY(EditAnywhere, Category = Output)
	bool bForceAssignMaterial = false;
};

// -------------------------------------------------------------------------------------------------------------

//~ IInteractiveToolPropertyMaterialInterface IS GONE, together with its one method GetMaterialsMap().
//~
//~ It existed so each layer set could hand out ITS OWN zone-type -> material table, which is exactly the
//~ four-way duplication UTriangulateRoadToolProperties::OverrideMaterials replaced. With one road-wide map
//~ there is nothing per-layer left to ask a layer set for: every implementation would have returned either
//~ the same table or an empty one. MetaRoad::MakeZoneMaterialsMap below builds that table instead, and
//~ FillParamsFromBuildSettings calls it twice -- once for the mesh slot, once for the decal slot.

namespace MetaRoad
{
	/**
	 * Build the zone-type -> material table one layer reads: every zone type in Project Settings, with this
	 * road's Triangulation > Override Materials laid over it.
	 *
	 * bUseDecal picks the slot on BOTH sides -- FRoadZoneMaterialOverride::DecalMaterial over
	 * FRoadZoneTypeDetails::DecalMaterial -- so the decals layer and the mesh layers never read each other's.
	 */
	METAROADMESHBUILD_API TMap<FName, TObjectPtr<UMaterialInterface>> MakeZoneMaterialsMap(
		const TMap<FRoadZoneType, FRoadZoneMaterialOverride>& OverrideMaterials,
		bool bUseDecal = false);
}

// -------------------------------------------------------------------------------------------------------------

UINTERFACE()
class METAROADMESHBUILD_API UInteractiveToolPropertyPhysInterface : public UInterface
{
	GENERATED_BODY()
};

class METAROADMESHBUILD_API IInteractiveToolPropertyPhysInterface
{
	GENERATED_BODY()

public:
	virtual const FBodyInstance&  GetBodyInstance() const = 0;
};

// -------------------------------------------------------------------------------------------------------------

/**
 * URoadSurfaceToolProperties 
 */
UCLASS()
class METAROADMESHBUILD_API URoadSurfaceToolProperties 
	: public UMetaRoadBuildSettingsBase
	, public IInteractiveToolPropertyPhysInterface
{
	GENERATED_UCLASS_BODY()

public:
	// Generate the driving surface. Off = no road surface mesh at all; the other layers are unaffected.
	UPROPERTY(EditAnywhere, Category = Surface, meta = (RebuildDriveSurface))
	bool bBuild = true;

#if WITH_EDITORONLY_DATA
	//~ MOVED to UTriangulateRoadToolProperties::OverrideMaterials, which is road-wide and carries both material
	//~ slots. Kept rather than deleted because it is the only copy of what a saved level authored:
	//~ UMetaRoadBuildSettings::PostLoad folds it into the new map, then empties it.
	//~
	//~ THE SUFFIX IS LOAD-BEARING AND NO REDIRECT IS NEEDED -- both halves measured in the generated code.
	//~ UHT strips "_DEPRECATED", so the reflected property is still named "OverrideMaterials" and a saved
	//~ level's tag matches it directly; the suffix only adds CPF_Deprecated, which means READ but never
	//~ WRITE, so the row leaves the package at the next save. Rename this member to anything not ending in
	//~ _DEPRECATED and every saved override is dropped with nothing logged --
	//~ MetaRoad.Migration.MaterialOverrideDeprecatedShape is the assertion that turns that red.
	//~
	//~ A PropertyRedirect could not have done the move anyway: it renames a property INSIDE the struct being
	//~ read, and the destination here is a different object in the PropertySets array.
	UPROPERTY()
	TMap<FRoadZoneType, TObjectPtr<UMaterialInterface>> OverrideMaterials_DEPRECATED;
#endif

	// Which Road Zone Type the filled interior of a junction takes -- the area enclosed by roads that belongs
	// to no lane of its own. Its material and its texture density both follow from that zone type.
	//
	// Undirected, not Driving: the interior is a surface a vehicle CROSSES rather than follows, which is the
	// whole of what that type names. It also gives the interior a material slot of its own -- with Driving it
	// shared the lanes' slot and could not be textured separately at all.
	//
	// ALL THREE rebuild tags, and none of them is belt-and-braces -- this one value has three readers.
	// URoadDecalToolProperties::bIncludeJunctionInterior resolves its decal material from THIS type, and the
	// ROAD SNAPSHOT records the interior with it (RebuildSnapshot). A tag left off does not fail loudly: that
	// layer simply keeps the OLD type until something else invalidates it, so the mesh, the decal over it and
	// the stored data can each be a different answer to one question.
	//
	// It used to rebuild a FOURTH layer, and that was an accident rather than a reader: the third tag was
	// spelled RebuildAttributes, which two computes claimed at once -- the snapshot AND the spline meshes. The
	// spline-mesh layer cannot read this value at all (FRoadSplineMeshesLayerParams is bBuild plus a debug-line
	// switch), so the rebuild was pure waste and is deliberately not carried over by the tag split.
	UPROPERTY(EditAnywhere, Category = Surface, NonTransactional, meta = (EditCondition = "bBuild", RebuildDriveSurface, RebuildDecals, RebuildSnapshot))
	FRoadZoneType IslandZoneType = ERoadZoneTypes::Undirected;

	//~ ---------------------------------------------------------------------------------------------------------
	//~ TWO INDEPENDENT MASKS, each written into ONE component of the drive surface's vertex color.
	//~
	//~ The RUT mask is for UV0 -- a channel that runs across ONE lane, so it suits ruts, tram tracks and
	//~ wheel-path wear. The PATCH mask is for UV1 -- across the WHOLE road, so it suits full-width overlays
	//~ whose POSITION is their content: patches, repairs, puddles. They fade in different PLACES and over
	//~ different DISTANCES, because the two UV channels break in different places -- that is the whole reason
	//~ there are two of them.
	//~
	//~ Both are DISTANCES along the surface, not smoothing passes: the number in the panel is the width of the
	//~ band on the road, at any mesh density.
	//~
	//~ EACH MASK NAMES ITS OWN COMPONENT, and the two may not share one. That replaced an implicit rule where
	//~ the rut mask landed in "whichever components the two authored colors happened to differ in" -- which
	//~ with the shipped White/Black pair meant red, green AND blue at once, so a second mask had nowhere to go
	//~ and a material could not tell the two apart.
	//~ ---------------------------------------------------------------------------------------------------------

	// What the components NO mask writes to are filled with.
	//
	// FLinearColor, not FColor, and that is the honest type rather than a preference: the masks write raw
	// scalars, this is written beside them, and an FColor swatch would be sRGB-DECODED on the way in -- a
	// swatch of 128 reaching the material as 0.216 instead of 0.502, which is what the old two-color pair did.
	UPROPERTY(EditAnywhere, Category = "Vertex Color", NonTransactional, meta = (EditCondition = "bBuild", RebuildDriveSurface))
	FLinearColor BaseVertexColor = FLinearColor::White;

	// ---- The two masks ---------------------------------------------------------------------------------
	//
	// ONE STRUCT EACH, and the rut's extends the patch's shape rather than repeating it -- see
	// FRoadVertexMaskChannel / FRoadRutMask (Public/MetaRoadMeshBuild/RoadBuildSettings.h), which the layer
	// params and the op hold too. The category was twenty-one flat rows with "Rut" in eleven of them.

	// The rut mask (UV0): everything that reparameterises the per-lane frame -- two surfaces disagreeing about
	// UV0, a lane outside the authored width band, a world-planar fill, the junction interior.
	UPROPERTY(EditAnywhere, Category = "Vertex Color", NonTransactional, meta = (EditCondition = "bBuild", RebuildDriveSurface))
	FRoadRutMask Rut;

	// The patch mask (UV1): only where the ALONG-THE-ROAD coordinate restarts -- the start and end of every road
	// spline, and any surface mapped world-planar. A large full-width overlay has nowhere to continue to across
	// those lines.
	//
	// It deliberately does NOT fade at the edges of the road -- a repair belongs at the kerb -- and not at a
	// section joint inside one spline, across which UV1 is continuous in both axes.
	UPROPERTY(EditAnywhere, Category = "Vertex Color", NonTransactional, meta = (EditCondition = "bBuild", RebuildDriveSurface))
	FRoadVertexMaskChannel Patch;

	// ---- Shared --------------------------------------------------------------------------------------

	// How strongly a world-planar surface -- a crosswalk, a chevron, a polygon stamp -- pulls BOTH masks
	// towards their seam value [0..1].
	//
	// 1 = fully masked, which is the honest default: inside one of these UV0 and UV1 are an unrelated
	// world-planar map with no rut or patch direction in it at all. Lower it to let a faint rut carry visually
	// across one even though it cannot be the SAME rut.
	//
	// NOT the junction interior, which is its own source with its own strength and radius above -- it is
	// reached from the island triangles rather than from a polygon, and no strength here can move it.
	UPROPERTY(EditAnywhere, Category = "Vertex Color", NonTransactional, meta = (ClampMin = 0.0, ClampMax = 1.0, EditCondition = "bBuild && (Rut.bCompute || Patch.bCompute)", RebuildDriveSurface))
	float PlanarFillMaskStrength = 1.0f;

#if WITH_EDITOR
	/** Keeps the patch mask off any component the two Vertex Colors differ in -- i.e. off the rut mask.
	 *  A pure function of four fields on this one object, so the wrong state is made UNREPRESENTABLE rather
	 *  than warned about once per rebuild; same reasoning as
	 *  UTriangulateRoadToolProperties::bOverrideEdgeProfileBlendRadius. Four components and two claimants, so a
	 *  free one always exists unless the user authored a non-greyscale pair with a non-255 alpha. */
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
#endif

	// Collision settings baked into the generated driving-surface mesh.
	UPROPERTY(EditAnywhere, Category = Surface, NonTransactional, meta = (EditCondition = "bBuild", RebuildDriveSurface, DisplayName = "Collision"))
	FBodyInstance BodyInstance;

	virtual const FBodyInstance& GetBodyInstance() const override { return BodyInstance; }
};

/**
 * Reflected mirror of MetaRoad::ERoadSurfaceOverlapMode.
 *
 * A mirror rather than the primitive's own enum because UHT cannot reflect an `enum class` inside a
 * namespace, and the primitive lives in `namespace MetaRoad`. MetaRoad::FillParamsFromBuildSettings is the
 * ONE place the two meet — the same shape MetaRoadPCG::ToOverlapMode already uses for the PCG node.
 */
UENUM()
enum class ERoadOverlayOverlapMode : uint8
{
	/** The later overlay wins; the earlier is cut back and may come out with a hole. Both keep their own
	 *  identity, and nothing is left coincident. */
	Cut,
	/** Overlapping overlays merge into one piece. */
	Union,
	/** Leave them coincident — only correct when they cannot actually overlap. */
	Keep,
};

/**
 * URoadOverlayToolProperties — the OVERLAY layer.
 *
 * Every fill whose Surface Mode is Overlay (crosswalk stripes, mark-spline chevrons and stamps, Polygon
 * attribute stamps) is cut out of the FINISHED road surface and emitted here, lifted just clear of it. Those
 * fills never enter the arrangement at all, so they split no lane edge, claim no triangle and own no shared
 * vertex — which is the whole point of the mode.
 *
 * NOT the Decals layer. That one lifts a copy of already-claimed surface triangles and is gated on a zone
 * type naming a Decal Material; this one owns an authored polygon. The two are independent and can both be on.
 */
UCLASS()
class METAROADMESHBUILD_API URoadOverlayToolProperties
	: public UMetaRoadBuildSettingsBase
	, public IInteractiveToolPropertyPhysInterface
{
	GENERATED_UCLASS_BODY()

public:
	// Build the overlay mesh. Off = Overlay fills produce nothing at all; they are still absent from the road
	// surface, because that is what the mode means.
	UPROPERTY(EditAnywhere, Category = Overlay, meta = (RebuildOverlays))
	bool bBuild = true;

#if WITH_EDITORONLY_DATA
	//~ MOVED to UTriangulateRoadToolProperties::OverrideMaterials, which is road-wide and carries both material
	//~ slots. Kept rather than deleted because it is the only copy of what a saved level authored:
	//~ UMetaRoadBuildSettings::PostLoad folds it into the new map, then empties it.
	//~
	//~ THE SUFFIX IS LOAD-BEARING AND NO REDIRECT IS NEEDED -- both halves measured in the generated code.
	//~ UHT strips "_DEPRECATED", so the reflected property is still named "OverrideMaterials" and a saved
	//~ level's tag matches it directly; the suffix only adds CPF_Deprecated, which means READ but never
	//~ WRITE, so the row leaves the package at the next save. Rename this member to anything not ending in
	//~ _DEPRECATED and every saved override is dropped with nothing logged --
	//~ MetaRoad.Migration.MaterialOverrideDeprecatedShape is the assertion that turns that red.
	//~
	//~ A PropertyRedirect could not have done the move anyway: it renames a property INSIDE the struct being
	//~ read, and the destination here is a different object in the PropertySets array.
	UPROPERTY()
	TMap<FRoadZoneType, TObjectPtr<UMaterialInterface>> OverrideMaterials_DEPRECATED;
#endif

	// How far the overlay is lifted above the road [cm], along world Z.
	//
	// SMALL ON PURPOSE. It only has to beat z-fighting: a lifted overlay throws H/tan(sun) of hard shadow off
	// its own edge, which is 23 cm of dark rim at a 5 degree sun for a 2 cm lift. Along Z and not along the
	// surface normal, so the overlay stays exactly parallel to the road instead of creasing at every facet.
	UPROPERTY(EditAnywhere, Category = Overlay, meta = (ClampMin = 0.0, ClampMax = 100, EditCondition = "bBuild", RebuildOverlays))
	double ZOffset = 0.2;

	// What happens where two overlays cover the same ground.
	UPROPERTY(EditAnywhere, Category = Overlay, meta = (EditCondition = "bBuild", RebuildOverlays))
	ERoadOverlayOverlapMode OverlapMode = ERoadOverlayOverlapMode::Cut;

	// Zone types an overlay may be laid on. EMPTY = any zone, which is what these fills had when they were
	// part of the arrangement, so it is the default.
	//
	// It CUTS rather than rejects: a stripe straddling a kerb keeps its carriageway half and loses the
	// pavement one. Rejecting whole fills instead would make a crosswalk vanish because one stripe reached
	// too far, which reads as the crosswalk being broken.
	UPROPERTY(EditAnywhere, Category = Overlay, NonTransactional, meta = (EditCondition = "bBuild", RebuildOverlays))
	TSet<FRoadZoneType> ZoneTypeFilter;

	// Collision settings baked into the generated overlay mesh. Overlays usually want it off.
	UPROPERTY(EditAnywhere, Category = Overlay, NonTransactional, meta = (EditCondition = "bBuild", RebuildOverlays, DisplayName = "Collision"))
	FBodyInstance BodyInstance;

	virtual const FBodyInstance& GetBodyInstance() const override { return BodyInstance; }
};

/**
 * URoadDecalToolProperties
 */
UCLASS()
class METAROADMESHBUILD_API URoadDecalToolProperties
	: public UMetaRoadBuildSettingsBase
	, public IInteractiveToolPropertyPhysInterface
{
	GENERATED_UCLASS_BODY()

public:
	// Generate the decal overlay mesh -- a thin copy of the surface, lifted just above it, for zones marked as
	// decals. Off = no decal mesh; the surface itself is unaffected.
	UPROPERTY(EditAnywhere, Category = Decal, meta = (RebuildDecals))
	bool bBuild = true;

#if WITH_EDITORONLY_DATA
	//~ MOVED to UTriangulateRoadToolProperties::OverrideMaterials, which is road-wide and carries both material
	//~ slots. Kept rather than deleted because it is the only copy of what a saved level authored:
	//~ UMetaRoadBuildSettings::PostLoad folds it into the new map, then empties it.
	//~
	//~ THE SUFFIX IS LOAD-BEARING AND NO REDIRECT IS NEEDED -- both halves measured in the generated code.
	//~ UHT strips "_DEPRECATED", so the reflected property is still named "OverrideMaterials" and a saved
	//~ level's tag matches it directly; the suffix only adds CPF_Deprecated, which means READ but never
	//~ WRITE, so the row leaves the package at the next save. Rename this member to anything not ending in
	//~ _DEPRECATED and every saved override is dropped with nothing logged --
	//~ MetaRoad.Migration.MaterialOverrideDeprecatedShape is the assertion that turns that red.
	//~
	//~ A PropertyRedirect could not have done the move anyway: it renames a property INSIDE the struct being
	//~ read, and the destination here is a different object in the PropertySets array.
	UPROPERTY()
	TMap<FRoadZoneType, TObjectPtr<UMaterialInterface>> OverrideMaterials_DEPRECATED;
#endif

	// Also lay a decal over the filled interior of a junction -- the area enclosed by roads that belongs to no
	// lane, and therefore to no polygon that could ask for one.
	//
	// It takes the decal material of the zone type the SURFACE paints that interior with (Drive Surface >
	// Island Zone Type, Undirected by default), so give that type a Decal Material in Project Settings -- or
	// a Decal Material entry under Triangulation > Override Materials -- or nothing is built.
	UPROPERTY(EditAnywhere, Category = Decal, meta = (EditCondition = "bBuild", RebuildDecals))
	bool bIncludeJunctionInterior = false;

	// How far the decal mesh is lifted above the road surface [cm]. Just enough to avoid z-fighting; too much
	// and the decal visibly floats at a grazing angle.
	UPROPERTY(EditAnywhere, Category = Decal, meta = (ClampMin = 0.0, ClampMax = 100, EditCondition = "bBuild", RebuildDecals))
	double DecalOffset = 3;

	//~ ---------------------------------------------------------------------------------------------------------
	//~ THE OVERLAP BUDGET -- a cap on how many decals may be DRAWN over one triangle.
	//~
	//~ Unlike the vertex-colour mask below, which changes how the stacked copies LOOK, this changes how many
	//~ are emitted at all. A mesh decal is drawn in the decal pass, so N copies over one pixel are N layers of
	//~ overdraw; the mask cannot make that cheaper, because a faded triangle is still a drawn triangle.
	//~ ---------------------------------------------------------------------------------------------------------

	// Stop emitting a decal where too many already cover the same ground, dropping the least important lanes
	// first (Road Lane > Traffic Priority).
	//
	// ON by default: a plain road stacks nothing and pays nothing, an ordinary junction very little, and it is
	// complex interchanges -- where the cost is real and the stacked copies are indistinguishable anyway --
	// that the cap is for. MEASURE BEFORE CHANGING IT either way: the build logs `decal overlap` on every road
	// -- a histogram of how many decals cover each triangle, plus what a cap of 2 and of 3 would save -- so the
	// answer for a given road is one line in the Output Log rather than a guess.
	UPROPERTY(EditAnywhere, Category = "Decal|Overlap Budget", meta = (EditCondition = "bBuild", RebuildDecals))
	bool bLimitOverlappingDecals = true;

	// How many decals may cover one triangle. 2 or 3 in practice; the range is 1 to 10.
	//
	// THE POINT OF THE FEATURE IS THE SHADER, not the triangle count. A rut is authored to be expensive, so
	// every extra layer over a pixel is another full evaluation of it -- which is why the saving falls away so
	// fast as this is raised. Measured on an interchange stacking eight deep: a cap of 2 refused 27.5 % of the
	// claims, 3 refused 11.9 %, 4 only 4.3 %.
	//
	// 1 forbids overlap outright and is rarely what you want: where two roads cross, the ruts of both are what
	// makes the crossing read as a crossing. The shares of the survivors are re-normalised, so the composited
	// strength is unchanged whatever this is set to -- what changes is WHICH ruts you see.
	UPROPERTY(EditAnywhere, Category = "Decal|Overlap Budget", meta = (ClampMin = 1, ClampMax = 10, EditCondition = "bBuild && bLimitOverlappingDecals", RebuildDecals))
	int32 MaxOverlappingDecals = 2;

	// How far the decal that lost a triangle to the budget fades out before it stops [cm].
	//
	// ITS OWN NUMBER, DELIBERATELY NOT Overlap Vertex Color Smooth Radius. The two were one setting, and that
	// made the cut untunable: the same value also decides how far from a lane's END the kinship rule reaches,
	// so widening the fade to soften a cut instead spread the end rule over the whole lane and drained every
	// decal. Measured -- 300 to 1500 on the shared setting left the ruts almost gone.
	//
	// A cut ALWAYS removes a rut; only the distance it disappears over is authorable. Small reads as a rut
	// stopping in mid-road, large as wear thinning out. It cannot be finer than one triangle of the decal
	// mesh, so a value far below Target Edge Length buys nothing -- the build's `decal mesh scale` line
	// reports what the mesh can actually resolve.
	UPROPERTY(EditAnywhere, Category = "Decal|Overlap Budget", meta = (ClampMin = 1, EditCondition = "bBuild && bLimitOverlappingDecals", RebuildDecals))
	double DecalCutFadeRadius = 300;

	// Give back any cut region shorter than Min Cut Length, and exceed the cap there.
	//
	// A cut always removes a rut, and a short one removes it for a saving of a few triangles. Measured on the
	// interchange, at a merge of three lanes: a hole of twelve metres in one lane's rut, under no survivor
	// drawing that rut, bought eleven claims of overdraw. The hole reads as a defect at any length; eleven
	// claims over twelve metres do not. The build log says exactly how many claims this keeps over the cap.
	UPROPERTY(EditAnywhere, Category = "Decal|Overlap Budget", meta = (EditCondition = "bBuild && bLimitOverlappingDecals", RebuildDecals))
	bool bRestoreShortCuts = true;

	// The length [cm], as the cut region's bounding diagonal, below which a cut is given back.
	UPROPERTY(EditAnywhere, Category = "Decal|Overlap Budget", meta = (ClampMin = 0, EditCondition = "bBuild && bLimitOverlappingDecals && bRestoreShortCuts", RebuildDecals))
	double MinCutLength = 1500;

	// AT A LIMIT OF 1: keep one rut leaving every joint in every direction.
	//
	// With one decal per triangle the loser of a fork loses everything under the winner, and right after the
	// joint that is all of it: its rut would begin some metres out, from nothing. Two decals may overlap where
	// the alternative is a joint with no rut leaving it one way, and nowhere else -- so a lane whose rut no
	// longer leaves its ring gets the ground it lost there back, as far as Tail Length along the lane. ONE
	// tail per joint and direction: if another rut already leaves the joint within the crossing angle of this
	// lane, or a kept survivor already draws this rut at the ring, the lane gets none and draws its own rut
	// later, where it has ground of its own. The build log says how many claims the tails keep over the limit,
	// and where. At limits of 2 and more nothing here applies.
	UPROPERTY(EditAnywhere, Category = "Decal|Overlap Budget", meta = (EditCondition = "bBuild && bLimitOverlappingDecals && MaxOverlappingDecals == 1", RebuildDecals))
	bool bKeepTailsAtJoints = true;

	// How far along the lane from the joint a tail may reach [cm]. The tail is the whole of the ground the lane
	// lost at the joint, up to this length; what lies beyond stays cut.
	UPROPERTY(EditAnywhere, Category = "Decal|Overlap Budget", meta = (ClampMin = 0, EditCondition = "bBuild && bLimitOverlappingDecals && MaxOverlappingDecals == 1 && bKeepTailsAtJoints", RebuildDecals))
	double TailLength = 2000;

	// AT A LIMIT OF 1: a lane is drawn only where it has (nearly) its whole width.
	//
	// Beside a sister a lane keeps a strip of its width, from nothing at the joint to most of the lane far out.
	// Whatever colour that strip is given it is a needle or a ghost, and next to a sister drawn whole it reads
	// as a step in brightness. So a lane is drawn only where it lacks at most half a track (Rut Track Width) of
	// its width: the strips are cut away, the ground they held stays bare, and the lane resumes across a seam
	// that fades like any rut ending. On a fan of near-parallel lanes this leaves one or two ruts along it and
	// the others appearing only where the lanes have parted. The build log says how many claims went, and where.
	UPROPERTY(EditAnywhere, Category = "Decal|Overlap Budget", meta = (EditCondition = "bBuild && bLimitOverlappingDecals && MaxOverlappingDecals == 1", RebuildDecals))
	bool bWholeWidthOnly = true;

	//~ ---------------------------------------------------------------------------------------------------------
	//~ THE OVERLAP MASK -- the decal layer's one vertex-colour channel, shaped like the drive surface's two.
	//~
	//~ It answers a different question from those, though. The surface masks hide a break in the UVs; this one
	//~ shares one decal's worth of strength between the several decals that land on the same triangle. Same
	//~ authoring shape (a switch, a component, two values and a distance) so the three read alike in the panel.
	//~ ---------------------------------------------------------------------------------------------------------

	// Share one decal's worth of strength between the decals that land on the same ground, so N stacked copies
	// composite back to a single decal instead of N.
	//
	// This layer builds one submesh PER POLYGON and emits every polygon's claim, while the drive surface
	// resolves the same overlap first-writer-wins -- so where one lane splits into two, two exactly coincident
	// triangles are drawn at the same Decal Offset in the same material slot. A deferred decal composites with
	// over-blend, so two layers of opacity a come out at 1-(1-a)^2: 1.8x at a=0.2. That is the doubled patch.
	//
	// THE VALUE WRITTEN is each decal's SHARE: 1 where it is alone, 1/N where N decals whose ruts coincide
	// cover the ground (the Rules below decide who counts -- ruts that cross at an angle or sit a track apart
	// are two ruts and divide nothing), and 0 where the overlap budget cut the decal away, faded over Decal
	// Cut Fade Radius. Near a decal's own end only the decals meeting it at that joint divide it.
	//
	// THE MATERIAL CONSUMES IT AS A PLAIN MULTIPLY -- Opacity * VertexColor.R. Two copies at 1/2 each do not
	// composite to exactly one under over-blend; Opacity = 1 - pow(1-a, VertexColor.R) would, and that is the
	// material's choice, not the build's.
	UPROPERTY(EditAnywhere, Category = "Vertex Color", meta = (EditCondition = "bBuild", RebuildDecals))
	bool bComputeOverlapVertexColor = true;

	// ===== THE MASK'S SWITCHES, in two groups ==================================================================
	//
	// The mask is a MAXIMUM over several independent rules, and on screen they are indistinguishable: every one
	// of them just makes a decal fainter. So each rule has a switch, and the switches come in two kinds:
	//
	//   - Vertex Color|Diagnostics: the pure diagnostics. All default ON, and turning one off does not produce
	//     a better road -- it produces a road with one rule missing, which is the point: switching one off and
	//     rebuilding answers in seconds which rule a dark patch belongs to.
	//   - Vertex Color|Rules: product rules with an OFF that is a look of its own (kinship at ends, the width
	//     band, the averaging), pinned by MetaRoadTests.
	//
	// The rut identity -- when two ruts are one rut -- is shared with the overlap budget and lives with it.

	// Divide the strength where decals are stacked, so N coincident copies composite back to a single decal.
	// Off: every decal draws at full strength wherever it is drawn, and overlaps come out as dark as N decals.
	UPROPERTY(EditAnywhere, Category = "Vertex Color|Diagnostics", meta = (EditCondition = "bBuild && bComputeOverlapVertexColor", RebuildDecals))
	bool bDimOnOverlap = true;

	// Divide with decals that meet this one at a JOINT -- splines sharing a start or end point, so their ruts
	// continue one another. Off: connected decals never pay for each other and their overlap draws twice.
	UPROPERTY(EditAnywhere, Category = "Vertex Color|Diagnostics", meta = (EditCondition = "bBuild && bComputeOverlapVertexColor && bDimOnOverlap", RebuildDecals))
	bool bDimOnKinOverlap = true;

	// Divide with decals this one merely runs over -- no shared joint, the overlap is a coincidence of layout.
	// Off: two unrelated roads crossing each other both draw at full strength and the crossing goes dark.
	//
	// SPLIT FROM THE ABOVE BECAUSE THE TWO CASES ARE NOT THE SAME QUESTION, and answering them with one switch
	// is what made the rule hard to reason about: decals out of a common joint SHOULD share one rut's worth
	// between them, while decals that happen to overlap have no such claim. Which of the two is responsible
	// for a given dark patch is otherwise undecidable by eye.
	UPROPERTY(EditAnywhere, Category = "Vertex Color|Diagnostics", meta = (EditCondition = "bBuild && bComputeOverlapVertexColor && bDimOnOverlap", RebuildDecals))
	bool bDimOnStrangerOverlap = true;

	// At a decal's own END, divide only with decals meeting it at the same joint -- see DecalEndKinship.h.
	// Off: an end divides with everything covering it, exactly like the middle of a lane.
	UPROPERTY(EditAnywhere, Category = "Vertex Color|Rules", meta = (EditCondition = "bBuild && bComputeOverlapVertexColor && bDimOnOverlap", RebuildDecals))
	bool bKinshipAtEnds = true;

	// Fade the edge where the overlap budget cut a decal away. Off: the cut is a hard line across the asphalt,
	// which is the honest way to SEE where the budget actually cut.
	UPROPERTY(EditAnywhere, Category = "Vertex Color|Diagnostics", meta = (EditCondition = "bBuild && bComputeOverlapVertexColor", RebuildDecals))
	bool bDimAtCuts = true;

	// Fade a decal on a lane whose width is outside the band its texture was authored for.
	// Off: the texture is stretched or squashed instead of faded.
	UPROPERTY(EditAnywhere, Category = "Vertex Color|Rules", meta = (EditCondition = "bBuild && bComputeOverlapVertexColor", RebuildDecals))
	bool bDimOnLaneWidth = true;

	// Average each vertex's value over its own triangles instead of writing the exact value per CORNER.
	//
	// THE ONE THAT IS NOT A RULE BUT A MECHANISM, and the most useful of the five to be able to switch. The
	// share is a property of a TRIANGLE while the colour is stored per VERTEX, so the two cannot both be exact;
	// averaging buys smoothness and pays with the sum drifting where the cover changes. Off shows the raw
	// per-corner truth -- facets and wedges, but every number exactly what the rule computed.
	UPROPERTY(EditAnywhere, Category = "Vertex Color|Diagnostics", meta = (EditCondition = "bBuild && bComputeOverlapVertexColor", RebuildDecals))
	bool bAverageAcrossTriangles = true;


	// End the division between two decals where their RUTS stop overlapping, rather than where their LANES do.
	//
	// By default two decals stop dividing each other once their lane frames are a whole lane apart. Two lanes
	// out of one fork at 2.6 degrees then keep halving each other for 77 m -- both ruts faded the whole way,
	// and a step from half to full where one lane's territory finally ends beside the other. Every step
	// measured on the interchange sat on such an edge. Scaled to Rut Track Width the division ends within a
	// few metres of the fork, and the step it leaves lies in the outer margin of the lane, where the texture
	// has no ink.
	//
	// Crossings of DIFFERENT tracks -- one lane's left with another's right -- then read as two full ruts on
	// top of each other, 2.0 on a spot the size of a track where they used to read 1.33. Two crossing tyre
	// tracks are darker; judge by eye whether that is the truth or a defect.
	//
	// Read by the overlap BUDGET as well as by the mask: the cut judges "does a survivor already draw this rut"
	// by the same rule, and the whole-width rule measures in half tracks -- so these four stay live with the
	// mask off as long as the budget is on.
	UPROPERTY(EditAnywhere, Category = "Decal|Rut Identity", meta = (EditCondition = "bBuild && (bComputeOverlapVertexColor || bLimitOverlappingDecals)", RebuildDecals))
	bool bRutCoincidenceByTrackWidth = true;

	// How wide one wheel track of the rut texture is on the ground [cm]: two ruts closer than this are one rut,
	// further apart they are two. The whole-width rule at a limit of 1 cuts strips lacking more than half of it.
	UPROPERTY(EditAnywhere, Category = "Decal|Rut Identity", meta = (ClampMin = 1, EditCondition = "bBuild && (bComputeOverlapVertexColor || bLimitOverlappingDecals)", RebuildDecals))
	double RutTrackWidth = 50;

	// Two decals whose lanes CROSS at more than Rut Crossing Angle never divide each other: their ruts meet at
	// points the size of a track, not along a line, so there is nothing to share -- and two tyre tracks that
	// cross are darker where they meet, which is the truth.
	//
	// Without it, the coincidence rule divides crossing lanes wherever their frames happen to agree, which on
	// lane-wide triangles is the CORNER where one lane's edge crosses the other's: both textures empty there,
	// coincidence a perfect 1, and the corner paints half a decal across a whole triangle of rut that nothing
	// overlaps. On the interchange every mid-decal step left after the track-width rule sat on such a corner,
	// at 23 to 53 degrees; the merges all read under half a degree and are untouched by this.
	UPROPERTY(EditAnywhere, Category = "Decal|Rut Identity", meta = (EditCondition = "bBuild && (bComputeOverlapVertexColor || bLimitOverlappingDecals)", RebuildDecals))
	bool bRutCoincidenceByAngle = true;

	// The angle between two lanes' directions [deg] above which their ruts are two ruts. Division is whole up
	// to half of this and gone at it. The cut's seam fade and the tails at a limit of 1 read it as well.
	UPROPERTY(EditAnywhere, Category = "Decal|Rut Identity", meta = (ClampMin = 1, ClampMax = 90, EditCondition = "bBuild && (bComputeOverlapVertexColor || bLimitOverlappingDecals)", RebuildDecals))
	double RutCrossingAngle = 20;


	// Which component the share is written into. Red, matching the drive surface's rut mask: on any MetaRoad
	// mesh, R is the strength of the wear layer.
	UPROPERTY(EditAnywhere, Category = "Vertex Color", meta = (EditCondition = "bBuild && bComputeOverlapVertexColor", RebuildDecals))
	ERoadVertexColorComponent OverlapVertexColorComponent = ERoadVertexColorComponent::Red;

	// The value written where a decal is ALONE -- nothing overlaps it, so it keeps its full strength.
	UPROPERTY(EditAnywhere, Category = "Vertex Color", meta = (ClampMin = 0.0, ClampMax = 1.0, EditCondition = "bBuild && bComputeOverlapVertexColor", RebuildDecals))
	float OverlapVertexColorDefault = 1.0f;

	// The value approached where the decal is fully shared with others.
	//
	// LEAVE THESE TWO AT 1 AND 0 UNLESS YOU MEAN IT. At those values the written share is the exact one that
	// composites N overlapping decals back to a single decal; move them and the shares no longer sum to 1, so
	// the overlap comes out lighter or heavier than an unoverlapped decal on purpose. That is a deliberate
	// look, not a correction -- the pair is here so it can be authored, in the same shape as the surface's.
	UPROPERTY(EditAnywhere, Category = "Vertex Color", meta = (ClampMin = 0.0, ClampMax = 1.0, EditCondition = "bBuild && bComputeOverlapVertexColor", RebuildDecals))
	float OverlapVertexColorAtSeam = 0.0f;

	// How far from a decal's own END the end rule still has weight [cm]: within it only the decals meeting this
	// one at that joint divide it (Kinship at Ends), blending into the ordinary share over this distance so the
	// handover has no line of its own. 1 cm is a hard split at the end ring.
	UPROPERTY(EditAnywhere, Category = "Vertex Color", meta = (ClampMin = 1, EditCondition = "bBuild && bComputeOverlapVertexColor && bKinshipAtEnds", RebuildDecals))
	double EndKinshipRadius = 300;

	// The band of lane widths the decal texture is authored for [cm] -- a lane inside it is not faded.
	//
	// The same rule, and the same reason, as the drive surface's Rut > Lane Width: UV0's U is the position across
	// the lane DIVIDED BY the lane width, so the texture is squashed on a narrower lane and stretched on a wider
	// one, and it shears apart at the tip of a taper where the width runs to zero. A decal carries that mapping
	// exactly as the surface does, so it needs the same escape.
	//
	// This is INDEPENDENT of the overlap share: it fades the decal out where the mapping is bad whether or not
	// anything overlaps it. Where both apply, the stronger of the two wins -- so a degenerate lane goes away
	// rather than having its share redistributed to a neighbour.
	UPROPERTY(EditAnywhere, Category = "Vertex Color", meta = (ClampMin = 0, EditCondition = "bBuild && bComputeOverlapVertexColor", RebuildDecals))
	double OverlapLaneWidthMin = 300;

	// The wide end of that band [cm]. Below Overlap Lane Width Min this collapses to a single width rather than
	// fading everything.
	UPROPERTY(EditAnywhere, Category = "Vertex Color", meta = (ClampMin = 0, EditCondition = "bBuild && bComputeOverlapVertexColor", RebuildDecals))
	double OverlapLaneWidthMax = 450;

	// How far past either end of that band the fade reaches full strength [cm].
	UPROPERTY(EditAnywhere, Category = "Vertex Color", meta = (ClampMin = 1, EditCondition = "bBuild && bComputeOverlapVertexColor", RebuildDecals))
	double OverlapLaneWidthFalloff = 150;

	// Collision settings baked into the generated decal mesh. Decals usually want collision disabled.
	UPROPERTY(EditAnywhere, Category = Decal, NonTransactional, meta = (EditCondition = "bBuild", RebuildDecals, DisplayName = "Collision"))
	FBodyInstance BodyInstance;

	virtual const FBodyInstance& GetBodyInstance() const override { return BodyInstance; }
};

/**
 * URoadSidewalkToolProperties
 */
UCLASS()
class METAROADMESHBUILD_API URoadSidewalkToolProperties
	: public UMetaRoadBuildSettingsBase
	, public IInteractiveToolPropertyPhysInterface
{
	GENERATED_UCLASS_BODY()

public:
	// Generate the raised sidewalk surfaces. Off = sidewalk lanes produce no mesh, though their curbs still do.
	UPROPERTY(EditAnywhere, Category = Sidewalks, meta = (RebuildSidewalks))
	bool bBuild = true;

#if WITH_EDITORONLY_DATA
	//~ MOVED to UTriangulateRoadToolProperties::OverrideMaterials, which is road-wide and carries both material
	//~ slots. Kept rather than deleted because it is the only copy of what a saved level authored:
	//~ UMetaRoadBuildSettings::PostLoad folds it into the new map, then empties it.
	//~
	//~ THE SUFFIX IS LOAD-BEARING AND NO REDIRECT IS NEEDED -- both halves measured in the generated code.
	//~ UHT strips "_DEPRECATED", so the reflected property is still named "OverrideMaterials" and a saved
	//~ level's tag matches it directly; the suffix only adds CPF_Deprecated, which means READ but never
	//~ WRITE, so the row leaves the package at the next save. Rename this member to anything not ending in
	//~ _DEPRECATED and every saved override is dropped with nothing logged --
	//~ MetaRoad.Migration.MaterialOverrideDeprecatedShape is the assertion that turns that red.
	//~
	//~ A PropertyRedirect could not have done the move anyway: it renames a property INSIDE the struct being
	//~ read, and the destination here is a different object in the PropertySets array.
	UPROPERTY()
	TMap<FRoadZoneType, TObjectPtr<UMaterialInterface>> OverrideMaterials_DEPRECATED;
#endif

	// Collision settings baked into the generated sidewalk mesh.
	UPROPERTY(EditAnywhere, Category = Sidewalks, NonTransactional, meta = (EditCondition = "bBuild", RebuildSidewalks, DisplayName = "Collision"))
	FBodyInstance BodyInstance;

	virtual const FBodyInstance& GetBodyInstance() const override { return BodyInstance; }
};

/**
 * URoadCurbToolProperties
 */
UCLASS()
class METAROADMESHBUILD_API URoadCurbToolProperties
	: public UMetaRoadBuildSettingsBase
	, public IInteractiveToolPropertyPhysInterface
{
	GENERATED_UCLASS_BODY()

public:
	// Generate the curbs swept along sidewalk edges and island rings. Off = no curb mesh; the sidewalk surface
	// itself still builds.
	UPROPERTY(EditAnywhere, Category = Curbs, meta = (RebuildCurbs))
	bool bBuild = true;

	// Use this material for every curb on this road, instead of the one from the Curb Profile. Leave it unset to
	// keep the profile's own material.
	UPROPERTY(EditAnywhere, Category = Curbs, NonTransactional, meta = (EditCondition = "bBuild", RebuildCurbs))
	TObjectPtr<UMaterialInterface> OverrideMaterial;

	// Texture density along the curb, in UV units per centimetre. Curbs have their own mesh and their own UV
	// channel, so Default UV Density does not reach them -- this is the equivalent dial for them.
	UPROPERTY(EditAnywhere, Category = Curbs, meta = (ClampMin = 0.0, ClampMax = 100, EditCondition = "bBuild", RebuildCurbs))
	double CurbsUV0Scale = 0.002;

	// Collision settings baked into the generated curb mesh.
	UPROPERTY(EditAnywhere, Category = Curbs, NonTransactional, meta = (EditCondition = "bBuild", RebuildCurbs, DisplayName = "Collision"))
	FBodyInstance BodyInstance;

	virtual const FBodyInstance& GetBodyInstance() const override { return BodyInstance; }
};

/**
 * URoadMarkToolProperties
 */
UCLASS()
class METAROADMESHBUILD_API URoadMarkToolProperties
	: public UMetaRoadBuildSettingsBase
	, public IInteractiveToolPropertyPhysInterface
{
	GENERATED_UCLASS_BODY()

public:
	// Generate the road markings -- the stripes swept from Road Mark attributes and mark splines. Off = no
	// marking mesh.
	UPROPERTY(EditAnywhere, Category = Marks, meta = (RebuildMarks))
	bool bBuild = true;

	// Use this material for every marking on this road, instead of the one from the Mark Profile. Leave it unset
	// to keep the profile's own material.
	UPROPERTY(EditAnywhere, Category = Marks, NonTransactional, meta = (EditCondition = "bBuild", RebuildMarks))
	TObjectPtr<UMaterialInterface> OverrideMaterial;

	// How far the markings are lifted above the road surface [cm]. Just enough to avoid z-fighting; too much and
	// a stripe visibly floats at a grazing angle.
	UPROPERTY(EditAnywhere, Category = Marks, meta = (ClampMin = 0.0, ClampMax = 100, EditCondition = "bBuild", RebuildMarks))
	double MarkOffset = 3;

	// Collision settings baked into the generated marking mesh. Markings usually want collision disabled.
	UPROPERTY(EditAnywhere, Category = Marks, NonTransactional, meta = (EditCondition = "bBuild", RebuildMarks, DisplayName = "Collision"))
	FBodyInstance BodyInstance;

	virtual const FBodyInstance& GetBodyInstance() const override { return BodyInstance; }
};

/**
 * ULoftingToolProperties
 */
UCLASS()
class METAROADMESHBUILD_API ULoftingToolProperties
	: public UMetaRoadBuildSettingsBase
	, public IInteractiveToolPropertyPhysInterface
{
	GENERATED_UCLASS_BODY()
public:
	// Generate the lofted geometry -- the cross-sections extruded along a lane by Lofting attributes, for
	// bridges, tunnels and walls. Off = no lofted mesh.
	UPROPERTY(EditAnywhere, Category = Lofting, meta = (RebuildLofting))
	bool bBuild = true;

	// Use this material for every lofted surface on this road, instead of the ones from the cross-section items.
	// Leave it unset to keep each item's own material.
	UPROPERTY(EditAnywhere, Category = Lofting, NonTransactional, meta = (EditCondition = "bBuild", RebuildLofting))
	TObjectPtr<UMaterialInterface> OverrideMaterial;

	// Collision settings baked into the generated lofted mesh -- bridges and tunnels usually need it enabled.
	UPROPERTY(EditAnywhere, Category = Lofting, NonTransactional, meta = (EditCondition = "bBuild", RebuildLofting, DisplayName = "Collision"))
	FBodyInstance BodyInstance;

	virtual const FBodyInstance& GetBodyInstance() const override { return BodyInstance; }
};

/**
 * URoadAttributesToolProperties
 */
UCLASS()
class METAROADMESHBUILD_API URoadAttributesToolProperties
	: public UMetaRoadBuildSettingsBase
{
	GENERATED_BODY()

public:
	// Generate the geometry placed along lanes by the Generate attributes -- spline meshes, component and actor
	// templates, guardrails, lamp posts and the like. Off = none of them are produced.
	UPROPERTY(EditAnywhere, Category = Attributes, meta = (RebuildSplineMeshes))
	bool bBuild = true;

	// Draw the reference spline each generated run follows, as a debug line in the viewport. Useful for seeing
	// where geometry will be placed before it appears.
	UPROPERTY(EditAnywhere, Category = Attributes, meta = (EditCondition = "bBuild", RebuildSplineMeshes))
	bool bDrawReferenceSplines = false;
};

/**
 * URoadSnapshotToolProperties
 */
UCLASS()
class METAROADMESHBUILD_API URoadSnapshotToolProperties
	: public UMetaRoadBuildSettingsBase
{
	GENERATED_BODY()

public:
	// Generate the road snapshot -- lane polylines + outer contours stored on the AMetaRoad, used for
	// ZoneGraph navigation, PCG and other consumers. It produces no visible mesh of its own. Off = the
	// stored snapshot is never updated.
	UPROPERTY(EditAnywhere, Category = RoadSnapshot, meta = (RebuildSnapshot))
	bool bBuild = true;

	// Both tolerances below govern the LANE POLYLINES ONLY -- all three chains of every lane (inner edge,
	// centre, outer edge), and nothing else. The outer CONTOURS are walked off the finished mesh and the base
	// mesh IS the mesh, so neither is affected by these: their density comes from Target Edge Length.

	// How far a snapshot lane line may deviate from the true lane curve before another point is added. This
	// one is a SQUARED distance [cm^2], so 100 means 10 cm -- unlike the Triangulation tolerances, which are
	// linear.
	UPROPERTY(EditAnywhere, Category = RoadSnapshot, meta = (EditCondition = "bBuild", RebuildSnapshot, DisplayName = "Lane Chord Tolerance (cm2)"))
	double MaxSquareDistanceFromSpline = 100;

	// The longest a snapshot lane segment may be [cm]: the lane is subdivided until every piece is at or
	// below this, so a dead-straight lane still gets a point at least this often. It is independent of the
	// Triangulation setting of the same name.
	//
	// It is also the resolution limit of everything read along a lane: an S-local feature narrower than this
	// falls BETWEEN stations and is absent entirely (a curb cut is ~200 cm and vanishes at the default 300).
	UPROPERTY(EditAnywhere, Category = RoadSnapshot, meta = (EditCondition = "bBuild", RebuildSnapshot, DisplayName = "Max Lane Segment Length"))
	double MaxSegmentLength = 300;

	// NOTE: NEITHER capture is a toggle here, and both are derived on the ACTOR instead — see the RoadSnapshot
	// factory. The base mesh follows AMetaRoad::bUseWithPCG (or is forced by a Generated Mesh landscape fit),
	// and the landscape mesh follows LandscapeFitMode. A checkbox here could contradict what the actor was
	// told to be used for, and the user hitting that contradiction gets no geometry and no explanation.
};

