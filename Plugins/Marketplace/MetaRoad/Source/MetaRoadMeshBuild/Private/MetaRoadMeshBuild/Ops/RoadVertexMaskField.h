/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "Misc/EnumClassFlags.h" // ENUM_CLASS_FLAGS / EnumHasAnyFlags -- not pulled in by CoreMinimal
#include "MetaRoadMeshBuild/RoadTriangulationData.h"

namespace MetaRoad
{
	struct FProceduralPolygon;

/**
 * Where the generated UVs stop being continuous.
 *
 * INTERNAL, not a property. The two shipped masks each name a FIXED set, because every entry is a real defect
 * of the mapping rather than a taste setting -- turning one off does not make the road cleaner, it makes that
 * break visible again. A checkbox nobody should ever untick is not a checkbox.
 */
enum class ERoadMaskSource : uint8
{
	None       = 0,
	/** The outer contour of the asphalt. Nothing continues past it, in any layer. */
	RoadEdge   = 1 << 0,
	/**
	 * Two polygons covering this vertex disagree about UV0 in a way a LONGITUDINALLY INVARIANT texture shows:
	 * a different direction, a different rate along or across the road, or a mirror.
	 *
	 * Deliberately NOT the along-the-road phase. V restarts at every spline joint, but sliding a rut along the
	 * road is not readable -- so measuring it masked every ordinary joint, which is the one thing this source
	 * must not do. Spline joints are the PATCH mask's business (SplineCap), not this one's.
	 */
	UVFrame    = 1 << 1,
	/**
	 * A surface mapped WORLD-PLANAR in every layer: crosswalk, chevron, mark-spline island, polygon stamp,
	 * looped road zone. The whole footprint, not just its rim.
	 *
	 * NOT the junction interior, which this used to claim and could never reach: the seeding below asks a
	 * vertex's Infos for a POLYGON with a planar frame, and the interior is the filled gap BETWEEN polygons
	 * that none of them claims -- its vertices offer either nothing or the surrounding LANES' frames, which
	 * are not planar. It is JunctionInterior below, seeded from IslandTIDs.
	 */
	PlanarFill = 1 << 2,
	/**
	 * A lane whose WIDTH is outside the band the rut texture was authored for.
	 *
	 * UV0's U divides the lateral position BY the lane width, so the texture is stretched on a wide lane and
	 * squashed on a narrow one -- and at the tip of a taper, where the width approaches zero, it shears apart
	 * well before it reaches it. Both directions, not just narrow.
	 */
	LaneWidth = 1 << 3,
	/** A real START or END of a road spline -- not an internal section joint, and not a closed lane's loop
	 *  seam (see RegionUtils::FCapRef::bIsLoopSeam). */
	SplineCap  = 1 << 4,
	/**
	 * The junction INTERIOR -- the filled gap between polygons that no FProceduralPolygon claims (the "eye").
	 *
	 * The same KIND of break as PlanarFill: UV0 there is the island's own world-planar map, written by
	 * RegionUtils::WriteIslandUVs, so there is no rut direction anywhere inside it. It is a source of its own
	 * for two reasons, and the first is why the claim in PlanarFill above was never true: the eye is reached
	 * from IslandTIDs, never from a vertex's Infos. The second is that it fades over a RADIUS OF ITS OWN --
	 * a junction is an area several metres across while every other source is a line -- so the op asks for it
	 * in a second ComputeMask call rather than folding it into RutMaskSources.
	 */
	JunctionInterior = 1 << 5,
};
ENUM_CLASS_FLAGS(ERoadMaskSource);

/**
 * The rut mask (UV0): everything that reparameterises the per-lane frame.
 *
 * JunctionInterior is deliberately NOT here even though it lands in this same mask. It fades over its own
 * radius, and the mask is a MAX over seeds of S * smoothstep(1 - d/R) -- so splitting the seeds into two
 * groups and taking the max of the two fields is identical to one field with a per-seed radius, exactly and
 * not approximately. FDriveSurfaceOp makes that second call; see it for the fold.
 */
inline constexpr ERoadMaskSource RutMaskSources =
	ERoadMaskSource::RoadEdge | ERoadMaskSource::UVFrame | ERoadMaskSource::PlanarFill | ERoadMaskSource::LaneWidth;

/** The patch mask (UV1): only where the ALONG-THE-ROAD coordinate restarts. Deliberately NOT RoadEdge -- a
 *  repair belongs at the kerb -- and not UVFrame, across which UV1 is continuous in both axes. */
inline constexpr ERoadMaskSource PatchMaskSources =
	ERoadMaskSource::SplineCap | ERoadMaskSource::PlanarFill;

/**
 * HOW FAR EVERY DRIVE-SURFACE VERTEX IS FROM THE NEAREST UV DISCONTINUITY, along the surface.
 *
 * Replaces the in-place min-erosion FDriveSurfaceOp used to run. That pass was not a fade:
 * `Alpha2 = Min(Alpha2, CubicInterp(Alpha1, 0, Alpha2, 0, d/R))` in VID order means a source at alpha 0
 * MULTIPLIES every neighbour within R by smoothstep(d/R) -- so at the shipped EdgeTriangleSize of 50 cm an
 * alpha-0 vertex one triangle from the kerb crushed the 1.0 edge value to smoothstep(0.25) = 0.16, and at the
 * ClampMin of 10 cm to 0.007. The band did not shift, it disappeared. Worse, the result was a function of
 * vertex NUMBERING rather than of geometry, so it moved whenever density changed. A distance field is what the
 * property's own tooltip always claimed.
 *
 * TRIANGLE EDGES, NOT GRAPH EDGES -- the single mistake that would break this silently. `Data.Triangles` comes
 * from FDelaunay2::GetFilledTriangles over the graph, so an interior Delaunay edge exists only in Triangles;
 * and every refinement vertex is inserted with InsertNewIsolatedPointUnsafe, i.e. with NO graph edges at all.
 * A field walked over GetGraph() cannot reach a refined interior vertex, and inside a lane the inside and
 * outside boundary chains are joined only at the caps -- so a cap seed would propagate as two thin lines along
 * the kerbs and nothing else.
 *
 * DETERMINISTIC BY CONSTRUCTION. Everything accumulated over FArrangementVertex3d::Infos -- a TMap keyed by
 * POINTER -- is a max or an OR, and the Dijkstra breaks ties on ascending VID, so the result is a function of
 * geometry alone.
 */
class FRoadVertexMaskField
{
public:
	/** What the SEEDING needs to know. Bundled because it is the constructor's third, fourth and fifth
	 *  unrelated scalar; the strengths that shape the seeds afterwards live in FSourceStrengths below. */
	struct FSeedParams
	{
		/**
		 * The band of lane widths [cm] the rut texture is authored for. A lane inside it seeds nothing.
		 *
		 * Outside it the texture is squashed (narrower) or stretched (wider) by exactly the ratio, because
		 * UV0's U is the lateral position DIVIDED BY this width -- so the band is a statement about the
		 * texture, not about the road.
		 */
		double LaneWidthMin = 300.0;
		double LaneWidthMax = 450.0;
		/** How far past either end of the band the strength ramps from nothing to full [cm]. */
		double LaneWidthFalloff = 150.0;

