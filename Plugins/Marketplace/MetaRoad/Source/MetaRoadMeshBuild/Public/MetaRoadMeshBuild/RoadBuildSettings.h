/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "Engine/EngineTypes.h" // TEnumAsByte<ECollisionChannel>
#include "RoadBuildSettings.generated.h"

/**
 * Which component of a vertex color one mask channel writes into.
 *
 * Placed HERE rather than in the authoring header: FRoadSurfaceLayerParams / FRoadDecalsLayerParams carry it,
 * and the build core must not depend on Private/MetaRoadMeshBuild/ToolPropertySets.h. Same file and same precedent
 * as ERoadOverlapStrategy below, and RoadLayerParams.h already includes this header -- so the /Script path is
 * unchanged and no redirect is owed for the placement.
 */
UENUM()
enum class ERoadVertexColorComponent : uint8
{
	Red   = 0,
	Green = 1,
	Blue  = 2,
	Alpha = 3
};

/**
 * How much of a place where two roads meet the rut mask covers.
 *
 * Both are legitimate looks, which is why this is a mode and not a fix: a junction is genuinely a region where
 * no rut direction is right, and it is also genuinely a pair of lines where one road's surface starts.
 */
UENUM()
enum class ERoadSeamMaskExtent : uint8
{
	/** The whole area two roads share -- the junction comes out solid. */
	OverlapArea = 0,
	/** Only where the set of roads covering the surface CHANGES: the outline of that shared area, i.e. the
	 *  lines one road's edge draws across the other. The middle of the junction keeps its rut. */
	SeamLines = 1,
};

UENUM()
enum class ERoadOverlapStrategy : uint8
{
	UseMaxZ = 0,
	UseMinZ = 1,
	// Snap every generated vertex onto the landscape / world geometry beneath it via a downward line trace.
	SnapToGround = 2 UMETA(DisplayName = "Snap to Ground"),
};

/**
 * ONE MASK CHANNEL of the drive surface's vertex colour: whether to write it, where, and how far it fades.
 *
 * The rut mask (UV0) and the patch mask (UV1) have exactly this shape and differ only in WHAT SEEDS them, so
 * they share the struct rather than two parallel sets of five properties. That is also what collapsed the
 * per-field plumbing: the authoring set, FRoadSurfaceLayerParams and FDriveSurfaceOp all hold this one type,
 * so adding a dial to a mask is one line in one place instead of five lines in five files.
 *
 * THE FIVE ROWS CARRY AN EXPLICIT DisplayPriority, and that is not decoration. A struct property's children
 * are enumerated with TFieldIterator, which walks a DERIVED struct's own properties BEFORE its super's -- so
 * in FRoadRutMask the sources came out above the switch that turns the mask on, which is exactly backwards.
 * PropertyEditorHelpers::OrderPropertiesFromMetadata (ItemPropertyNode.cpp) sorts struct members by this tag,
 * so the shape stays first whatever a derived struct adds.
 *
 * Here rather than in the authoring header for the same reason ERoadVertexColorComponent is: the build core
 * carries it and must not depend on Private/MetaRoadMeshBuild/ToolPropertySets.h. Same precedent as
 * FRoadSurfaceNoiseField -- a value type the authoring layer edits and the build reads.
 */
USTRUCT()
struct FRoadVertexMaskChannel
{
	GENERATED_BODY()

	// Write this mask. Off = its component keeps the base colour.
	UPROPERTY(EditAnywhere, Category = "Vertex Color", meta = (DisplayPriority = 1, RebuildDriveSurface))
	bool bCompute = true;

	// Which component it writes into. The two masks may not share one -- picking the other's moves that one to
	// the first free component, visibly (URoadSurfaceToolProperties::PostEditChangeProperty).
	UPROPERTY(EditAnywhere, Category = "Vertex Color", meta = (DisplayPriority = 2, EditCondition = "bCompute", RebuildDriveSurface))
	ERoadVertexColorComponent Component = ERoadVertexColorComponent::Red;

	// The value held away from every seam.
	//
	// RAW numbers, not colours: they reach the material verbatim. The mesh build's linear-to-sRGB and the
	// static-mesh build's sRGB-to-linear cancel, so nothing rescales them.
	UPROPERTY(EditAnywhere, Category = "Vertex Color", meta = (DisplayPriority = 3, ClampMin = 0.0, ClampMax = 1.0, EditCondition = "bCompute", RebuildDriveSurface))
	float Value = 1.0f;

