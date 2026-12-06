/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "Containers/ArrayView.h"
#include "Misc/Optional.h"
#include "DecalClaimTable.h"
#include "DecalKeys.h"
#include "DecalOverlapStats.h"

namespace MetaRoad
{
	struct FRoadTriangulationData;
	struct FProceduralPolygon;
	struct FDecalEndKinship;

/**
 * THE REPORT. What the cut did, for the build log and the tests: counts, sites, the seam by kind, and the
 * histogram of what survived. Filled by the passes as they run, then measured once more after the table
 * commits. Nothing in the build reads it back -- the mesh comes from the table and the plan.
 */
struct FDecalCutReport
{
	/** Lanes that came through with nothing taken from them, against the total that wanted to be drawn: the
	 *  direct measure of "as many uncut ruts as possible", and the number that says whether the placement order
	 *  is earning its keep. */
	int32 IntactLanes = 0;
	int32 TotalLanes = 0;

	/**
	 * HARD EDGES. Borders where a lane stops with its colour still at full strength, split by cause because the
	 * three look identical on screen: AtCut, the lane wanted the neighbour and lost it -- the fade covers these,
	 * so anything above zero is a hole in the fade; AtOwnBorder, the lane never claimed the neighbour (it ends
	 * there, or its zone stops being a decal zone) -- a gap the cut never looks at, not a bug; Withheld, lost,
	 * and the fade rule left the seam hard on purpose (see AccumulateSeamFade).
	 */
	int32 HardEdgesAtCut = 0;
	int32 HardEdgesAtOwnBorder = 0;
	int32 HardEdgesWithheld = 0;

	/**
	 * Where each cut landed, in world space: one entry per dropped region of one lane, biggest first, so the
	 * seams the build made can be checked against the seams a user is looking at. Reported by the build, capped
	 * when logged.
	 */
	struct FCutSite
	{
		FVector Centre = FVector::ZeroVector; // of the dropped region
		double SizeCm = 0.0;                  // its bounding diagonal
		int32 Slot = INDEX_NONE;              // WHOSE rut was cut there -- the one name that turns a site into a diagnosis
		TArray<int32> TIDs;                   // the region itself, so the report can ask what still draws there
	};
	TArray<FCutSite> CutSites;

	/** What ships of the rest: how many lanes lost something, into how many separate runs they were left, and
	 *  the shortest of those. A shortest run of many metres means the remaining breaks are structural -- a lane
	 *  crossing a junction core cannot be both continuous and inside a local limit -- and no threshold or
	 *  ordering reaches them. */
	int32 CutLanes = 0;
	int32 SurvivingRuns = 0;
	double ShortestRunCm = 0.0;

	/**
	 * SHORT CUTS. Regions too short to be worth a hole, drawn after all, and the claims in them: the exact
	 * amount by which the cap is exceeded on their account. Zero unless PlanDecalCut was given a length to
	 * restore under. Pinned by MetaRoad.Decal.ShortCutsRestored. [D3]
	 */
	int32 RestoredRegions = 0;
	int32 RestoredClaims = 0;
	/** The regions given back, in the same shape as CutSites, so the log can say whose and where. */
	TArray<FCutSite> RestoredSites;
	/** Short regions not given back because kept survivors draw the same rut over most of them: a hidden hole
	 *  is no hole, and the claims would only stack. [D3] */
	int32 RestoreSkippedHidden = 0;

	/**
	 * THE CEILING. Claims a rule wanted to give back over the cap and could not, because the triangle already
	 * carried cap + 1. At a cap of N a special, rare case may reach N + 1, never more: the exceptions (tails,
	 * short cuts) stack once on the cap and never on one another. Counted across all of them. [D2]
	 */
	int32 HeldAtCeiling = 0;

	/**
	 * TAILS. Claims kept over the cap so that no lane's rut is severed from a joint it leaves: a lane whose rut
	 * no longer leaves one of its rings gets its dropped ground back within a tail's length of that ring, unless
	 * a rut already leaves that joint in its direction -- one tail per joint and direction is all a joint needs.
	 * Zero unless PlanDecalCut was given a tail length. Pinned by MetaRoad.Decal.TailsAtJoints. [D5]
	 */
	int32 TailRegions = 0;
	int32 TailClaims = 0;
	TArray<FCutSite> TailSites;

