/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "RoadEdgeProfileBuilder.h"
#include "MetaRoadMeshBuild/Ops/RoadRegionUtils.h"
#include "MetaRoadModule.h" // LogMetaRoad
#include "MetaRoadMeshBuild/Spatial/RoadSegmentIndex.h"
#include "MetaRoadMeshBuild/RoadTriangulationData.h"
#include "Attributes/RoadLaneAttributeCrossSection.h"
#include "MeshRegionBoundaryLoops.h"
#include "SegmentTypes.h"
#include "MetaRoadMeshBuild/Utils/GeomUtils.h" // GeomUtils::DefSnapDistance

#include "HAL/IConsoleManager.h"

#define LOCTEXT_NAMESPACE "RoadEdgeProfileBuilder"

using namespace UE::Geometry;

/**
 * Off by default; one line per contour loop of the merged driveable region, plus the count of triangles that
 * are claimed by nobody AND were not absorbed by the island fill.
 *
 * The gutter treats EVERY loop as a kerb, holes included, so a wrongly-present hole is indistinguishable on
 * screen from an authored island: both read as "a pit in the asphalt". This is what tells them apart, and it
 * reports positions in world XY so a loop can be matched against the place the pit actually is.
 */
static TAutoConsoleVariable<int32> CVarEdgeProfileContourStats(
	TEXT("meta.road.EdgeProfileContourStats"),
	0,
	TEXT("Log the cross-section profile's contour loops (count, area, world centre) and how many triangles the\n")
	TEXT("island fill left outside the driving region. Use it when a junction grows a pit: a SMALL hole loop\n")
	TEXT("where the pit is, together with a non-zero unfilled count, is the unabsorbed-pocket bug; the same\n")
	TEXT("loop with a zero count is a real island doing what it is meant to. Resets on editor restart."),
	ECVF_Default);

namespace
{
	using namespace MetaRoad;

	//~ MakeEdgeKey / FCapRef / GatherCapEdges / IsLateralContourEdge moved to RegionUtils: the surface density
	//~ now asks the same question, and two copies of "what counts as an edge of the asphalt" would put fine mesh
	//~ where nothing bends and coarse mesh where it does.
	using MetaRoad::RegionUtils::FCapRef;
	using MetaRoad::RegionUtils::MakeEdgeKey;

	/** One piece of the driveable region's contour, carrying the settings of the road that produced it. */
	struct FContourSegment
	{
		FVector2d A = FVector2d::Zero();
		FVector2d B = FVector2d::Zero();
		FRoadEdgeProfileParams Params;
		bool bHasParams = false;
		/** false = an end cap: contributes SETTINGS but never DISTANCE (see the header, step 3/5). */
		bool bLateral = true;

		//~ WHERE THE SETTINGS CAME FROM -- carried so a wrong depth can be reported at its SOURCE rather than at
		//~ the vertex it damaged. A world coordinate says which metre of asphalt sank; it does not say which key
		//~ to edit, and on a junction of a dozen splines that is the whole difficulty. It matters most in the
		//~ case a user cannot find by looking at this road at all: bExternal means the depth was published by a
		//~ spline in ANOTHER AMetaRoad, connected at this cap.
		int32 SplineIndex = INDEX_NONE;
		double SOffset = 0.0;
		bool bExternal = false;
	};

	/**
	 * The two radii the blend works in, kept together because they are constantly confused for one another.
	 *
	 * `Radius` is how far SETTINGS travel -- the only thing EdgeProfileBlendRadius was ever meant to control.
	 * `LateralRadius` is how far the search for a KERB reaches, and it must cover the widest FalloffWidth on the
	 * contour whatever the blend radius says: the drop only reaches zero at the falloff width, so cutting the
	 * distance search short leaves a vertex just inside it reading a real drop and its neighbour just outside
	 * reading nothing -- a hard step, ring-shaped, parallel to the kerb. On the auto radius the two coincide and
	 * the bug cannot show, which is why it survived to be found by a user who had touched the dial.
	 */
	struct FBlendWindow
	{
		double Radius = 0.0;
		double LateralRadius = 0.0;
	};

	/**
	 * Everything one blend query answers, in one value.
	 *
	 * It replaces four out-parameters that accreted one at a time as new questions came up, which is how the
	 * caller ended up able to ask for the settings and forget the kerb -- and the two ARE one query: they walk
	 * the same candidate list and differ only in which radius admits a segment.
	 */
	struct FBlendResult
	{
		FRoadEdgeProfileParams Params;
		bool bHasMix = false;

		/** Distance to the nearest LATERAL segment, and which one. TNumericLimits<>::Max() when none is in
		 *  range -- the middle of a wide surface, where there is nothing to fall towards. */
		double NearestLateral = TNumericLimits<double>::Max();
		int32 NearestLateralIndex = INDEX_NONE;

		/** Diagnostic: the deepest segment that contributed. Never used to compute anything. */
		int32 DeepestIndex = INDEX_NONE;

		bool HasKerb() const { return NearestLateral < TNumericLimits<double>::Max(); }
	};

	/** Build the shared bucket grid over this contour. FContourSegment stays here -- the index only wants the
	 *  geometry, and the settings a segment carries are nobody else's business. */
	void BuildSegmentIndex(FRoadSegmentIndex& Out, const TArray<FContourSegment>& Segments, double CellSize)
	{
		Out.Build(Segments.Num(), [&Segments](int32 Index, FVector2d& A, FVector2d& B)
		{
			A = Segments[Index].A;
			B = Segments[Index].B;
		}, CellSize);
	}

	/**
	 * "Depth N cm, from the Cross Section on spline X at S = Y" for the deepest setting reaching a point.
	 *
	 * Shared by every anomaly report, because the position of the damage is never the question a user actually
	 * has -- on a junction of a dozen splines, "which key do I edit" is, and only the segment knows that. The
	 * external case matters most: the depth can be published by a road in ANOTHER actor through
	 * FRoadBuildInputs::ExternalEdgeProfiles, and no amount of looking at this junction would ever find it.
	 */
	FText DescribeDeepestSourceNear(const TArray<FContourSegment>& Segments, const FVector2d& P, double Radius)
	{
		const FContourSegment* Deepest = nullptr;
		for (const FContourSegment& Seg : Segments)
		{
			if (!Seg.bHasParams || (Deepest && Seg.Params.Depth <= Deepest->Params.Depth))
			{
				continue;
			}
			const double D = FMath::Sqrt(FMath::Max(TSegment2<double>::FastDistanceSquared(Seg.A, Seg.B, P), 0.0));
			if (D < Radius)
			{
				Deepest = &Seg;
			}
		}

		if (!Deepest)
		{
			return LOCTEXT("EdgeProfile_SourceUnknown", "no Cross Section segment is in range of it");
		}
		return Deepest->bExternal
			? FText::Format(LOCTEXT("EdgeProfile_SourceExternal",
				"the deepest setting reaching it is Depth {0} cm, published by a road in ANOTHER actor connected at spline {1}'s end -- edit it there, not here"),
				FText::AsNumber(FMath::RoundToInt(Deepest->Params.Depth)),
				FText::AsNumber(Deepest->SplineIndex))
			: FText::Format(LOCTEXT("EdgeProfile_SourceLocal",
				"the deepest setting reaching it is Depth {0} cm, from the Cross Section on spline {1} at S = {2} cm"),
				FText::AsNumber(FMath::RoundToInt(Deepest->Params.Depth)),
				FText::AsNumber(Deepest->SplineIndex),
				FText::AsNumber(FMath::RoundToInt(Deepest->SOffset)));
	}

