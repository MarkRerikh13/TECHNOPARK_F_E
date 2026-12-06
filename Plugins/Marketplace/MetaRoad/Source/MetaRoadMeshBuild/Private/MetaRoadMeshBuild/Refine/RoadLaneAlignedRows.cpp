/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "RoadLaneAlignedRows.h"
#include "RoadDensityParams.h"
#include "RoadSizingField.h"

#include "MetaRoadMeshBuild/RoadTriangulationData.h"
#include "Util/ProgressCancel.h"
#include "MetaRoadMeshBuild/Utils/GeomUtils.h" // GeomUtils::DefSnapDistance

using namespace MetaRoad;
using namespace UE::Geometry;

FRoadAlignedRowParams FRoadAlignedRowParams::FromDensity(const FRoadDensityParams& Density)
{
	FRoadAlignedRowParams P;
	P.Pitch = Density.H;
	P.PitchPerSize = (Density.UserTargetEdgeLength > 0.0) ? (Density.H / Density.UserTargetEdgeLength) : 1.0;
	return P;
}

namespace
{

/**
 * Which stations of the absolute grid this lane's geometry actually spans, as grid INDICES.
 *
 * It harvests the S of every boundary vertex the lane owns, but only to learn the RANGE -- there is no dedupe
 * and no snapping to a harvested value (an earlier version did both; see the anchoring note below for why
 * neither survived). From ALL FOUR chains, caps included: a sidewalk lane with cap curves runs
 * RemovePointsFromEnd/Begin over its side polylines, so the only vertices standing over the cap belong to the
 * cap chains -- omit them and the wedge at each end of such a lane gets no row at all.
 *
 * @param StationPitch  the grid step, in cm of arc length. ALREADY FLOORED by the caller, deliberately: Run
 *                      reconstructs each station's S as K * StationPitch from the indices returned here, so a
 *                      second clamp in here would be a second source of truth for one number, and the two
 *                      drifting apart moves every row without a word.
 * @param RingLength    > 0 on a closed-loop lane. S then lives on a CIRCLE: the first and last stations can be
 *                      the same cross-section approached from either side, and a straight sort cannot see it.
 */
bool GatherStations(const FProceduralPolygon_RoadLane& Lane, const FRoadTriangulationData& Data,
                    double StationPitch, double RingLength, TArray<int64>& Out)
{
	TArray<double> Harvested;

	auto Gather = [&Lane, &Data, &Harvested](const TArray<int>& VIDs)
	{
		for (int VID : VIDs)
		{
			if (!Data.Vertices3d.IsValidIndex(VID))
			{
				continue;
			}
			if (const FRoadVertexInfo* Info = Data.Vertices3d[VID].Infos.Find(&Lane))
			{
				Harvested.Add(Info->Pos.SOffset);
			}
		}
	};
	Gather(Lane.InsideLineVertices);
	Gather(Lane.OutsideLineVertices);
	Gather(Lane.BeginCapVertices);
	Gather(Lane.EndCapVertices);

	Out.Reset();
	if (Harvested.Num() < 2)
	{
		return false;
	}

	Harvested.Sort();

	const double Gap = StationPitch;

	// The harvested vertices decide only the RANGE of S this lane can be sampled over. The stations themselves
	// are then laid on the ABSOLUTE k*Gap grid of the spline's own arc length.
	//
	// Anchoring globally is the whole point, and taking the lane's own first station as the origin was a bug:
	// neighbouring lanes harvest DIFFERENT vertex sets (lane k's chains are its centre-side boundary and its
	// outer one; lane k+1's are that outer one and the next), so their first stations differ, every target
	// sequence starts somewhere else, and the rows come out shifted against each other across the road -- on a
	// dead straight stretch with no crossings at all. Every lane of a spline shares one S axis, so anchoring to
	// it makes them share the stations too, and a row runs straight across the whole carriageway.
	//
	// EXACT multiples, not the nearest harvested vertex. Snapping to real vertices sounded safer -- the older
	// pass did it -- but a row's points are strictly INTERIOR (i = 1..N-1), so none of them ever lands on the
	// boundary and sharing S with a boundary vertex buys nothing but slightly tidier triangles at the kerb;
	// the conditioner already puts a vertex there every <= Gap. Snapping, meanwhile, reintroduces exactly the
	// per-lane divergence this is here to remove, because each lane snaps to its own nearest vertex.
	//
	// The RANGE still comes from the real chains, and that part matters: a sidewalk lane whose cap curves
	// trimmed its polylines must not be sampled past where its geometry actually exists.
	const double Lo = Harvested[0];
	const double Hi = Harvested.Last();

	// STATION INDICES, not S values, and the grid is the FINEST the size law can ask for anywhere.
	//
	// Which of them survives is decided per POINT, not per row (see EmitRow): a station kept near the kerb can
	// be dropped in the middle of the same lane, so a row comes out partial. Handing back k rather than S is
	// what makes that possible at all -- the thinning rule is "keep every 2^n-th station", and that is a fact
	// about the INDEX. Recovering k from a float S afterwards would be a rounding problem for no reason.
	TArray<int64> Stations;
	const int64 K0 = int64(FMath::CeilToDouble(Lo / Gap));
	const int64 K1 = int64(FMath::FloorToDouble(Hi / Gap));
	Stations.Reserve(int32(FMath::Min<int64>(K1 - K0 + 2, 1 << 20)));
	for (int64 K = K0; K <= K1; ++K)
	{
		Stations.Add(K);
	}

	// On a ring the first and last station are the same cross-section approached from either side.
	if (RingLength > 0.0 && Stations.Num() > 1
		&& (double(Stations[0]) * Gap + RingLength) - double(Stations.Last()) * Gap < Gap)
	{
		Stations.Pop(EAllowShrinking::No);
	}

	Out = MoveTemp(Stations);
	return !Out.IsEmpty();
}

/** Trailing zeros of a station index -- how coarse a grid this station still belongs to. Station 0 lies on
 *  every grid, which is what `MaxLevels` stands in for. */
int32 StationDepth(int64 K)
{
	return (K == 0) ? FRoadSizingField::MaxLevels : int32(FMath::CountTrailingZeros64(uint64(FMath::Abs(K))));
}

/**
 * One cross-section: sample the lane's two edges at S and place points between them.
 *
 * ACROSS THE LANE THE SPACING IS CONTINUOUS, and it can be, because lateral positions are private to this lane
 * -- nothing else has to agree with them. So instead of N equal intervals this integrates 1/pitch across the
 * width and lays N equal steps in THAT parameter, which puts the points exactly where the size law asks and
 * still lands on both boundaries. Along S the same trick is not available: stations are shared, so they are
 * quantised instead (see the caller).
 *
 * @param OutProposed incremented by every point OFFERED, whether the sink took it or not -- "offered many,
 *        placed none" and "offered none" are different bugs and must not look the same in the log.
 */
int32 EmitRow(const FProceduralPolygon_RoadLane& Lane, int64 StationIndex, double S,
              const FRoadAlignedRowParams& Params, const FRoadSizingField& Sizing,
              int32 OwnerIndex, FRoadSurfacePointSink& Sink, int32& OutProposed)
{
	const URoadSplineEditorComponent& Spline = Lane.GetRoadSpline();
	const int32 SectionIndex = Lane.GetSectionIndex();
	const int32 LaneIndex = Lane.GetLaneIndex();

	// Sampled straight off the spline rather than interpolated along the recovered VID chains: on a closed-loop
	// lane those chains are rings and S wraps through the seam, which a chain walk would have to special-case.
	// Everything the chains encode that the spline does not -- a cap curve trimming the ends, a removed
	// self-intersection -- is caught by the sink's ownership test instead.
	const FVector2D Inner{ Spline.GetRoadPosition(SectionIndex, LaneIndex, 0.0, S, ESplineCoordinateSpace::World).Location };
	const FVector2D Outer{ Spline.GetRoadPosition(SectionIndex, LaneIndex, 1.0, S, ESplineCoordinateSpace::World).Location };

	// Measured in 2D, not from the width curve: the arrangement is a planar graph, and a rolled or pitched
	// spline projects a narrower band than its authored width. A lane tapered to zero gives no points at all,
	// which is correct and cheaper than a special case.
	const double LaneWidth = FVector2D::Distance(Inner, Outer);
	if (LaneWidth <= UE_DOUBLE_SMALL_NUMBER)
	{
		return 0;
	}

	auto PointAt = [&Inner, &Outer](double T) { return FMath::Lerp(Inner, Outer, T); };
	auto AsVector2d = [](const FVector2D& V) { return FVector2d(V.X, V.Y); };

	const int32 FinestLevel = Sizing.NumLevels() - 1;
	const int32 Depth = StationDepth(StationIndex);

	// Cumulative 1/pitch across the width, midpoint-sampled. The samples are cheap and the field is smooth
	// (Lipschitz by construction), so a fixed count is plenty -- it only has to resolve the ramp, not a feature.
	//
	// THE INTEGRAND IS THE LEVEL'S PITCH, NOT h(P)'s. Both directions then step on the same ladder and a cell
	// comes out square; taking h(P) here instead leaves the lateral spacing anywhere from 1x to 2x the station
	// spacing, because the level bands are half-open -- and neighbouring cells of the SAME level then look
	// different for no reason a reader can see. That is what "the rows are not as even as I would like" was.
	//
	// It costs points: the level size is by definition <= h(P), so this is the finer of the two everywhere. For
	// a mode whose entire selling point is a tidy grid running with the road, evenness is the thing being
	// bought. Refined, which has no such promise, keeps reading the continuous field.
	constexpr int32 IntegrationSteps = 32;
	double Cumulative[IntegrationSteps + 1];
	Cumulative[0] = 0.0;
	for (int32 Step = 1; Step <= IntegrationSteps; ++Step)
	{
		const double Mid = (double(Step) - 0.5) / double(IntegrationSteps);
		const FVector2d MidP = AsVector2d(PointAt(Mid));
		const double LocalPitch = FMath::Max(Params.PitchPerSize * Sizing.LevelSize(Sizing.LevelAt(MidP)), 1.0);
		Cumulative[Step] = Cumulative[Step - 1] + (LaneWidth / double(IntegrationSteps)) / LocalPitch;
	}

	// CEIL, not round. Ceil is what guarantees the spacing never EXCEEDS the target: a lane 1.4 pitches wide
	// rounds to one interval and gets no interior point at all, so it spans its full width and reads as a long
	// thin triangle running with the road. Ceil gives it two intervals and a point in the middle. The same
	// convention is why the row admission radius is 0.45 rather than the refiner's 0.577 -- see the header.
	const int32 NumIntervals = FMath::CeilToInt32(Cumulative[IntegrationSteps]);
	const double Total = Cumulative[IntegrationSteps];

	int32 Placed = 0;
	int32 Walk = 1;
	for (int32 i = 1; i < NumIntervals; ++i)
	{
		// Invert the cumulative by walking it -- the targets are ascending, so this is one pass in total.
		const double Target = Total * double(i) / double(NumIntervals);
		while (Walk < IntegrationSteps && Cumulative[Walk] < Target)
		{
			++Walk;
		}
		const double Span = Cumulative[Walk] - Cumulative[Walk - 1];
		const double Frac = (Span > UE_DOUBLE_SMALL_NUMBER) ? (Target - Cumulative[Walk - 1]) / Span : 0.0;
		const double T = (double(Walk - 1) + Frac) / double(IntegrationSteps);

		const FVector2d P = AsVector2d(PointAt(T));

		// IS THIS STATION EVEN WANTED HERE? Level 0 is the coarse end, so a position at level L wants every
		// 2^(finest - L)-th station. Near the kerb that is every one; in the middle of a wide carriageway it is
		// every fourth, and the rows in between simply stop at the edge band -- a partial row, which in a set of
		// POINTS is nothing more exotic than a point that is not there.
		if (Depth < FinestLevel - Sizing.LevelAt(P))
		{
			continue;
		}

		// Admission comes from the LEVEL's pitch here, never from h(P) -- see MakeRowAdmission for why, and for
		// why the 0.45 is not the refiner's 0.577.
		const double LevelPitch = Params.PitchPerSize * Sizing.LevelSize(Sizing.LevelAt(P));
		const FRoadPointAdmission Rule = MakeRowAdmission(LevelPitch);

		++OutProposed;
		if (Sink.TryInsert(P, Rule, OwnerIndex) != INDEX_NONE)
		{
			++Placed;
		}
	}
	return Placed;
}

} // namespace