	/**
	 * WHOLE WIDTH. Claims cut away because the lane had only a strip of its width there: a lane is drawn only
	 * where it lacks at most half a track of its width, the strips beside its sisters go, and the lane resumes
	 * across a seam faded like any rut ending. The ground given up stays bare and is not a short cut to give
	 * back. Pinned by MetaRoad.Decal.CapOneSeams. [D6]
	 */
	int32 WholeWidthLanes = 0;
	int32 WholeWidthClaims = 0;
	TArray<FCutSite> WholeWidthSites;

	/**
	 * THE SEAM, segment by segment, by what the fade across it can do -- see AccumulateSeamFade for the rule.
	 * The three uncompensated kinds exist only where no survivor shares the victim's side of the seam, which is
	 * every seam at a cap of 1 and almost none at a cap of 2; the counts are how a reader tells whether a change
	 * at cap 1 touched cap 2 at all.
	 */
	int32 SeamSegments = 0;
	int32 SeamSegmentsCompensated = 0; // a survivor takes up the fade: faded in full
	int32 SeamSegmentsAlongLane = 0;   // uncompensated, beside a nearly parallel survivor: its own vertices faded
	int32 SeamSegmentsContinued = 0;   // uncompensated, the survivor beyond continues the rut: not faded
	int32 SeamSegmentsEnding = 0;      // uncompensated, a stranger crossing beyond: faded over the cut's radius
	int32 SeamSegmentsUnjudged = 0;    // chords with no kept triangle across: counted, carry no fade of their own [D25]

	/** The fade beside a nearly parallel survivor lives on the seam's own vertices, each in proportion to how
	 *  much of its width the lane is missing there: how many carried it, and their fades summed, for a mean in
	 *  the log. */
	int32 ParallelSeamVertices = 0;
	double ParallelSeamFadeSum = 0.0;

	/** Ring vertices of a cut lane that an uncompensated fade reached and was refused at: a lane's end is a
	 *  handover, exact by the end rules, and dimming it against the next lane's start is a step. */
	int32 RingVerticesSpared = 0;

	/** Every uncompensated seam segment, for the dump: where it is, whose, how it lies to the victim's lane,
	 *  and what the rule made of it. Empty where every seam is compensated. */
	struct FSeamReport
	{
		FVector Mid = FVector::ZeroVector;
		int32 Victim = INDEX_NONE;
		int32 Survivor = INDEX_NONE;   // the survivor beyond that lies closest to the victim's direction
		float EdgeAngleDeg = -1.0f;    // the segment against the victim's lane: 0 along it, 90 across it; -1 unknown
		float LaneAngleDeg = 90.0f;    // the victim's lane against that survivor's
		float Continued = 0.0f;
		float Weight = 0.0f;
		float Crossing = 1.0f;         // 0 beside a parallel survivor (tip fade), 1 under one that crosses (distance fade)
	};
	TArray<FSeamReport> UncompensatedSegments;

	/** Measured after the table commits: the claims the cut refused to emit (the table's Dropped set), and the
	 *  (decal, vertex) pairs the seam fade touched -- zero with no cut, or with the fade radius at 0. */
	int32 DroppedClaims = 0;
	int32 SeamFadedVertices = 0;
	/** The overlap histogram over the survivors, and how many triangles carry more than cap + 1: zero by
	 *  construction (see HeldAtCeiling), checked on every build. [D2] */
	FDecalOverlapStats AfterCut;
	int32 TrianglesAboveCeiling = 0;

	double ParallelSeamMeanFade() const { return ParallelSeamVertices > 0 ? ParallelSeamFadeSum / ParallelSeamVertices : 0.0; }
};

/**
 * THE DECISION, in two places: which claims are not emitted is the claim table's Dropped set; how the survivors
 * are dimmed towards the cut is the seam fade here. Everything else the cut found out is the Report.
 */
struct FDecalCutPlan
{
	/**
	 * (decal, vertex) -> how much this lane is faded there by the cut alone: 1 right at the cut edge, falling to
	 * 0 a radius inside the part that survived. Without it a cut is a hard line across the asphalt, the lane at
	 * full strength up to the last triangle it kept. Mixed into the overlap weakening with `max`, so whichever
	 * reason weakens the decal most is the one that shows.
	 */
	TMap<FDecalLaneVertexKey, float> SeamFade;

