/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "RoadSurfacePointSink.h"

class FProgressCancel;

namespace MetaRoad
{
	struct FRoadTriangulationData;
	struct FRoadDensityParams;
	class FRoadSizingField;

/** Everything the row producer needs, derived from FRoadDensityParams by FromDensity. */
struct FRoadAlignedRowParams
{
	/** Distance between points across a lane, and between rows along it. == FRoadDensityParams::H. The COARSE
	 *  end of it when the size is graded -- see PitchPerSize. */
	double Pitch = 0.0;

	/**
	 * Row pitch per unit of target size: FRoadDensityParams::H / UserTargetEdgeLength, i.e. the Aligned factor
	 * (~0.776) on its own.
	 *
	 * It exists because the SIZING FIELD speaks in the user's target size and the rows speak in their own
	 * reduced pitch, and the one thing this subsystem must never do is derive one from the other by reusing a
	 * number that already carries the factor. Keeping the conversion explicit is what stopped the factor
	 * cancelling itself the first time (see FRoadSurfaceRefineParams::From).
	 */
	double PitchPerSize = 1.0;

	//~ There is deliberately NO MinStationGap and NO Admission member here any more. Both were filled by
	//~ FromDensity and read by nobody: the station grid is derived per scope from the level ladder
	//~ (Run's FinestPitch) and the admission radius per POINT from the level at that point (MakeRowAdmission
	//~ below). They survived the move to graded density as two fields carrying the longest justifications in
	//~ the file for numbers that no longer flowed anywhere -- so editing either was a silent no-op, and the
	//~ MinStationGap comment described a station dedupe that the absolute-grid rewrite had already removed.

	static FRoadAlignedRowParams FromDensity(const FRoadDensityParams& Density);
};

/**
 * The row producer's point-admission policy, from the pitch of the LEVEL the point sits in.
 *
 * DELIBERATELY LOOSER than the refiner's own radius (0.45 * pitch against 0.577 * pitch). A row's first point
 * sits Width/ceil(Width/pitch) from the boundary vertex at the same station; at the refiner's radius a lane
 * between 1.0 and 1.155 pitches wide has that point culled and comes out HOLLOW -- narrow medians and marking
 * lanes. That is why admission is a per-call policy on the sink rather than a property of it.
 *
 * FROM THE LEVEL'S PITCH, NEVER FROM h(P) -- the same trap the seed lattice fell into. Station spacing IS the
 * level pitch, while h(P) runs to twice that inside a band (the bands are half-open), so a radius taken from
 * h(P) would exceed the spacing of the very grid being laid down and the rows would cull themselves.
 *
 * Inline and in the header so MetaRoadTests can assert the margin against the real number instead of against a
 * copy of it -- the 0.45 looks arbitrary and is exactly the kind of constant that gets "simplified" to match
 * the refiner's.
 */
inline FRoadPointAdmission MakeRowAdmission(double LevelPitch)
{
	// LOOSER than the refiner's 1/sqrt(3) = 0.577 on purpose: a row's first point sits Width/ceil(Width/pitch)
	// from the boundary vertex, and at the refiner's radius a lane between 1.0 and 1.155 pitches wide loses it
	// and comes out hollow.
	constexpr double RPackPerPitch = 0.45;
	// Clearance from a constrained edge, as a fraction of the packing radius -- the same ratio the refiner uses
	// (FLocalSize::DSegPerRPack in RoadSurfaceRefine.cpp).
	constexpr double DSegPerRPack = 0.5;

	const double RPack = LevelPitch * RPackPerPitch;
	return FRoadPointAdmission{ RPack, RPack * DSegPerRPack };
}

/**
 * Why a lane got no rows, counted separately -- the three causes need three different fixes, and the mesh
 * looks identical in all three (the refiner backfills, so the lane simply comes out unaligned).
 */
struct FRoadAlignedRowStats
{
	int32 Inserted = 0;
	int32 Proposed = 0;
	int32 LanesFilled = 0;

	/** Total lanes that produced NO rows. The single highest-value number in this feature. */
	int32 LanesWithoutRows = 0;

	//~ Breakdown of LanesWithoutRows:

	/** Half-recovered or degenerate: no outer chain, or fewer than 3 Poly2d vertices. */
	int32 LanesSkippedDegenerate = 0;

	/** Fewer than two usable S stations came out of the four boundary chains. */
	int32 LanesWithoutStations = 0;

	/** Stations existed and points WERE proposed, but the sink refused every one -- packing, clearance or
	 *  ownership. A lane here means the rows are being generated in the wrong place, not not at all. */
	int32 LanesAllRejected = 0;

	/**
	 * Stations existed and the lane is sound, but it is narrower than ONE interval, so no interior point was
	 * even proposed: ceil(Width / pitch) == 1 leaves nothing between the two boundaries.
	 *
	 * The commonest cause by far on a junction, and it was the one cause NOT counted -- so the warning reported
	 * N lanes without rows and then accounted for none of them, which reads as a bug in the counting rather
	 * than as "these lanes are narrower than the grid you asked for". Usually not a defect: it is what a
	 * marking strip or a narrow median looks like at that Triangle Size.
	 */
	int32 LanesTooNarrow = 0;

	/** Ran out of the shared budget partway. Everything after this point in polygon order got no rows at all,
	 *  which reads on screen as "the mode worked on some stretches and not others". */
	bool bStoppedOnBudget = false;
};

/**
 * LaneAlignedRows -- fill road LANES with cross-sections aligned to their own S-R frame.
 *
 * One row per station of the lane's existing boundary, points placed across the lane at Pitch. The result is a
 * quad grid running with the road and with its UVs, which reads better on a simple road than a
 * direction-blind triangulation does.
 *
 * WHY IT RUNS HERE, in the same phase as the refiner and not in the polygon constructor: it adds ONLY isolated
 * vertices, through the shared sink. The earlier attempt at this idea used constrained cross EDGES from the
 * lane ctor, which put density logic back inside FProceduralPolygon_RoadLane and could invalidate the very
 * chains it read. Points need none of that.
 *
 * WHAT IT DOES NOT DO: lanes only. Anything without an S-R frame -- a loop island, a crosswalk, a spline fill
 * -- has no stations to speak of and is left to the refiner, which is what it was built for.
 *
 * KNOWN LIMIT, by construction: at a junction two lanes propose conflicting rows and the sink's packing test
 * culls whichever arrives second, so the crossing degenerates into a sliver fan. Points cannot express
 * connectivity; that is not a tuning problem.
 */
namespace LaneAlignedRows
{
	/** @param Sizing the size law. Uniform is a valid state of it, and then this behaves exactly as it did
	 *         before grading existed: one pitch, every station, evenly spaced points across the lane. */
	FRoadAlignedRowStats Run(FRoadTriangulationData& Data, FRoadSurfacePointSink& Sink,
	                         const FRoadAlignedRowParams& Params, const FRoadSizingField& Sizing,
	                         FProgressCancel* Progress);
}

} // namespace MetaRoad