	/**
	 * The nearest LATERAL segment -- the kerb this vertex sits behind -- whether or not it carries settings.
	 *
	 * The outboard plateau is caused by a specific kerb, so that kerb is what decides whether there is one at
	 * all. Asking for the nearest segment WITH SETTINGS instead is how a sidewalk behind a road with no Cross
	 * Section came to ride down with some unrelated road: the query skipped its own kerb precisely because that
	 * kerb had nothing to say, and kept going until it found someone who did. Its driving surface meanwhile
	 * stayed flat -- the two sides of one kerb disagreeing, which is what it looked like on screen.
	 *
	 * Lateral only, for the same reason the distance is: a cap contributes settings, never geometry.
	 */
	const FContourSegment* FindNearestLateralSegment(const FRoadSegmentIndex& Grid, const TArray<FContourSegment>& Segments,
	                                                 const FVector2d& P, double StartRadius, double MaxRadius,
	                                                 FVector2d* OutClosestPoint = nullptr)
	{
		const int32 Index = Grid.FindNearest(P, StartRadius, MaxRadius,
			[&Segments](int32 I) { return Segments[I].bLateral; });
		if (Index == INDEX_NONE)
		{
			return nullptr;
		}
		if (OutClosestPoint)
		{
			*OutClosestPoint = Grid.ClosestPointOn(Index, P);
		}
		return &Segments[Index];
	}

	/**
	 * Distance-weighted mix of the settings of every segment carrying them within Radius, or false when there is
	 * none. Weights (1 - d/R)^2 have compact support, so a segment's influence fades to nothing exactly where it
	 * stops being counted -- which is what makes the resulting field continuous.
	 *
	 * Used for BOTH the driving surface and everything outside it. Mixing on one side and picking a single
	 * nearest segment on the other would make a sidewalk step wherever the asphalt beside it blends smoothly.
	 *
	 * TWO RADII, and they answer different questions. Radius is how far SETTINGS travel -- the only thing
	 * EdgeProfileBlendRadius was ever meant to control. LateralRadius is how far the search for a kerb reaches,
	 * and it must cover the widest FalloffWidth on the contour whatever the blend radius says: the drop only
	 * reaches zero at the falloff width, so cutting the distance search short leaves a vertex just inside it
	 * reading a real drop and its neighbour just outside reading nothing -- a hard step, ring-shaped, running
	 * parallel to the kerb. With the auto radius the two numbers coincide and the bug cannot show.
	 */
	FBlendResult BlendParamsInRadius(const FRoadSegmentIndex& Grid, const TArray<FContourSegment>& Segments,
	                                 const FVector2d& P, const FBlendWindow& Window, TArray<int32>& Candidates)
	{
		const double QueryRadius = FMath::Max(Window.Radius, Window.LateralRadius);
		Grid.Query(P, QueryRadius, Candidates);

		FBlendResult Out;
		double SumWeight = 0.0;
		FRoadEdgeProfileParams Acc;
		Acc.Depth = 0.0;
		Acc.FalloffWidth = 0.0;
		Acc.Exponent = 0.0;

		for (int32 Index : Candidates)
		{
			const FContourSegment& Seg = Segments[Index];
			const double Dist = Grid.DistanceTo(Index, P);
			if (Dist >= QueryRadius)
			{
				continue;
			}
			if (Seg.bLateral && Dist < Window.LateralRadius && Dist < Out.NearestLateral)
			{
				Out.NearestLateral = Dist;
				Out.NearestLateralIndex = Index;
			}
			if (Seg.bHasParams && Dist < Window.Radius)
			{
				// Diagnostic only: which authored setting dominates what comes out here. A mix is a weighted
				// average, so no single segment "is" the answer -- but the deepest contributor is the one a
				// user has to go and look at when the answer is surprising.
				if (Out.DeepestIndex == INDEX_NONE || Seg.Params.Depth > Segments[Out.DeepestIndex].Params.Depth)
				{
					Out.DeepestIndex = Index;
				}
				const double T = 1.0 - Dist / Window.Radius;
				const double Weight = T * T;
				SumWeight += Weight;
				Acc.Depth += Weight * Seg.Params.Depth;
				Acc.FalloffWidth += Weight * Seg.Params.FalloffWidth;
				Acc.Exponent += Weight * Seg.Params.Exponent;
			}
		}

		if (SumWeight > 0.0)
		{
			Acc.Depth /= SumWeight;
			Acc.FalloffWidth /= SumWeight;
			Acc.Exponent /= SumWeight;
			Out.Params = Acc;
			Out.bHasMix = true;
		}
		return Out;
	}

	/** Past this ratio of distances the second kerb is not a rival at all and contributes nothing. 2.0 keeps the
	 *  handover local: a road only starts sharing ground once the other is within twice the distance. */
	constexpr double MedialTieRatio = 2.0;

	//~ The anomaly thresholds live at their USE SITES, in ReportProfileAnomalies -- each is read exactly once,
	//~ and a number three hundred lines from the condition it governs is harder to check than the literal it
	//~ replaced. They are deliberately NOT user settings either: they decide when the build SPEAKS, not what it
	//~ builds, and a dial on a warning has one real use, which is to stop the warning.

	FVector2d ClosestPointOnSegment(const FContourSegment& Seg, const FVector2d& P)
	{
		const FVector2d AB = Seg.B - Seg.A;
		const double LenSq = AB.SquaredLength();
		if (LenSq <= UE_DOUBLE_SMALL_NUMBER)
		{
			return Seg.A;
		}
		return Seg.A + AB * FMath::Clamp((P - Seg.A).Dot(AB) / LenSq, 0.0, 1.0);
	}