	// The value held AT a seam. Swap it with the one above to invert the mask -- there is no invert flag,
	// because two numbers already are one.
	UPROPERTY(EditAnywhere, Category = "Vertex Color", meta = (DisplayPriority = 4, ClampMin = 0.0, ClampMax = 1.0, EditCondition = "bCompute", RebuildDriveSurface))
	float AtSeam = 0.0f;

	// How far from a seam the mask reaches [cm], measured ALONG THE SURFACE -- so the band is this wide at any
	// mesh density, and it wraps around a junction interior instead of jumping the gap.
	//
	// There is no "0 = off": 1 cm IS a hard mask, honestly spelled.
	UPROPERTY(EditAnywhere, Category = "Vertex Color", meta = (DisplayPriority = 5, ClampMin = 1, EditCondition = "bCompute", RebuildDriveSurface))
	double SmoothRadius = 200;

	/**
	 * The PATCH mask's defaults, in ONE place.
	 *
	 * The struct's own defaults are the rut mask's, so the patch's three differences have to be authored
	 * somewhere -- and FRoadLayerParams' contract is that the bundle's defaults mirror the CDO's. Two copies
	 * of "Blue, 1000, off" would be two things to keep in step; this is one.
	 */
	static FRoadVertexMaskChannel PatchDefaults()
	{
		FRoadVertexMaskChannel Out;
		Out.bCompute = false;
		Out.Component = ERoadVertexColorComponent::Blue;
		// Much larger than the rut mask's, and that is arithmetic rather than taste: at the shipped scales UV1
		// tiles every 1000 cm against UV0's 400 cm, so a fade shorter than a tile reads as a shape of its own
		// instead of as a blend.
		Out.SmoothRadius = 1000;
		return Out;
	}
};

/**
 * THE RUT MASK (UV0) -- the channel plus the sources that seed it.
 *
 * Only this one has sources worth authoring: the patch mask's are facts about the road's topology (a spline
 * really does end there) while these are a measurement with a threshold, a statement about the TEXTURE's
 * authored width, and two per-source strengths that are art calls.
 */
USTRUCT()
struct FRoadRutMask : public FRoadVertexMaskChannel
{
	GENERATED_BODY()

	// How much of a place where two roads meet the mask covers.
	//
	// Overlap Area fills the whole region the two share, so a junction comes out solid. Seam Lines masks only
	// the OUTLINE of that region -- the lines one road's edge draws across the other -- and leaves the rut
	// running through the middle of the junction.
	//
	// Neither is more correct: a junction really is a region where no single rut direction is right, and it
	// really is also a pair of lines where one surface starts. Pick by what the rut texture looks like.
	UPROPERTY(EditAnywhere, Category = "Vertex Color", meta = (EditCondition = "bCompute", RebuildDriveSurface))
	ERoadSeamMaskExtent SeamExtent = ERoadSeamMaskExtent::OverlapArea;

	// Below this much disagreement between two surfaces, there is no seam and nothing is masked [0..1].
	//
	// The mask MEASURES how badly two surfaces meeting at a vertex disagree about UV0 -- mostly the angle
	// between them, so two roads crossing at 90 degrees measure 1.0 and a shallow merge measures much less.
	// Raise this to stop faint disagreements from tinting the road at all.
	UPROPERTY(EditAnywhere, Category = "Vertex Color", meta = (ClampMin = 0.0, ClampMax = 1.0, EditCondition = "bCompute", RebuildDriveSurface))
	float SeamIgnoreBelow = 0.1f;

	// At or above this much disagreement the seam is masked at FULL strength [0..1]; between the two it ramps.
	//
	// A SEAM IS A SEAM: without this the depth of the mask was the measurement itself, so an identical junction
	// came out black at 90 degrees and half-masked at 27 -- which reads as the shallower one being unfinished
	// rather than as a deliberate difference. Set it to 1.0 to go back to that, i.e. depth = measurement.
	UPROPERTY(EditAnywhere, Category = "Vertex Color", meta = (ClampMin = 0.0, ClampMax = 1.0, EditCondition = "bCompute", RebuildDriveSurface))
	float SeamFullAbove = 0.5f;