		ERoadSeamMaskExtent SeamExtent = ERoadSeamMaskExtent::OverlapArea;
	};

	/**
	 * @param SurfacePolys  RegionUtils::GatherSurfacePolygonsSorted<FRoadZoneDriving>, which the op already has
	 * @param IslandTIDs    RegionUtils::GetFilledIslandTriangles, which the op already has
	 */
	FRoadVertexMaskField(const FRoadTriangulationData& InData,
	                      const TArray<const FProceduralPolygon*>& SurfacePolys,
	                      const TArray<int>& IslandTIDs,
	                      const FSeedParams& SeedParams);

	/**
	 * Per-source strength dials, for the sources whose full strength is an ART CALL rather than a measurement.
	 *
	 * The other three are not here and must not be: UVFrame is a measured disagreement, LaneWidth is a measured
	 * width, and SplineCap is a fact about the road's topology. Scaling those would be scaling away a defect
	 * rather than choosing a look.
	 */
	struct FSourceStrengths
	{
		/** Inside a crosswalk / chevron / stamp the mapping genuinely IS unrelated -- but an author may still
		 *  want a faint rut to carry visually across one. */
		float PlanarFill = 1.0f;

		/**
		 * The junction interior, and it is 0 here where PlanarFill is 1.
		 *
		 * Not an oversight and not a different opinion about the same surface: the eye was never seeded at all
		 * (see ERoadMaskSource::JunctionInterior), so any non-zero default would change every junction of every
		 * existing road on its next build. It is an art call either way -- the eye's mapping IS unrelated, so
		 * masking it is defensible, and a road authored against the old behaviour is equally so.
		 *
		 * ZERO IS A WEIGHT HERE, NOT A SWITCH: the authoring side carries a flag of its own
		 * (FRoadRutMask::bMaskJunctionInterior) and collapses it into this number at the boundary, so nothing
		 * in this file branches on it.
		 */
		float JunctionInterior = 0.0f;

