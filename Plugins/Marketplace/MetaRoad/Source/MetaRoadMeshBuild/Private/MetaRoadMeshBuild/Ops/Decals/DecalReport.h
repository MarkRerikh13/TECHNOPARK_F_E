/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"

namespace MetaRoad
{
	struct FRoadTriangulationData;
	struct FDecalClaimTable;
	struct FDecalCutPlan;
	struct FDecalCutReport;
	struct FDecalOverlapStats;
	struct FDecalRutCoincidenceRule;
	class FDecalColorField;

/**
 * THE REPORT. The build log's decal lines, formatted from what the build decided -- never deciding anything
 * themselves. Every function here reads the claim table, the cut's report, the overlap histograms or the colour
 * field and returns text, logs a dump, or measures and returns numbers (ProbeDecalMask). Nothing the build emits
 * depends on them, so a line can be reworded, merged or dropped without a rule moving.
 */

/** The settings the cut report names: what the budget was asked to do, so each fragment can say so. */
struct FDecalCutReportSettings
{
	bool bLimit = false;
	int32 Cap = 2;
	bool bRestoreShortCuts = false;
	double MinCutLengthCm = 0.0;
	bool bTails = false;
	double TailLengthCm = 0.0;
	bool bWholeWidth = false;
	double TrackWidthCm = 0.0;
};

/**
 * The overlap line: the road's own distribution (DescribeDecalOverlap), then -- with the budget on -- what the
 * cut did, the same histogram after it, the seam segments by kind, and each exception with its sites. One line,
 * so a reader compares the predicted saving and the applied one at a glance.
 */
FString DescribeDecalCut(
	const FRoadTriangulationData& Data,
	const FDecalOverlapStats& Before,
	const FDecalClaimTable& Table,
	const FDecalCutReport& Cut,
	const FDecalCutReportSettings& Settings);

/**
 * WHERE the cuts are, biggest first, on a line of its own because it is the one a user can act on -- with, per
 * region, how much of it a coincident survivor hides: near all of it, the cut costs nothing to the eye; near
 * none, it is a hole the length of the region. Capped at eight sites.
 */
FString DescribeDecalCutSites(
	const FRoadTriangulationData& Data,
	const FDecalClaimTable& Table,
	const FDecalCutReport& Cut,
	const FDecalRutCoincidenceRule& Rule);

/** MRSEAM, under `meta.road.LogDecalSteps` (silent otherwise): every uncompensated seam segment with a place, the
 *  two lanes, how it lies, and what the rule made of it -- the list that turns "these ends look hard" into
 *  coordinates and a reason. */
void DumpDecalSeams(const FDecalClaimTable& Table, const FDecalCutReport& Cut);

/** What the mask probes measured. The op keeps it as ResultMask, which the tests pin. */
struct FDecalMaskReport
{
	/** |sum - 1| over the corners on lane end rings: the worst, how many are off by more than 0.05, of how many
	 *  (MetaRoad.Decal.SplitAverageAtEnds). */
	double WorstAtEnds = 0.0;
	int32 EndCornersOff = 0;
	int32 EndCorners = 0;
	/** The same over the corners on cut seams whose fade a survivor takes up (MetaRoad.Decal.CutFadeRenormalises). */
	double WorstAtCuts = 0.0;
	int32 CutCornersOff = 0;
	int32 CutCorners = 0;
	/** Corners on cut seams nobody takes up: the sum there is meant to fall, so they are counted apart -- see
	 *  FDecalCutPlan::UncompensatedFade (MetaRoad.Decal.CapOneSeams). */
	int32 UncompensatedSeamCorners = 0;
	/** STEPS: (decal, vertex) pairs whose own triangles asked for values more than 0.25 apart
	 *  (MetaRoad.Decal.CoincidenceByTrackWidth, MetaRoad.Decal.CoincidenceByAngle). */
	int32 Steps = 0;
	/** PAINT: per (decal, vertex) the area-weighted RMS distance between what each of its triangles asked for
	 *  and what was written -- the worst, and how many exceed 0.10 (MetaRoad.Decal.AverageByArea). */
	double WorstAreaDeviation = 0.0;
	int32 VerticesOverAreaDeviation = 0;
};

/**
 * THE MASK PROBES. A measurement, not a rule: the per-vertex averaging (FDecalColorField) trades a little of
 * "one triangle's shares add to one" away for smoothness, and this puts a number on how much [D9]. One log line
 * each: the partition (the sum at every corner, lane ends and cut seams apart), the paint (written value against
 * what the triangles asked for, area-weighted), the steps (hard edges, worst first, distance to a joint), the
 * dimming (share, width mask or fade) and the mesh scale -- every number asked of the field, never re-derived [D10].
 *
 * @param FadeRadiusCm  the cut fade's radius the mesh-scale line compares the decal edges against.
 */
FDecalMaskReport ProbeDecalMask(
	const FRoadTriangulationData& Data,
	const FDecalClaimTable& Table,
	const FDecalCutPlan& Plan,
	const FDecalColorField& Field,
	double FadeRadiusCm);

} // namespace MetaRoad