	// The band of lane widths the rut texture is authored for [cm] -- a lane this wide or wider is not masked.
	//
	// UV0's U is the position across the lane DIVIDED BY the lane width, so the rut is squashed on a narrower
	// lane and stretched on a wider one. This pair says which widths that distortion is acceptable at; it is a
	// statement about the TEXTURE, not about the road.
	//
	// The narrow end also covers the tip of every taper, where the width runs to zero and the mapping shears
	// apart -- and tapering a lane from zero is the recommended way to open one mid-road, so that is the normal
	// case rather than an edge case.
	UPROPERTY(EditAnywhere, Category = "Vertex Color", meta = (ClampMin = 0, EditCondition = "bCompute", RebuildDriveSurface))
	double LaneWidthMin = 300;

	// The wide end of that band [cm]. Below Lane Width Min this collapses to a single width rather than
	// masking everything.
	UPROPERTY(EditAnywhere, Category = "Vertex Color", meta = (ClampMin = 0, EditCondition = "bCompute", RebuildDriveSurface))
	double LaneWidthMax = 450;

	// How far past either end of that band the mask ramps from nothing to full strength [cm].
	//
	// With the shipped 300-450 band and 150 here, a 150 cm lane is fully masked, a 225 cm one half masked, and
	// anything from 300 to 450 not at all.
	UPROPERTY(EditAnywhere, Category = "Vertex Color", meta = (ClampMin = 1, EditCondition = "bCompute", RebuildDriveSurface))
	double LaneWidthFalloff = 150;

	// How strongly the OUTER EDGE of the asphalt pulls the mask towards its seam value [0..1].
	//
	// OFF BY DEFAULT, because the edge of the road is NOT a break in UV0: U runs 0..1 across a lane, reaches 1
	// at the kerb, and the surface simply ends there -- nothing continues past it to disagree with, so there is
	// nothing to hide. The mask is for seams, and this is the one source that is not one.
	//
	// Turn it up to get the old look, where the whole outline was darkened so wear faded towards the kerb. Two
	// things to know before doing that. It is a LOOK rather than a fix, so a material is free to do the same
	// thing from Distance To Edge instead. And it does not fire consistently: the outline it uses is the outer
	// contour of the whole paved area, so a road WITHOUT pavements gets the band along its kerb, while on a road
	// WITH them the contour is the pavement's outer edge and the carriageway gets no band at all.
	UPROPERTY(EditAnywhere, Category = "Vertex Color", meta = (ClampMin = 0.0, ClampMax = 1.0, EditCondition = "bCompute", RebuildDriveSurface))
	float RoadEdgeStrength = 0.0f;

	// Fade the rut out over the JUNCTION INTERIOR -- the filled middle of a junction, the area enclosed by
	// roads that belongs to no lane of its own.
	//
	// There is genuinely no rut there: that surface is mapped world-planar, with no lane to run along, so a
	// wear texture drawn on it at full strength is the brightest thing in the junction sitting exactly where
	// the traffic crosses in every direction.
	//
	// OFF BY DEFAULT because the interior was not masked at all before this source existed -- any other
	// default would repaint every junction of every existing road on its next build.
	//
	// A FLAG rather than "strength 0 means off": the zero would have switched behaviour, not merely weighed
	// nothing -- it gates the radius below and skips a whole pass in FDriveSurfaceOp -- and this project's
	// rule is that a mode never hides inside a number. Contrast Road Edge Strength and Planar Fill Mask
	// Strength, whose zeros nothing branches on: they are convex weights that genuinely contribute nothing.
	//
	// ITS OWN ROW, not InlineEditConditionToggle: the two properties it gates use a COMPOUND edit condition
	// ("bCompute && bMaskJunctionInterior"), and the details panel draws the inline checkbox only for a bare
	// bool name -- with the toggle meta the row was hidden AND no checkbox appeared, so the flag could not be
	// switched from the UI at all.
	UPROPERTY(EditAnywhere, Category = "Vertex Color", meta = (EditCondition = "bCompute", RebuildDriveSurface))
	bool bMaskJunctionInterior = false;

	// How strongly it is faded [0..1]. 1 = the interior reaches the mask's At Seam value outright, which is the
	// honest default for a surface with no rut direction in it at all.
	UPROPERTY(EditAnywhere, Category = "Vertex Color", meta = (ClampMin = 0.0, ClampMax = 1.0, EditCondition = "bCompute && bMaskJunctionInterior", RebuildDriveSurface))
	float JunctionInteriorStrength = 1.0f;