FRoadAlignedRowStats MetaRoad::LaneAlignedRows::Run(FRoadTriangulationData& Data, FRoadSurfacePointSink& Sink,
                                                    const FRoadAlignedRowParams& Params,
                                                    const FRoadSizingField& Sizing, FProgressCancel* Progress)
{
	FRoadAlignedRowStats Stats;
	if (Params.Pitch <= 0.0)
	{
		return Stats;
	}

	// THE STATION GRID IS THE FINEST THE FIELD CAN ASK FOR, ANYWHERE IN THE SCOPE, and it is anchored to
	// absolute arc length exactly as it always was. Thinning happens by DROPPING stations, never by moving
	// them -- which is the whole reason neighbouring lanes still share stations and a row still runs straight
	// across the carriageway. Anchoring each lane to its own first station is the bug this replaced, and it
	// showed as rows stepping across a dead straight road.
	//
	// Uniform field => one level => the finest grid IS the old pitch, and every station survives everywhere.
	const double FinestPitch = FMath::Max(
		Params.PitchPerSize * Sizing.LevelSize(Sizing.NumLevels() - 1), GeomUtils::DefSnapDistance);

	TArray<int64> Stations;

	for (int32 PolyIndex = 0; PolyIndex < Data.Polygons.Num(); ++PolyIndex)
	{
		if (Progress && Progress->Cancelled())
		{
			break;
		}
		if (Sink.IsFull())
		{
			// Everything from here on in polygon order gets NO rows -- and polygon order is spline, then
			// section, then lane, so on screen this reads as "the mode worked on some stretches and not
			// others" with a hard boundary. Recorded rather than left to be guessed at from a screenshot.
			Stats.bStoppedOnBudget = true;
			break;
		}

		FProceduralPolygon& Poly = *Data.Polygons[PolyIndex];
		if (Poly.GetType() != ERoadPolygonType::RoadLane)
		{
			continue;
		}
		const FProceduralPolygon_RoadLane& Lane = static_cast<const FProceduralPolygon_RoadLane&>(Poly);

		// The old guard, kept verbatim and for the same reasons. CompleteArrangement does not check its own
		// return value, so a lane can arrive here half-recovered: chains present, Poly2d degenerate. And the
		// ZeroLaneIndex test is load-bearing rather than redundant -- a zero-width centre lane on a CLOSED-loop
		// road is a ring, so IsPolyline() is false and it is a legal owner in the polygon index.
		if (Lane.GetLaneIndex() == MetaRoad::ZeroLaneIndex)
		{
			continue; // the centre line is not a surface; not a failure
		}
		if (Lane.InsideLineVertices.Num() < 2 || Lane.OutsideLineVertices.Num() < 2
			|| Lane.Poly2d.VertexCount() < 3)
		{
			++Stats.LanesWithoutRows;
			++Stats.LanesSkippedDegenerate;
			continue;
		}

		const double RingLength = Lane.IsLoop() ? FMath::Max(0.0, Lane.GetEndOffset() - Lane.GetStartOffset()) : 0.0;
		if (!GatherStations(Lane, Data, FinestPitch, RingLength, Stations))
		{
			++Stats.LanesWithoutRows;
			++Stats.LanesWithoutStations;
			continue;
		}

		int32 Placed = 0;
		int32 Proposed = 0;
		for (int64 K : Stations)
		{
			if (Sink.IsFull())
			{
				Stats.bStoppedOnBudget = true;
				break;
			}
			Placed += EmitRow(Lane, K, double(K) * FinestPitch, Params, Sizing, PolyIndex, Sink, Proposed);
		}

		Stats.Inserted += Placed;
		Stats.Proposed += Proposed;
		if (Placed > 0)
		{
			++Stats.LanesFilled;
		}
		else
		{
			++Stats.LanesWithoutRows;
			// Offered points and had every one refused: the rows ARE being generated, just somewhere the sink
			// will not take them. Proposing NOTHING is a different thing entirely -- the lane is narrower than
			// one interval -- and the two need different answers, so they are counted apart rather than left
			// for the reader to infer from a total that adds up to nothing.
			if (Proposed > 0) { ++Stats.LanesAllRejected; }
			else { ++Stats.LanesTooNarrow; }
		}
	}

	return Stats;
}