	/** (decal, vertex) faded only by uncompensated segments, so the sum there is meant to fall. The partition
	 *  probe counts these apart from the seams whose sum is supposed to hold. */
	TSet<FDecalLaneVertexKey> UncompensatedFade;

	/** What the cut did, for the log and the tests -- see FDecalCutReport. */
	FDecalCutReport Report;
};

/**
 * COINCIDENCE. How far apart two ruts may sit and still count as one rut. Scaled to the width of a track, the
 * division between two ruts ends where the ruts stop overlapping; off, it falls off over the lane width
 * (`1 - |dAlpha0|`, zero once the two lane frames are a whole lane apart), and a track width equal to the lane
 * width reproduces that fall-off. A parameter, like the lane-width band the texture is assumed to be authored
 * to. Pinned by MetaRoad.Decal.CoincidenceByTrackWidth. [D7]
 */
struct FDecalRutCoincidenceRule
{
	bool bScaleToTrackWidth = true;
	double TrackWidthCm = 50.0;

	/**
	 * ANGLE. Ruts that cross at an angle are two ruts, not one. The fall-off above is about how far apart two
	 * lane frames sit and says nothing about their direction; at a crossing it would divide the corners where
	 * one lane's edge crosses the other's, both textures empty there. Gated by the angle between the two lanes'
	 * tangents at the vertex: whole below half CrossingAngleDeg, gone at the angle, so two tracks crossing
	 * simply cross, darker where they meet. Pinned by MetaRoad.Decal.CoincidenceByAngle. [D7]
	 */
	bool bGateByAngle = true;
	double CrossingAngleDeg = 20.0;

	/** Two ruts are one rut here when their coincidence reaches this: the cut's "does a survivor already draw
	 *  this rut" and the tails' "is this direction already represented" both ask with it. */
	static constexpr float CoincidentFloor = 0.9f;