	// How far past the interior's edge that fade reaches [cm]. The interior itself is masked evenly; this is
	// the halo AROUND it, over which the rut comes back in on the lanes.
	//
	// ITS OWN RADIUS, deliberately not Smooth Radius. That one is calibrated for seams, which are LINES; a
	// junction interior is an AREA several metres across, and a halo sized for a seam reads as an outline drawn
	// around the middle of the junction rather than as wear thinning out. Sharing one number would also mean
	// you cannot soften a junction without smearing every lane-to-lane seam on the road.
	//
	// THE HALO IS ONLY AS SMOOTH AS THE SURFACE IS DENSE. The colour lives on vertices, so the fade is drawn by
	// whatever vertices happen to lie under it -- measured on the test junction, one edge leaving the eye is
	// 436 cm long, and across it a perfectly correct 500 cm fade drops almost its whole amplitude in one step
	// because there is no vertex in between. Same caveat as the cross-section gutter: if the transition looks
	// hard, lower Target Edge Length (or Edge Target Edge Length) before suspecting this number.
	UPROPERTY(EditAnywhere, Category = "Vertex Color", meta = (ClampMin = 1, EditCondition = "bCompute && bMaskJunctionInterior", RebuildDriveSurface))
	double JunctionInteriorFadeRadius = 500;
};

namespace MetaRoad
{

/**
 * FRoadSeamSmoothing
 *
 * Confines the cotan smoothing to the SEAMS it exists to remove, instead of letting it filter the whole
 * surface.
 *
 * The pass is documented — in its own tooltip — as removing the creases where several splines meet, and
 * `Splines.Num() > 1` was the only thing standing in for "is there a seam here". That proxy fails in the
 * case that matters: two roads in one actor that never touch have no seam at all, and the filter bent both
 * of them anyway. Measured on a user's scene with no seam anywhere — the outline held (the solver cannot
 * move it) while the middle of the road dropped 138 cm, which is what reads as the edges being wrong.
 *
 * With this on, a vertex far from every seam is PINNED to its authored height rather than smoothed
 * weakly — the difference between "a gentler version of the bug" and "not the bug".
 */
struct FRoadSeamSmoothing
{
	/** Off = the filter runs over the whole surface, which is what the build has always done. */
	bool bEnabled = false;

	/** How far from a seam the smoothing still reaches, in cm. Past it the authored profile is kept exactly. */
	double RadiusCm = 1000.0;
};

/**
 * FRoadBuildSettings
 *
 * The knobs that steer HOW the base mesh is built but are not part of the result, so no downstream op can
 * read them back (that is what FRoadTriangulationParams is for -- it rides along inside the result).
 *
 * Grouped rather than left loose on the operator because MetaRoad::BuildStages takes them: a stage is a
 * function of (data, settings), not of the operator object, and keeping that signature honest is what stops
 * the stages growing a dependency on FRoadTriangulationOp itself.
 *
 * Defaults mirror the authoring property set (UTriangulateRoadToolProperties) field for field, so a build
 * driven with no authored settings behaves exactly like one built on that set's CDO.
 */
struct FRoadBuildSettings
{
	ERoadOverlapStrategy OverlapStrategy = ERoadOverlapStrategy::UseMaxZ;
	double OverlapRadius = 500;
	double OverlapBlendHeight = 60;
	double SidewalkCapToleranceSq = 1.0;
	double VertexSnapTol = 0.01;
	bool bSmooth = true;
	float SmoothSpeed = 0.1f;
	float Smoothness = 0.5f;
	FRoadSeamSmoothing SeamSmoothing;
	bool bDrawBoundaries = false;

	// Ground-snap parameters (OverlapStrategy == SnapToGround only). Consumed by the game-thread pass
	// FRoadComputePipeline::ApplyGroundSnap, not by the build stages -- carried here because they are
	// build-only knobs of the same kind as OverlapStrategy itself.
	TEnumAsByte<ECollisionChannel> SnapTraceChannel = ECC_WorldStatic;
	double SnapTraceHeightAbove = 1000;
	double SnapTraceDepthBelow = 10000;
	double SnapGroundOffset = 0;
	bool bSnapTraceComplex = true;
	bool bSmoothAfterSnap = false;
};

} // namespace MetaRoad