	/**
	 * The kerb COMPETING with the one this vertex sits behind -- a different piece of contour, comparably close.
	 *
	 * "Different piece" is the whole difficulty, and getting it wrong walks straight into the trap this file
	 * documents. The test that matters is not separation along the contour -- the same kerb a few metres further
	 * along passes that easily, and blending a kerb with a later part of ITSELF is exactly the across-width tilt
	 * the projection trick exists to prevent: the further a sidewalk vertex sits from its kerb, the further
	 * along that kerb its "rival" is found, so the strip leans. Measured when it was written that way: the
	 * flat-plateau test went from 0.3 cm of tilt to 2.4 cm.
	 *
	 * The test that IS meaningful is whether the vertex lies BETWEEN the two kerbs. If it does, the vectors from
	 * each projection to the vertex point in opposing directions; for one kerb and a later part of the same one
	 * they point the same way. That is a sign test on a dot product, and it cannot be fooled by distance.
	 *
	 * Returns null when there is no such thing, which is the common case and the one that must stay free: a lone
	 * road then resolves exactly as it did before this existed.
	 */
	const FContourSegment* FindRivalKerb(const FRoadSegmentIndex& Grid, const TArray<FContourSegment>& Segments,
	                                     const FVector2d& P, const FVector2d& Projected, double PrimaryDist,
	                                     double MaxSearchRadius, TArray<int32>& Candidates)
	{
		if (PrimaryDist <= UE_DOUBLE_SMALL_NUMBER || PrimaryDist >= MaxSearchRadius)
		{
			return nullptr;
		}

		Grid.Query(P, PrimaryDist * MedialTieRatio, Candidates);

		const FContourSegment* Best = nullptr;
		double BestDist = TNumericLimits<double>::Max();
		for (int32 Index : Candidates)
		{
			const FContourSegment& Seg = Segments[Index];
			if (!Seg.bLateral || !Seg.bHasParams)
			{
				continue;
			}
			const double Dist = Grid.DistanceTo(Index, P);
			if (Dist >= PrimaryDist * MedialTieRatio || Dist >= BestDist)
			{
				continue;
			}
			// Does the vertex lie BETWEEN the two kerbs? Opposing directions say yes; the same direction says
			// this is the same kerb seen further along, which must not be blended with itself.
			const FVector2d FromPrimary = P - Projected;
			const FVector2d FromRival = P - ClosestPointOnSegment(Seg, P);
			if (FromPrimary.Dot(FromRival) >= 0.0)
			{
				continue;
			}
			Best = &Seg;
			BestDist = Dist;
		}
		return Best;
	}

	/** What one vertex resolved: how far down, and which segment's settings decided it (diagnostics only). */
	struct FVertexProfile
	{
		double Drop = 0.0;
		int32 SourceIndex = INDEX_NONE;
	};

	/**
	 * THE DROP AT ONE VERTEX -- the whole rule, for both sides of the kerb, in one place.
	 *
	 * ONE FUNCTION BECAUSE THE RULE IS ONE RULE. The two sides share it entirely: *the kerb you sit behind
	 * decides whether there is a profile here at all, and whose*. They differ in exactly two lines, marked
	 * below -- where the settings are sampled, and what distance the formula is evaluated at.
	 *
	 * Written apart, they drifted within a single day: the in-region path was tightened to respect an
	 * unprofiled kerb while the outboard path kept hunting for the nearest segment that HAD settings at any
	 * distance, and a road with no Cross Section came out with a flat carriageway and a sidewalk bent down to
	 * some other road's full depth. Nothing about that was subtle except that the two halves were 40 lines
	 * apart inside a 600-line function.
	 */
	FVertexProfile ResolveVertexProfile(const FRoadSegmentIndex& Grid, const TArray<FContourSegment>& Segments,
	                                    const FVector2d& P, bool bInRegion, const FBlendWindow& Window,
	                                    double MaxSearchRadius, TArray<int32>& Candidates)
	{
		FVertexProfile Out;

		if (bInRegion)
		{
			// Inside the asphalt: the drop follows the distance to the nearest REAL kerb, and the settings are
			// mixed around the vertex itself. No kerb in range means the middle of a wide surface -- flat, and
			// deliberately no fallback, which would sink a junction's centre to full depth.
			FBlendResult Blend = BlendParamsInRadius(Grid, Segments, P, Window, Candidates);
			if (!Blend.HasKerb())
			{
				return Out;
			}

			// An empty mix falls back to the nearest lateral segment's OWN params -- never to a search. The
			// search used to escalate across the whole scope, so a vertex on a no-attribute road's kerb, at
			// distance ~0 from its own edge, inherited some distant road's Depth at essentially full strength
			// and punched a 2 m pit. This keeps the case the escalation existed for (a blend radius set below
			// the falloff width: the kerb is found, the mix window is simply too small to reach it).
			if (!Blend.bHasMix && Segments.IsValidIndex(Blend.NearestLateralIndex)
				&& Segments[Blend.NearestLateralIndex].bHasParams)
			{
				Blend.Params = Segments[Blend.NearestLateralIndex].Params;
				Blend.bHasMix = true;
				Blend.DeepestIndex = Blend.NearestLateralIndex;
			}
			if (Blend.bHasMix)
			{
				Out.Drop = Blend.Params.EvalDrop(Blend.NearestLateral); // <-- differs: distance to the kerb
				Out.SourceIndex = Blend.DeepestIndex;
			}
			return Out;
		}

		// OUTSIDE the asphalt (sidewalk, kerb island, spline fill). Same rule, same question of the same kerb:
		// the nearest LATERAL segment, whether or not it carries settings. Asking for the nearest segment WITH
		// settings instead is what made a sidewalk skip its own silent kerb and ride down with a road it has
		// nothing to do with.
		//
		// The DISTANCE is unbounded here on purpose: everything outboard rides down with its kerb however far
		// out it is, and bounding the search would put a cliff at the radius instead of a plateau.
		FVector2d Projected = P;
		const FContourSegment* Behind =
			FindNearestLateralSegment(Grid, Segments, P, Window.Radius, MaxSearchRadius, &Projected);
		if (!Behind || !Behind->bHasParams)
		{
			return Out;
		}

		// The mix is taken around the PROJECTION, not the vertex: weighting by distance from the vertex sweeps a
		// wider stretch of contour for the far side of a sidewalk than for the near side, which tilts a strip
		// that must stay flat across its own width.
		FBlendResult Blend = BlendParamsInRadius(Grid, Segments, Projected, Window, Candidates);
		if (!Blend.bHasMix)
		{
			Blend.Params = Behind->Params; // nothing around the projection either -- take the kerb itself
			Blend.DeepestIndex = int32(Behind - Segments.GetData());
		}

		// THE MEDIAL AXIS: where two roads face each other across a gap, blend their PROJECTIONS.
		//
		// Choosing one kerb makes the outboard ground a hard Voronoi partition, and the seam between two cells
		// is a cliff of the full difference in Depth -- 170 cm where a 200 road faces a 30 one. Blending fixes
		// it, but ONLY in this shape: two projections, each resolved in a window around a FIXED point on the
		// contour, combined by how close the two kerbs are RELATIVE to each other.
		//
		// The tempting shape -- widen the weight window around the vertex until it reaches both kerbs -- is the
		// trap this file already documents. That window grows with the vertex's own distance, so the far side of
		// a sidewalk averages a longer stretch of kerb than the near side and the strip tilts across its width.
		// Two fixed projections do not have that property at all.
		//
		// The weight has COMPACT SUPPORT in the distance RATIO: 1 when the two kerbs are equidistant, 0 once the
		// rival is TieRatio times further. So deep inside one road's territory the rival contributes exactly
		// nothing and this is bit-for-bit the single-kerb answer -- which is what keeps a lone road, and every
		// existing test of one, unchanged.
		// THE DISTANCE IS FROM THE VERTEX, not from the projection. Blend.NearestLateral above was measured
		// around Projected -- which lies ON the kerb, so it is ~0 and would call off the rival search every
		// time. This one is what "how far am I from my own kerb" actually means here.
		const double PrimaryDist = FVector2d::Distance(P, Projected);

		if (const FContourSegment* Rival = FindRivalKerb(Grid, Segments, P, Projected, PrimaryDist,
			MaxSearchRadius, Candidates))
		{
			const double RivalDist = FMath::Sqrt(FMath::Max(
				TSegment2<double>::FastDistanceSquared(Rival->A, Rival->B, P), 0.0));
			const double Ratio = (PrimaryDist > UE_DOUBLE_SMALL_NUMBER) ? RivalDist / PrimaryDist : 1.0;
			const double W = 1.0 - (Ratio - 1.0) / (MedialTieRatio - 1.0);

			if (W > 0.0)
			{
				FVector2d RivalProjected = ClosestPointOnSegment(*Rival, P);
				FBlendResult RivalBlend = BlendParamsInRadius(Grid, Segments, RivalProjected, Window, Candidates);
				if (!RivalBlend.bHasMix)
				{
					RivalBlend.Params = Rival->Params;
				}

				const double Weight = W * W; // squared, so the handover eases in rather than starting linearly
				const double Sum = 1.0 + Weight;
				Blend.Params.Depth = (Blend.Params.Depth + Weight * RivalBlend.Params.Depth) / Sum;
				Blend.Params.FalloffWidth = (Blend.Params.FalloffWidth + Weight * RivalBlend.Params.FalloffWidth) / Sum;
				Blend.Params.Exponent = (Blend.Params.Exponent + Weight * RivalBlend.Params.Exponent) / Sum;
			}
		}

		// Past the edge, which the formula treats as a plateau at full depth: the ground under a curb sinks
		// parallel with the road, so the curb keeps its height. Distance 0 rather than Depth directly, so the
		// one formula stays the only one.
		Out.Drop = Blend.Params.EvalDrop(0.0); // <-- differs: always the plateau
		Out.SourceIndex = Blend.DeepestIndex;
		return Out;
	}