	/** How much two lanes meeting at AngleDeg are crossing rather than running together, in [0,1]: 0 up to half
	 *  the crossing angle, 1 at the angle, smooth between. The one spelling of the ramp the share's gate and the
	 *  seam's fade both use, so the two agree about what is one rut and what is two. */
	double CrossingOf(double AngleDeg) const
	{
		const double Half = 0.5 * CrossingAngleDeg;
		return Half > 0.0 ? FMath::SmoothStep(0.0, 1.0, FMath::Clamp((AngleDeg - Half) / Half, 0.0, 1.0)) : 1.0;
	}
};

/**
 * How much two decals land on one another at one vertex, in [0,1]. `FRoadVertexInfo::Alpha0` is the U of UV0
 * -- where across the lane the texture is sampled -- so two decals paint the same texel exactly when their
 * Alpha0 agree: fully coincident gives 1, opposite edges 0. UNSET where there is no lateral lane coordinate to
 * compare, because either polygon is not a lane or has no frame at this vertex: the share reads that as 1
 * (divide; nothing says otherwise), the cut and its report as 0 (not the same rut: nothing hidden, no direction
 * represented) [D27]. The one spelling the share and the cut both ask, so the two cannot drift; over what
 * distance it falls off, and the angle gate, are the rule's business -- see FDecalRutCoincidenceRule.
 */
TOptional<float> DecalRutCoincidence(
	const FRoadTriangulationData& Data,
	const FProceduralPolygon* A,
	const FProceduralPolygon* B,
	int32 VID,
	const FDecalRutCoincidenceRule& Rule);

/** What was measured about one seam segment: whether it borders kept ground of the victim at all, whether a
 *  survivor draws both its sides, and -- read only when it is an uncompensated border, since measuring costs a
 *  lane tangent and a coincidence per survivor -- how far the survivors beyond continue the rut and how much
 *  they cross rather than run along it. */
struct FDecalSeamFacts
{
	bool bBorder = false;
	bool bCompensated = false;
	float Continued = 0.0f; // 0: nobody beyond draws this rut; 1: it is handed over whole
	float Crossing = 1.0f;  // 0 beside a nearly parallel survivor, 1 under one that crosses
};

/** What the seam rule makes of one segment: which kind it is, and how much of the victim's fade it carries. */
struct FDecalSeamVerdict
{
	enum class EKind : uint8
	{
		Chord,       // no kept triangle across: not a border, so nothing to fade against
		Compensated, // a survivor draws both sides: the fade is taken up, and applies in full
		Continued,   // uncompensated, but the survivors beyond continue the rut: almost nothing to fade
		AlongLane,   // uncompensated beside a nearly parallel survivor: its own vertices carry the fade
		Ending,      // uncompensated under a crossing survivor: the rut ends, faded over the cut's radius
	};
	EKind Kind = EKind::Chord;
	/** The one weight, split by how much the survivor beyond crosses rather than runs along: faded over the cut's
	 *  radius from the segment, and carried by the segment's own two vertices. */
	float ByDistance = 0.0f;
	float ByGround = 0.0f;
	/** What the segment fades at full: one minus how far the survivors beyond continue the rut. */
	float Weight = 0.0f;
	/** The rule chose not to fade this edge by distance, so the hard-edge check must not read it as a hole. */
	bool bWithheld = false;
};

/**
 * THE SEAM RULE, as one function of what was measured -- pinned on its own by MetaRoad.Decal.SeamJudgement, and
 * on a road by MetaRoad.Decal.CapOneSeams.
 *
 * A fade is a handover and needs someone to hand to: the share re-normalises the survivors over what the victim
 * still draws, so a fade is taken up only where a survivor shares the kept triangle. Everything else follows
 * from that -- see [D4] for the measurements, and [D25] for why a chord fades nothing.
 */
METAROADMESHBUILD_API FDecalSeamVerdict JudgeSeamSegment(const FDecalSeamFacts& Facts);

/**
 * THE CUT. Which decals stop being emitted, and where their cut edges are. Lanes are placed in priority order,
 * each taking the room still free at the cap; every piece is kept, however short, and every cut edge is faded,
 * so a short piece reads as a rut trailing off rather than a fragment with a hard end. Then the exceptions,
 * each under the cap + 1 ceiling: tails at joints, the whole-width rule, short cuts given back. Pinned by
 * MetaRoad.Decal.OverlapBudget. [D1]
 *
 * @param Table         the build's claims, committed in place: on return its Dropped set is the cut and its Kept
 *                      map holds the survivors -- the map the share in FDecalsOp re-normalises over.
 * @param Cap           at most this many decals over one triangle. Values below 1 are treated as 1.
 * @param FadeRadiusCm  how far from a cut edge the fade reaches.
 * @param Kinship       the end rule's joints (FDecalEndKinship): the tails ask it which ends are one joint [D26].
 * @param RestoreShorterThanCm  when set, a dropped region whose bounding diagonal is shorter than this is given
 *                      back over the cap, and the plan says by how much -- see FDecalCutReport::RestoredRegions.
 * @param CoincidenceRule  the share's own coincidence rule, so "does a survivor continue this rut" and "does a
 *                      survivor already draw this rut at the ring" are answered the way the share answers them.
 * @param TailLengthCm  when set, a lane whose rut no longer leaves one of its rings gets its dropped ground back
 *                      within this length of that ring, cap or no cap -- see FDecalCutReport::TailRegions.
 * @param bWholeWidthOnly  a lane is drawn only where it lacks at most half a track (CoincidenceRule's track
 *                      width) of its own width; its strips beside sisters are cut away -- see
 *                      FDecalCutReport::WholeWidthLanes.
 */
FDecalCutPlan PlanDecalCut(
	const FRoadTriangulationData& Data,
	FDecalClaimTable& Table,
	int32 Cap,
	double FadeRadiusCm,
	const FDecalEndKinship& Kinship,
	TOptional<double> RestoreShorterThanCm = TOptional<double>(),
	const FDecalRutCoincidenceRule& CoincidenceRule = FDecalRutCoincidenceRule(),
	TOptional<double> TailLengthCm = TOptional<double>(),
	bool bWholeWidthOnly = false);

} // namespace MetaRoad
