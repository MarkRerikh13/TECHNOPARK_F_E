/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "MetaRoadMeshBuild/Geometry/DynamicGraph2.h" // FDynamicGraph2d is a typedef of a template, so it cannot be forward-declared
#include "MetaRoadMeshBuild/Spatial/RoadSegmentIndex.h"

namespace MetaRoad
{

/**
 * FRoadSizingField -- how big a triangle should be AT A GIVEN POINT.
 *
 * The spatial half of FRoadDensityParams: that struct answers "how big", this one answers "how big HERE".
 * Everything narrower is still derived by whoever needs it -- the refiner's RTarget/RPack/DSeg and seed pitch,
 * the row producer's looser 0.45 radius -- exactly as they are derived from the scalar today. This class
 * deliberately exposes ONE number and no ratios: the moment it hands out a packing radius, two producers with
 * genuinely different admission rules start sharing one, which is the bug the per-call FRoadPointAdmission was
 * introduced to kill.
 *
 * SIZE IS A FUNCTION OF DISTANCE TO THE OUTER CONTOUR, and that choice is load-bearing rather than convenient:
 *
 *   h(P) = clamp(FineH + Slope * dist(P, contour), FineH, CoarseH)
 *
 * dist() is 1-Lipschitz, so h is Slope-Lipschitz BY CONSTRUCTION. That is what keeps a bounded minimum angle
 * across the transition without a smoothing pass, an iteration, or a background grid -- see
 * FRoadDensityParams::ResolveGrading for the arithmetic and the resulting angle table. A size function built
 * any other way (a step, a per-polygon constant, a hand-painted mask) has no such bound and slivers the
 * transition.
 *
 * WORLD-ANCHORING SURVIVES, which matters more than it looks: h depends only on geometry, never on polygon
 * order or on which road was built first, so two crossing roads in one scope still agree on every size and the
 * seed lattice still proposes identical nodes for both.
 *
 * THE UNIFORM CASE IS THE SAME OBJECT, not a bypass. An ungraded build is h(P) == CoarseH, so callers keep one
 * code path and an "off" regression cannot hide in a branch nobody exercises. IsGraded() exists only to let a
 * caller skip BUILDING the index, never to pick a different formula.
 *
 * "THE EDGE" IS THE BOUNDARY OF THE DRIVING REGION, not the outline of the pavement -- see BuildForScope. The
 * two coincide only on a road without sidewalks; with one, the outline follows the sidewalk's outer edge while
 * the cross-section bends at the kerb, and density lands where nothing bends. The kerb is an INTERIOR edge, so
 * this is selected by zone GID over all edges rather than by walking a contour.
 *
 * END CAPS ATTRACT NO DENSITY either, by POLYLINE ID (RegionUtils::GatherExemptCapPIDs) -- a cap at a spline
 * end is not an edge of the asphalt, the road continues there. Sharing these rules with the edge profile is
 * the point: if density and the gutter disagreed about what an edge is, the mesh would come out fine where
 * nothing bends and coarse where it does.
 *
 * The PID form rather than the VID-chain form because THIS class is built at two different moments -- once
 * before CompleteArrangement for the conditioner, once after for the seed -- and a PID is the only handle that
 * exists at both. Getting that wrong is not subtle in its symptom: the conditioner conditions the reference
 * line down the middle at the fine size near each spline end, the seed does not match it, and a band of extra
 * vertices appears along the centre line towards the ends.
 *
 * The CLASSIFICATION is shared; the profile's master switch is not. Density is still wanted along a kerb with
 * bEdgeProfile off -- Snap to Ground and the shape of the road want it -- so this asks "is this geometrically a
 * lateral edge", never "is the gutter enabled".
 *
 * KNOWN GAPS (phase 1), both from OpUtils::FindBoundaries, which returns OUTER contours only:
 *   * it deletes holes by construction, so a non-driveable island inside an interchange attracts no density
 *     even though the edge profile gives it a real kerb (that pass uses FMeshRegionBoundaryLoops, which keeps
 *     hole loops);
 *   * an OUTER contour is all it sees, so two roads in one scope that meet end to end still show each other's
 *     caps as contour -- correctly classified as caps, but the joint itself is not measured as an edge.
 */
class FRoadSizingField
{
public:
	/** h(P) == InH everywhere. The state an ungraded build runs in, and the state Build() falls back to when
	 *  there is no contour to measure from. */
	//~ EXPORTED, though the header stays private -- see FRoadDensityParams::FromSettings for why the two fences
	//~ are different things. MetaRoadTests asserts the Lipschitz property of At(), which is the single claim the
	//~ graded angle bound rests on, so it has to call the real one.
	METAROADMESHBUILD_API void SetUniform(double InH);

	/**
	 * Grade from the outer contours of the enclosed region.
	 *
	 * @param Contours  edge chains over Graph vertices, as OpUtils::FindBoundaries produces them.
	 * @param InFineH   size AT the contour.
	 * @param InCoarseH size once the ramp saturates. <= InFineH degenerates to uniform.
	 * @param InSlope   the ramp, already clamped by FRoadDensityParams. <= 0 degenerates to uniform.
	 */
	METAROADMESHBUILD_API void Build(const FDynamicGraph2d& Graph, const TArray<TArray<FIndex2i>>& Contours,
	                              double InFineH, double InCoarseH, double InSlope);