	/** The lane polygon a contour segment belongs to: its inner triangle's owner when that is a lane, else any
	 *  driving lane covering one of its endpoints (an island triangle has no owner of its own). */
	const FProceduralPolygon_RoadLane* ResolveLanePolygon(const FRoadTriangulationData& Data,
	                                                      const FProceduralPolygon* TriOwner, const FIndex2i& EdgeV)
	{
		if (TriOwner && TriOwner->GetType() == ERoadPolygonType::RoadLane)
		{
			return static_cast<const FProceduralPolygon_RoadLane*>(TriOwner);
		}
		for (int32 Corner = 0; Corner < 2; ++Corner)
		{
			const int32 VID = (Corner == 0) ? EdgeV.A : EdgeV.B;
			if (!Data.Vertices3d.IsValidIndex(VID))
			{
				continue;
			}
			for (const TPair<const FProceduralPolygon*, FRoadVertexInfo>& It : Data.Vertices3d[VID].Infos)
			{
				if (It.Key->GetType() == ERoadPolygonType::RoadLane && It.Key->GetRoadZone().GetPtr<FRoadZoneDriving>())
				{
					return static_cast<const FProceduralPolygon_RoadLane*>(It.Key);
				}
			}
		}
		return nullptr;
	}

	/** The Cross Section attribute of a lane's own section, or null. Cached per polygon -- the map lives in the
	 *  cloned spline, which does not change for the whole build. */
	const FRoadLaneAttribute* FindCrossSectionAttribute(const FProceduralPolygon_RoadLane& Lane)
	{
		for (const TPair<TSoftClassPtr<URoadLaneAttributeDescriptor>, FRoadLaneAttribute>& It : Lane.GetSection().Attributes)
		{
			if (It.Value.IsChildOf<FRoadLaneAttributeCrossSectionValue>())
			{
				return &It.Value;
			}
		}
		return nullptr;
	}
	/**
	 * Everything this pass can say about a result that looks wrong -- PIT, PUNCTURE and SETTINGS BREAK.
	 *
	 * Lifted out of Build() whole: it is 230 lines about DIAGNOSING a profile inside a function about
	 * COMPUTING one, and every line of it reads the finished ProfileDrop rather than participating in it. The
	 * separation is not cosmetic -- three times today a wrong theory was killed by one of these numbers, and a
	 * detector that lives inside the thing it measures is one nobody dares change.
	 */
	void ReportProfileAnomalies(FRoadTriangulationData& Data, const TArray<int32>& RegionTIDs,
	                            const TBitArray<>& bVertexInRegion, const TArray<FContourSegment>& Segments,
	                            const FBlendWindow& Window, const TArray<double>& MixedDepth,
	                            const TArray<int32>& DepthSource, bool bVerbose)
	{
			const int32 NumVerts = Data.Vertices3d.Num();
			const int32 NumTri = Data.Triangles.Num();

		// WHERE TWO SETTINGS MEET, listed rather than warned about -- after the outboard rule was made to match
		// the in-region one, a profiled road meeting an unprofiled one is a legitimate and DELIBERATE step, so a
		// warning here would fire on scenes that are working as intended. It is still the thing to look at when
		// a joint between two splines comes out with a sharp, crooked change of height: the geometry is a smooth
		// function of the distance to the kerb, so a break in it means the two ends resolved different SETTINGS,
		// and this reports that directly instead of leaving it to be inferred from the shape.
		//
		// Only under the cvar, and only the worst few: it is a hunting tool, not a health check.
		if (bVerbose && MixedDepth.Num() == NumVerts)
		{
			int32 WorstA = INDEX_NONE;
			int32 WorstB = INDEX_NONE;
			double WorstGap = 0.0;
			int32 Breaks = 0;

			auto Consider = [&](int32 A, int32 B)
			{
				const double DA = MixedDepth[A];
				const double DB = MixedDepth[B];
				const double Gap = FMath::Abs(DA - DB);
				// A quarter of the deeper setting, and at least a centimetre: below that the two ends agree for
				// every practical purpose and what is left is the blend doing its job.
				constexpr double GapPerDepth = 0.25;
				constexpr double GapFloorCm = 1.0;
				if (Gap > GapFloorCm && Gap > GapPerDepth * FMath::Max(DA, DB))
				{
					++Breaks;
					if (Gap > WorstGap)
					{
						WorstGap = Gap;
						WorstA = A;
						WorstB = B;
					}
				}
			};
			for (int32 TID : RegionTIDs)
			{
				const FIndex3i& T = Data.Triangles[TID];
				Consider(T.A, T.B);
				Consider(T.B, T.C);
				Consider(T.C, T.A);
			}

			if (WorstA != INDEX_NONE)
			{
				const FVector& VA = Data.Vertices3d[WorstA].Vertex;

				// The DEEPER side's own recorded source, not a search around the break. Searching around the
				// vertex answers "nothing in range" on exactly the case that matters: an OUTBOARD vertex
				// resolves its settings around its PROJECTION onto the kerb it sits behind, and that kerb can be
				// a long way off. The vertex knows where its depth came from; the neighbourhood does not.
				const int32 DeepSide = (MixedDepth[WorstA] >= MixedDepth[WorstB]) ? WorstA : WorstB;
				const int32 SrcIndex = DepthSource[DeepSide];
				FText Source = LOCTEXT("EdgeProfile_BreakSourceUnknown", "the deeper side recorded no source");
				if (Segments.IsValidIndex(SrcIndex))
				{
					const FContourSegment& Src = Segments[SrcIndex];
					const FVector2d Mid = (Src.A + Src.B) * 0.5;
					Source = Src.bExternal
						? FText::Format(LOCTEXT("EdgeProfile_BreakExternal",
							"the deep side came from a road in ANOTHER actor, connected at spline {0}'s end (kerb at {1}, {2}) -- edit it there"),
							FText::AsNumber(Src.SplineIndex),
							FText::AsNumber(FMath::RoundToInt(Mid.X)), FText::AsNumber(FMath::RoundToInt(Mid.Y)))
						: FText::Format(LOCTEXT("EdgeProfile_BreakLocal",
							"the deep side came from the Cross Section on spline {0} at S = {1} cm (kerb at {2}, {3})"),
							FText::AsNumber(Src.SplineIndex), FText::AsNumber(FMath::RoundToInt(Src.SOffset)),
							FText::AsNumber(FMath::RoundToInt(Mid.X)), FText::AsNumber(FMath::RoundToInt(Mid.Y)));
				}

				UE_LOG(LogMetaRoad, Warning,
					TEXT("MetaRoad edge profile:   SETTINGS BREAK at (%.0f, %.0f) -- neighbouring vertices resolved ")
					TEXT("Depth %.1f and %.1f cm; %d such pair(s) in this scope. %s"),
					VA.X, VA.Y, MixedDepth[WorstA], MixedDepth[WorstB], Breaks, *Source.ToString());
			}
			else
			{
				UE_LOG(LogMetaRoad, Log, TEXT("MetaRoad edge profile: no settings breaks between neighbours"));
			}
		}

		// A PIT IS A LOCAL MINIMUM, and that is the only thing worth measuring here.
		//
		// A correct profile is SMOOTH -- it is a function of the distance to the kerb, so two neighbours a row
		// pitch apart differ by one step of the falloff curve. A cliff between them means they resolved
		// DIFFERENT settings, which on a road that looks uniform is always worth a look. Distance from the kerb
		// says nothing on its own: the first version of this asked "deep while far from a kerb" and every hit
		// was a legitimate interior row, because being far from the kerb is exactly what the formula takes as
		// its input.
		//
		// THIS RUNS ON EVERY BUILD and reports through ResultInfo, because a pit is precisely the failure this
		// pipeline is otherwise silent about: the one that prompted it was a 2 m hole in a junction, found by a
		// human staring at a screenshot while the build succeeded without a word. Three linear passes over
		// triangles and vertices -- nothing against the Delaunay it follows.
		TArray<double> MaxNeighbourDrop;
		MaxNeighbourDrop.Init(-1.0, NumVerts);

		auto Pair = [&Data, &MaxNeighbourDrop](int32 A, int32 B)
		{
			MaxNeighbourDrop[A] = FMath::Max(MaxNeighbourDrop[A], Data.Vertices3d[B].ProfileDrop);
			MaxNeighbourDrop[B] = FMath::Max(MaxNeighbourDrop[B], Data.Vertices3d[A].ProfileDrop);
		};
		for (int32 TID : RegionTIDs)
		{
			const FIndex3i& T = Data.Triangles[TID];
			Pair(T.A, T.B);
			Pair(T.B, T.C);
			Pair(T.C, T.A);
		}

		// THE PREDICATE IS RELATIVE TO THE VERTEX'S OWN DROP, not to the deepest drop in the scope, so it means
		// the same thing on a 5 cm gutter and on a 2 m one: "this vertex is more than a third deeper than the
		// deepest thing next to it". The absolute floor only keeps sub-millimetre arithmetic out of the report:
		// a warning that fires on invisible things is one nobody looks at twice.
		//
		// The real kerb cannot land here however steep the falloff: a kerb vertex is deeper than its INBOARD
		// neighbours but equal to the ones beside it along the kerb, so it is not a local minimum at all.
		// Deeper than every neighbour by this fraction of its OWN drop -- relative, so the test means the same on
		// a 5 cm gutter and a 2 m one -- and by at least the absolute floor, below which a step is neither
		// visible nor actionable.
		constexpr double ExcessPerDrop = 0.34;
		constexpr double ExcessFloorCm = 2.0;

		int32 PitCount = 0;
		int32 WorstPitVID = INDEX_NONE;
		double WorstPitDrop = 0.0;
		double WorstPitExcess = 0.0;

		for (int32 VID = 0; VID < NumVerts; ++VID)
		{
			if (!bVertexInRegion[VID] || MaxNeighbourDrop[VID] < 0.0)
			{
				continue;
			}
			const double Drop = Data.Vertices3d[VID].ProfileDrop;
			const double Excess = Drop - MaxNeighbourDrop[VID];
			if (Drop <= 0.0 || Excess <= ExcessPerDrop * Drop || Excess <= ExcessFloorCm)
			{
				continue;
			}

			++PitCount;
			if (bVerbose && PitCount <= 10)
			{
				const FVector& V = Data.Vertices3d[VID].Vertex;
				UE_LOG(LogMetaRoad, Warning,
					TEXT("MetaRoad edge profile:   PIT vid %d at (%.0f, %.0f) -- drop %.1f cm, %.1f cm deeper than every neighbour"),
					VID, V.X, V.Y, Drop, Excess);
			}
			if (Excess > WorstPitExcess)
			{
				WorstPitExcess = Excess;
				WorstPitDrop = Drop;
				WorstPitVID = VID;
			}
		}

		// THE OTHER HALF, and it cannot be seen by the loop above: a vertex OUTSIDE the region takes the outboard
		// plateau at full depth, and if it is surrounded by asphalt that is a puncture rather than a sidewalk.
		// It never enters the adjacency above, because that one is built from region triangles only and an
		// out-of-region vertex belongs to none of them -- so it needs its own pass over ALL triangles.
		TArray<int32> NeighboursInRegion;
		TArray<int32> NeighboursTotal;
		NeighboursInRegion.Init(0, NumVerts);
		NeighboursTotal.Init(0, NumVerts);

		auto Count = [&](int32 A, int32 B)
		{
			NeighboursTotal[A] += 1;
			NeighboursTotal[B] += 1;
			NeighboursInRegion[A] += bVertexInRegion[B] ? 1 : 0;
			NeighboursInRegion[B] += bVertexInRegion[A] ? 1 : 0;
		};
		for (int32 TID = 0; TID < NumTri; ++TID)
		{
			const FIndex3i& T = Data.Triangles[TID];
			Count(T.A, T.B);
			Count(T.B, T.C);
			Count(T.C, T.A);
		}

		int32 Punctures = 0;
		int32 FirstPuncture = INDEX_NONE;
		for (int32 VID = 0; VID < NumVerts; ++VID)
		{
			if (bVertexInRegion[VID] || NeighboursTotal[VID] == 0)
			{
				continue;
			}
			if (NeighboursInRegion[VID] == NeighboursTotal[VID])
			{
				if (bVerbose && Punctures < 10)
				{
					const FVector& V = Data.Vertices3d[VID].Vertex;
					UE_LOG(LogMetaRoad, Warning,
						TEXT("MetaRoad edge profile:   PUNCTURE vid %d at (%.0f, %.0f) -- outside the region, ")
						TEXT("every neighbour inside it, drop %.1f cm"),
						VID, V.X, V.Y, Data.Vertices3d[VID].ProfileDrop);
				}
				++Punctures;
				if (FirstPuncture == INDEX_NONE)
				{
					FirstPuncture = VID;
				}
			}
		}

		if (bVerbose)
		{
			UE_LOG(LogMetaRoad, Log, TEXT("MetaRoad edge profile: %d local pit(s), %d puncture(s)"),
				PitCount, Punctures);
		}

		// ONE warning naming the WORST one, not N naming each: a scene with a bad Depth usually has one road
		// carrying it, and a warning per affected vertex would bury the count that matters. The position is
		// world XY so it can be flown to; the "deeper than every neighbour" figure is what says this is a pit
		// rather than a legitimately deep gutter.
		if (WorstPitVID != INDEX_NONE)
		{
			const FVector& V = Data.Vertices3d[WorstPitVID].Vertex;

			// Name the segment that sank it, not just the vertex that sank -- see DescribeDeepestSourceNear.
			const FText Source = DescribeDeepestSourceNear(Segments, FVector2d(V.X, V.Y), Window.Radius);

			Data.ResultInfo.AddWarning({ 0, FText::Format(LOCTEXT("EdgeProfile_LocalPit",
				"Cross-section profile: {0} vertex/vertices sit deeper than every neighbour -- the worst at ({1}, {2}) is {3} cm down, {4} cm below anything next to it. A gutter is smooth, so a step like this is two different Cross Section settings meeting: {5}."),
				FText::AsNumber(PitCount),
				FText::AsNumber(FMath::RoundToInt(V.X)), FText::AsNumber(FMath::RoundToInt(V.Y)),
				FText::AsNumber(FMath::RoundToInt(WorstPitDrop)),
				FText::AsNumber(FMath::RoundToInt(WorstPitExcess)),
				Source) });
		}

		// A puncture is never authorable: the vertex belongs to no driving triangle while every vertex around it
		// does, so it takes the outboard plateau in the middle of the asphalt. That is a build defect, not a
		// setting, and it has no user-facing dial at all.
		if (Punctures > 0 && FirstPuncture != INDEX_NONE)
		{
			const FVector& V = Data.Vertices3d[FirstPuncture].Vertex;
			Data.ResultInfo.AddWarning({ 0, FText::Format(LOCTEXT("EdgeProfile_Puncture",
				"Cross-section profile: {0} vertex/vertices are enclosed by the driving surface but belong to none of it, so they drop to full depth -- one is at ({1}, {2}). This is a triangulation problem rather than a setting."),
				FText::AsNumber(Punctures),
				FText::AsNumber(FMath::RoundToInt(V.X)), FText::AsNumber(FMath::RoundToInt(V.Y))) });
		}
	}

}