		/**
		 * The outer edge of the asphalt is NOT a UV0 discontinuity: U runs 0..1 across a lane, reaches 1 at the
		 * kerb, and the surface simply ends -- there is nothing beyond it to disagree with. This source exists
		 * only because the pass it replaced had it, where it meant "wear fades towards the kerb", which is a
		 * look and not a fix.
		 *
		 * It is also the one source that does not fire consistently: FindBoundaries returns OUTER contours only,
		 * so on a road WITHOUT pavements the contour is the kerb and the whole edge is seeded, while on a road
		 * WITH them the contour is the pavement's outer edge -- which belongs to no driving polygon -- and the
		 * carriageway gets no edge seed at all. 0 turns it off and leaves a pure seam mask.
		 */
		float RoadEdge = 1.0f;

		/**
		 * How the MEASURED frame disagreement is turned into a mask depth: below IgnoreBelow it is not a seam
		 * at all, at or above FullAbove it is masked at full strength, and between the two it ramps.
		 *
		 * Without this the depth IS the measurement, so a seam was only ever as dark as the angle two roads
		 * happened to meet at -- two roads crossing at 27 degrees measured 0.45 and came out half-masked beside
		 * an identical junction at 90 degrees that came out black. Measured on a real road, the disagreement is
		 * strongly BIMODAL (1290 seeds under 0.1, 627 over 0.9, only ~1200 spread across the middle), so the
		 * scale in between was buying almost nothing while making every shallow junction look unfinished.
		 *
		 * A ramp rather than a bare threshold, deliberately: on borderline geometry a threshold flips between
		 * builds, so the same junction would darken and lighten from an unrelated edit to a spline.
		 */
		float SeamIgnoreBelow = 0.0f;
		float SeamFullAbove   = 1.0f;
	};

	/** Seed strength per VID in [0,1] for one source set. Exposed so a test can recompute the answer a different
	 *  way from the field under test. */
	void GatherSeeds(ERoadMaskSource Sources, const FSourceStrengths& Strengths, TArray<float>& OutStrength) const;

	/** 1 at a full-strength seed, 0 further than FadeDistance from every seed, smoothstep between. */
	void ComputeMask(ERoadMaskSource Sources, double FadeDistance, const FSourceStrengths& Strengths,
	                 TArray<double>& OutMask) const;

	/** Vertices in the field's domain (= the arrangement's vertex count). */
	int32 Num() const { return AdjStart.Num() > 0 ? AdjStart.Num() - 1 : 0; }

private:
	const FRoadTriangulationData& Data;

	// Per-VID seed strengths in [0,1], one array per source. Kept separate rather than pre-combined because
	// the two masks subscribe to different subsets and each pays only for the ones it names.
	TArray<float> SEdge;
	TArray<float> SFrame;
	TArray<float> SPlanar;
	TArray<float> SWidth;
	TArray<float> SCap;
	TArray<float> SIsland;

	// CSR adjacency over the DOMAIN triangles. AdjStart is NumVerts + 1 entries.
	TArray<int32> AdjStart;
	TArray<int32> AdjTo;

	//~ Diagnostics only (meta.road.LogVertexMaskStats). WHICH of the five UVFrame terms won at each vertex,
	//~ and how the seed strengths are distributed -- the two things a screenshot cannot show and that decide
	//~ whether a weak mask is a weak MEASUREMENT or a narrow radius.
	enum EFrameTerm : uint8 { Term_U = 0, Term_Dir, Term_Rate, Term_Grad, Term_Inv, Term_Count };
	int32 FrameTermWins[Term_Count] = {};
	/** Seed-strength histogram for UVFrame, ten buckets of 0.1. */
	int32 FrameStrengthBuckets[10] = {};
};

} // namespace MetaRoad