	/** The target edge length at P. Always valid; returns CoarseH when uniform or out of reach. */
	METAROADMESHBUILD_API double At(const FVector2d& P) const;

	double FineH() const { return Fine; }
	double CoarseH() const { return Coarse; }
	double Slope() const { return RampSlope; }

	/** Distance at which the ramp saturates -- past this, At() is CoarseH by construction, which is also why
	 *  the nearest-segment query never searches farther. */
	double Reach() const { return Saturate; }

	bool IsGraded() const { return RampSlope > 0.0 && Fine < Coarse && !Index.IsEmpty(); }

	//~ ---------------------------------------------------------------------------------------------------------
	//~ POWER-OF-TWO LEVELS -- the quantisation BOTH producers share.
	//~
	//~ Neither the seed lattice nor the Aligned station grid can vary continuously: a lattice has one pitch, and
	//~ a station grid has to stay anchored to absolute multiples or neighbouring lanes stop sharing stations.
	//~ Both therefore pick from sizes CoarseH / 2^k, and they MUST pick from the same set -- two independent
	//~ quantisations of the same field would disagree by up to 2x wherever rows meet seeded ground, and the
	//~ packing test would arbitrate that seam instead of the design.
	//~
	//~ Anchored at the COARSE end so the middle of the carriageway -- the largest area -- comes out at exactly
	//~ the size asked for, with the slack pushed to the fine end where erring finer is the right direction.
	//~ ---------------------------------------------------------------------------------------------------------

	/** How many levels span [FineH, CoarseH]. 1 when uniform. */
	METAROADMESHBUILD_API int32 NumLevels() const;

	/** Size of level k: CoarseH / 2^k. Level 0 is the coarse end. */
	METAROADMESHBUILD_API double LevelSize(int32 Level) const;

	/** The level whose half-open band [size, 2*size) contains h(P) -- the coarsest one fine enough here. The
	 *  bands partition the achievable sizes, so this is total and single-valued. */
	METAROADMESHBUILD_API int32 LevelAt(const FVector2d& P) const;

	/** Runaway guard on the level count; 16 spans a 65000x size range, far past anything meaningful. */
	static constexpr int32 MaxLevels = 16;

private:
	FRoadSegmentIndex Index;

	double Fine = 0.0;
	double Coarse = 0.0;
	double RampSlope = 0.0;
	double Saturate = 0.0;
};

struct FRoadDensityParams;
struct FRoadTriangulationData;

namespace SizingField
{
	/** The three arguments FRoadSizingField::Build is given for one stage, in that stage's own unit. */
	struct FSetup
	{
		double FineH = 0.0;
		double CoarseH = 0.0;
		double Slope = 0.0;
	};

	/**
	 * Convert the shared density params into one stage's unit.
	 *
	 * A stage names its own coarse end -- the user's target size for the refiner, the reduced grid PITCH for the
	 * conditioner -- and EVERY term scales with it, not just that end. FRoadDensityParams speaks in the user's
	 * size throughout, so the fine end and the slope are multiplied by CoarseH / UserTargetEdgeLength; the
	 * result is that ratio times the refiner's field at every point rather than only at saturation.
	 *
	 * A named function rather than three lines at the call site because the mixed-unit version of it was a real
	 * defect with three faces, all silent: at the contour the conditioner targeted the UNSCALED fine size while
	 * the rows beside it laid a grid 0.776 times that; the two ends ramped at one slope over different spans, so
	 * the boundary saturated ~30% nearer the kerb than the interior; and once EdgeTriangleSize reached
	 * 0.776 * TriangleSize (120 against 150 -- no ClampMax, and ResolveGrading clamps against the user's size,
	 * not against H) the scaled coarse end fell BELOW the unscaled fine one, Build's InFineH >= InCoarseH guard
	 * fired, and the conditioner dropped to uniform while the refiner stayed graded.
	 *
	 * Exported so MetaRoadTests can assert that last one directly -- it is a pure function of the settings, and
	 * the alternative was a test that re-spelled the conversion it is meant to be checking.
	 */
	METAROADMESHBUILD_API FSetup MakeSetup(const FRoadDensityParams& Density, double CoarseH);

	/**
	 * Build the field a whole stage works in: uniform when grading is off, otherwise graded from the graph's
	 * own outer contours.
	 *
	 * @param CoarseH the coarse end THIS caller works in -- FRoadDensityParams::H for the conditioner (a grid
	 *        pitch) and UserTargetEdgeLength for the refiner (a quality target). They differ by the Aligned
	 *        factor, and conflating them is the one mistake this subsystem already punishes once.
	 *
	 *        It also sets the UNIT of the whole field -- the fine end and the slope are converted with it by
	 *        MakeSetup above, which carries the three ways a mixed-unit field showed up.
	 *
	 * Called once per stage rather than once per scope: the conditioner runs before CompleteArrangement and the
	 * densifier after, and conditioning only SPLITS existing edges, so the contour geometry both stages measure
	 * from is identical. One extra FindBoundaries plus one index build is the price of the two stages staying
	 * independent of each other.
	 */
	void BuildForScope(FRoadSizingField& Out, const FRoadTriangulationData& Data,
	                   const FRoadDensityParams& Density, double CoarseH);
}

} // namespace MetaRoad