bool MetaRoad::EdgeProfile::Build(FRoadTriangulationData& Data, FText& OutWarning)
{
	const int32 NumTri = Data.Triangles.Num();
	const int32 NumVerts = Data.Vertices3d.Num();
	if (NumTri == 0 || NumVerts == 0)
	{
		return false;
	}

	// ========================== 1. The merged driveable region ==========================
	// Membership is the UNION of the driving polygons' claims (that is what FDriveSurfaceOp emits -- its
	// priority sort only decides WHO owns a shared triangle, not whether it is in), plus the island triangles.
	const TArray<const FProceduralPolygon*> DrivingSorted =
		RegionUtils::GatherSurfacePolygonsSorted<FRoadZoneDriving>(Data);
	if (DrivingSorted.IsEmpty())
	{
		return false; // nothing driveable in this scope -- no edges to speak of
	}

	TArray<const FProceduralPolygon*> TriOwner;
	TriOwner.Init(nullptr, NumTri);
	TBitArray<> bTriInRegion(false, NumTri);
	for (const FProceduralPolygon* Poly : DrivingSorted)
	{
		for (int32 TID : Poly->TrianglesIDs)
		{
			if (TriOwner.IsValidIndex(TID))
			{
				bTriInRegion[TID] = true;
				if (TriOwner[TID] == nullptr)
				{
					TriOwner[TID] = Poly; // highest priority wins, thanks to the sort
				}
			}
		}
	}
	for (int32 TID : RegionUtils::GetFilledIslandTriangles(Data, FRoadZoneDriving::StaticStruct()))
	{
		if (bTriInRegion.IsValidIndex(TID))
		{
			bTriInRegion[TID] = true; // island: in the region, but owned by nobody
		}
	}

	TArray<int32> RegionTIDs;
	RegionTIDs.Reserve(NumTri);
	for (int32 TID = 0; TID < NumTri; ++TID)
	{
		if (bTriInRegion[TID])
		{
			RegionTIDs.Add(TID);
		}
	}
	if (RegionTIDs.IsEmpty())
	{
		return false;
	}

	// ========================== 2. Contour of the region ==========================
	// Flattened copy of the base mesh, exactly like FSpatialQuery::Build makes its Mesh2d.
	FDynamicMesh3 Flat(false, false, false, false);
	for (int32 VID = 0; VID < NumVerts; ++VID)
	{
		const FVector& V = Data.Vertices3d[VID].Vertex;
		const int32 NewVID = Flat.AppendVertex(FVector3d(V.X, V.Y, 0.0));
		check(NewVID == VID);
	}
	for (int32 TID = 0; TID < NumTri; ++TID)
	{
		Flat.InsertTriangle(TID, Data.Triangles[TID]); // non-manifold inserts fail; the loop finder reports it
	}

	FMeshRegionBoundaryLoops Loops(&Flat, RegionTIDs, true);

	// DIAGNOSTIC for the "pit in the middle of a junction" report, and the one number that tells the two
	// candidate causes apart.
	//
	// Every loop of the merged region is treated as a kerb, HOLE LOOPS INCLUDED -- deliberately, because a real
	// non-driveable island inside an interchange does have a kerb round it. But a hole appears for a second,
	// unintended reason too: a pocket of triangles that no driving polygon claimed AND that the island fill did
	// not absorb. GetFilledIslandTriangles seeds on ">= 2 corners carry the target zone" and then grows only
	// across shared EDGES, so a small pocket whose corners sit mostly on sidewalk boundaries is seeded by
	// nothing and reachable from nothing. It stays outside the region, its rim becomes contour, and every
	// vertex within FalloffWidth of it drops -- a pit a few metres across, in the middle of the asphalt.
	//
	// So: `unfilled` > 0 with a small hole loop at the same place is that bug. `unfilled` == 0 with a hole loop
	// there is an authored island doing exactly what it is supposed to.
	if (CVarEdgeProfileContourStats.GetValueOnAnyThread() != 0)
	{
		int32 Unfilled = 0;
		FVector2d UnfilledSample = FVector2d::ZeroVector;
		for (int32 TID = 0; TID < NumTri; ++TID)
		{
			if (bTriInRegion[TID] || Data.IsTriangleClaimed(TID))
			{
				continue;
			}
			const FIndex3i& T = Data.Triangles[TID];
			const FVector& A = Data.Vertices3d[T.A].Vertex;
			const FVector& B = Data.Vertices3d[T.B].Vertex;
			const FVector& C = Data.Vertices3d[T.C].Vertex;
			UnfilledSample = FVector2d((A.X + B.X + C.X) / 3.0, (A.Y + B.Y + C.Y) / 3.0);
			++Unfilled;
		}

		UE_LOG(LogMetaRoad, Log,
			TEXT("MetaRoad edge profile: region %d of %d triangles, %d contour loop(s), %d unclaimed-and-unfilled")
			TEXT("%s"),
			RegionTIDs.Num(), NumTri, Loops.Loops.Num(), Unfilled,
			Unfilled > 0 ? *FString::Printf(TEXT(" (one at %.0f, %.0f)"), UnfilledSample.X, UnfilledSample.Y)
			             : TEXT(""));

		// Signed area in world XY, so a loop can be matched against what is on screen: the outer contour is the
		// big one, and a pit shows up as a small loop sitting where the pit is.
		for (int32 LoopIndex = 0; LoopIndex < Loops.Loops.Num(); ++LoopIndex)
		{
			const TArray<int>& LoopVerts = Loops.Loops[LoopIndex].Vertices;
			double Area2 = 0.0;
			FVector2d Centre = FVector2d::ZeroVector;
			for (int32 i = 0; i < LoopVerts.Num(); ++i)
			{
				const FVector& P = Data.Vertices3d[LoopVerts[i]].Vertex;
				const FVector& Q = Data.Vertices3d[LoopVerts[(i + 1) % LoopVerts.Num()]].Vertex;
				Area2 += P.X * Q.Y - Q.X * P.Y;
				Centre += FVector2d(P.X, P.Y);
			}
			if (LoopVerts.Num() > 0)
			{
				Centre /= double(LoopVerts.Num());
			}
			UE_LOG(LogMetaRoad, Log,
				TEXT("MetaRoad edge profile:   loop %d -- %d verts, area %.0f cm2, centre (%.0f, %.0f)"),
				LoopIndex, LoopVerts.Num(), FMath::Abs(Area2) * 0.5, Centre.X, Centre.Y);
		}
	}

	if (Loops.bFailed || Loops.Loops.Num() == 0)
	{
		OutWarning = LOCTEXT("EdgeProfile_NoContour",
			"FRoadTriangulationData: cross-section profile skipped -- could not trace the driving surface contour (overlapping splines can make it non-manifold).");
		return false;
	}

	// ========================== 3. End-cap edges ==========================
	const TMap<uint64, FCapRef> CapEdges = RegionUtils::GatherCapEdges(Data);

	// ========================== 4. Contour segments + attribution ==========================
	TMap<const FProceduralPolygon_RoadLane*, const FRoadLaneAttribute*> AttributeCache;
	TArray<FContourSegment> Segments;
	// Two maxima, because the mix is a CONVEX COMBINATION of every params-carrying segment in range -- an
	// inactive profile (Depth 0) with a wide falloff still pulls the mixed FalloffWidth up. The auto blend radius
	// keeps taking the ACTIVE maximum (a Depth-0 attribute has no business widening the settings smear), while
	// the kerb search has to reach the widest mixable falloff or it truncates the slope. See BlendParamsInRadius.
	double MaxActiveFalloffWidth = 0.0;
	double MaxMixableFalloffWidth = 0.0;
	bool bAnyActiveProfile = false;
	int32 UnresolvedSegments = 0;

	for (const FEdgeLoop& Loop : Loops.Loops)
	{
		for (int32 EID : Loop.Edges)
		{
			if (!Flat.IsEdge(EID))
			{
				continue;
			}
			const FIndex2i EdgeV = Flat.GetEdgeV(EID);
			const FIndex2i EdgeT = Flat.GetEdgeT(EID);

			const int32 InnerTID =
				(EdgeT.A != FDynamicMesh3::InvalidID && bTriInRegion.IsValidIndex(EdgeT.A) && bTriInRegion[EdgeT.A])
					? EdgeT.A : EdgeT.B;

			FContourSegment Seg;
			Seg.A = FVector2d(Data.Vertices3d[EdgeV.A].Vertex.X, Data.Vertices3d[EdgeV.A].Vertex.Y);
			Seg.B = FVector2d(Data.Vertices3d[EdgeV.B].Vertex.X, Data.Vertices3d[EdgeV.B].Vertex.Y);

			const FCapRef* Cap = CapEdges.Find(MakeEdgeKey(EdgeV.A, EdgeV.B));

			// The rule itself lives in RegionUtils, because the surface density asks the same question -- see
			// IsLateralContourEdge for why a cap at a spline end is exempt unconditionally, why a lane cut
			// mid-road is an edge by default, and why an internal joint never reaches a contour at all.
			Seg.bLateral = RegionUtils::IsLateralContourEdge(CapEdges, EdgeV.A, EdgeV.B, Data.Params.bLaneCutsAreEdges);

			// A cap at a real spline end that is wired to a road OUTSIDE this scope publishes THAT road's
			// settings. Distance still comes from lateral segments only, so this hands the profile over without
			// carving a trench across the joint.
			const FRoadEdgeProfileParams* External =
				(Cap && Cap->bIsSplineEnd) ? Data.Inputs.FindExternalEdgeProfile(Cap->SplineIndex, Cap->bAtStart) : nullptr;
			if (External)
			{
				Seg.Params = *External;
				Seg.bHasParams = true;
				Seg.bExternal = true;
				Seg.SplineIndex = Cap->SplineIndex; // the cap's OWN spline; the depth belongs to its neighbour
			}
			else
			{
				const FProceduralPolygon* Owner = TriOwner.IsValidIndex(InnerTID) ? TriOwner[InnerTID] : nullptr;
				if (const FProceduralPolygon_RoadLane* Lane = ResolveLanePolygon(Data, Owner, EdgeV))
				{
					const FRoadLaneAttribute** Cached = AttributeCache.Find(Lane);
					const FRoadLaneAttribute* Attribute = Cached ? *Cached
					                                            : AttributeCache.Add(Lane, FindCrossSectionAttribute(*Lane));
					if (Attribute)
					{
						// Section-relative S, like every other attribute reader. Averaged over the two endpoints
						// so a segment straddling a key reads the middle rather than one side.
						const FRoadVertexInfo* InfoA = Data.Vertices3d[EdgeV.A].Infos.Find(Lane);
						const FRoadVertexInfo* InfoB = Data.Vertices3d[EdgeV.B].Infos.Find(Lane);
						if (InfoA || InfoB)
						{
							const double SAbs = (InfoA && InfoB) ? (InfoA->Pos.SOffset + InfoB->Pos.SOffset) * 0.5
							                                     : (InfoA ? InfoA->Pos.SOffset : InfoB->Pos.SOffset);
							// Evaluate's fallback, returned when the attribute EXISTS but holds no keys. Depth is
							// zeroed explicitly rather than left to the struct's default: this sentinel means "no
							// profile here", and tying that meaning to FRoadEdgeProfileParams::Depth's default
							// makes raising that default (an authoring convenience) silently carve a gutter into
							// every road carrying an empty Cross Section attribute.
							static const FRoadLaneAttributeCrossSectionValue Off = MakeEdgeProfileOff();
							Seg.Params = Attribute->Evaluate(SAbs - Lane->GetSection().SOffset, Off).Profile;
							Seg.bHasParams = true;
							Seg.SplineIndex = Lane->GetSplineIndex();
							Seg.SOffset = SAbs;
						}
					}
					else
					{
						// A LANE THAT RESOLVED AND CARRIES NO CROSS SECTION IS AN EXPLICIT ZERO, not an absence.
						//
						// Without this the two spellings of one intent behave differently: a lane whose attribute
						// EXISTS but holds no keys already evaluates to MakeEdgeProfileOff() and joins the mix as
						// a genuine 0, while a lane with no attribute at all was dropped from the mix entirely.
						// So a vertex within the blend radius of a deep road took that road's depth outright --
						// nothing pulled it back down -- and the vertex just past the radius took nothing. The
						// result is a STEP at the blend radius instead of a ramp, and it is the whole of what a
						// profiled road meeting an unprofiled one looked like: measured on a real interchange,
						// 567 neighbouring pairs resolving 0 against 200 cm.
						//
						// Blending it as zero makes that transition what it should always have been: a weighted
						// average that decays from the authored depth to nothing across the radius.
						//
						// Only when the LANE RESOLVED. An attribution that failed outright still contributes
						// nothing, because "we could not tell" is not the same statement as "no gutter here", and
						// diluting the mix with unknowns is how a plateau turns into noise (see the rule above).
						Seg.Params = MakeEdgeProfileOff().Profile;
						Seg.bHasParams = true;
						Seg.SplineIndex = Lane->GetSplineIndex();
					}
				}
			}

			if (Seg.bHasParams)
			{
				MaxMixableFalloffWidth = FMath::Max(MaxMixableFalloffWidth, Seg.Params.FalloffWidth);
				if (Seg.Params.IsActive())
				{
					bAnyActiveProfile = true;
					MaxActiveFalloffWidth = FMath::Max(MaxActiveFalloffWidth, Seg.Params.FalloffWidth);
				}
			}
			else
			{
				// ATTRIBUTION FAILED HERE, and nothing else in this pass will say so.
				//
				// Since a lane that resolves without a Cross Section contributes an explicit zero, the ONLY way
				// to land here is that the segment could not be traced back to a lane at all -- no owner, or no
				// FRoadVertexInfo on either endpoint. Such a segment carries neither settings nor a veto: it is
				// simply absent from every mix, so the profile quietly resolves from whatever else is in range.
				// That is the pipeline's signature failure mode -- a plausible mesh and no complaint -- and it
				// was the one state this pass still had no number for.
				++UnresolvedSegments;
			}
			Segments.Add(MoveTemp(Seg));
		}
	}

	// A HANDFUL of unresolved segments is ordinary -- a junction eye contributes contour nobody's lane owns.
	// A MAJORITY of them means attribution is broken, and the profile then resolves from whatever happens to be
	// in range instead of from the road that authored it. Loud, because nothing else in this pass would say so.
	if (UnresolvedSegments * 2 > Segments.Num() && Segments.Num() > 0)
	{
		Data.ResultInfo.AddWarning({ 0, FText::Format(LOCTEXT("EdgeProfile_Unresolved",
			"Cross-section profile: {0} of {1} contour segments could not be traced back to a road lane, so they contribute no settings. The gutter on this scope is resolved from whatever else is in range rather than from the roads that authored it."),
			FText::AsNumber(UnresolvedSegments), FText::AsNumber(Segments.Num())) });
	}

	if (!bAnyActiveProfile)
	{
		return false; // no road in this scope asked for a profile -- leave the mesh flat, and say nothing
	}

	// ========================== 5. Per-vertex drop ==========================
	// AUTO IS A FLAG, NOT A ZERO. The automatic radius is the largest ACTIVE FalloffWidth -- the width the drop
	// itself reaches, and therefore the narrowest window in which a handover between two roads cannot leave a
	// step. A Depth-0 attribute has no business widening the settings smear, which is why this takes the active
	// maximum while the kerb search takes the mixable one.
	const double Radius = Data.Params.bOverrideEdgeProfileBlendRadius
		? Data.Params.EdgeProfileBlendRadius
		: MaxActiveFalloffWidth;
	const double LateralRadius = MaxMixableFalloffWidth; // >= any mixed FalloffWidth, so EvalDrop is 0 past it
	if (Radius <= 0.0 || LateralRadius <= 0.0)
	{
		return false;
	}

	FRoadSegmentIndex Grid;
	BuildSegmentIndex(Grid, Segments, FMath::Max(Radius, LateralRadius));
	if (Grid.IsEmpty())
	{
		return false;
	}

	TBitArray<> bVertexInRegion(false, NumVerts);
	for (int32 TID : RegionTIDs)
	{
		const FIndex3i& T = Data.Triangles[TID];
		bVertexInRegion[T.A] = true;
		bVertexInRegion[T.B] = true;
		bVertexInRegion[T.C] = true;
	}

	const double MaxSearchRadius = FMath::Max(Data.Bounds.MaxDim(), Radius * 2.0);
	TArray<int32> Candidates;

	// The DEPTH each vertex resolved, 0 where no profile reached it. Kept only for the diagnostic below: a step
	// at a road-to-road boundary is a discontinuity in the SETTINGS, and measuring the settings directly says so
	// outright instead of leaving it to be inferred from the geometry they produced.
	const bool bVerbose = CVarEdgeProfileContourStats.GetValueOnAnyThread() != 0;
	TArray<double> MixedDepth;
	TArray<int32> DepthSource; // the contour segment the deepest contribution came from, INDEX_NONE if none
	if (bVerbose)
	{
		MixedDepth.Init(0.0, NumVerts);
		DepthSource.Init(INDEX_NONE, NumVerts);
	}

	const FBlendWindow Window{ Radius, LateralRadius };

	for (int32 VID = 0; VID < NumVerts; ++VID)
	{
		const FVector& V3 = Data.Vertices3d[VID].Vertex;
		const FVector2d P(V3.X, V3.Y);

		const FVertexProfile Resolved = ResolveVertexProfile(
			Grid, Segments, P, bVertexInRegion[VID], Window, MaxSearchRadius, Candidates);

		Data.Vertices3d[VID].ProfileDrop = Resolved.Drop;

		if (bVerbose && Resolved.Drop > 0.0)
		{
			MixedDepth[VID] = Segments.IsValidIndex(Resolved.SourceIndex)
				? Segments[Resolved.SourceIndex].Params.Depth : 0.0;
			DepthSource[VID] = Resolved.SourceIndex;
		}
	}

	ReportProfileAnomalies(Data, RegionTIDs, bVertexInRegion, Segments, Window, MixedDepth, DepthSource, bVerbose);

	return true;
}

#undef LOCTEXT_NAMESPACE
