/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "DecalCutSelection.h"
#include "DecalEndKinship.h"
#include "DecalOverlapStats.h" // MeasureDecalOverlap, for the report

#include "MetaRoadMeshBuild/Ops/RoadLaneGeometry.h"
#include "MetaRoadMeshBuild/Ops/RoadRegionUtils.h" // MakeEdgeKey
#include "MetaRoadMeshBuild/ProceduralPolygon.h"
#include "MetaRoadMeshBuild/RoadTriangulationData.h"

namespace MetaRoad
{
namespace
{
	/**
	 * The candidate order for placement: TrafficPriority descending, then slot ascending; PlaceByPriority puts
	 * blocked area between the two. The tie-break is the slot -- the polygon's position in Data.Polygons --
	 * because GetObjectIndex() is the spline index for a lane, so every lane of one road reports the same number
	 * and the tie would survive exactly where it matters most. Ties are the normal case: every lane defaults to
	 * the same priority.
	 */
	TArray<int32> PlacementOrder(TConstArrayView<const FProceduralPolygon*> DecalPolys)
	{
		TArray<int32> Order;
		Order.Reserve(DecalPolys.Num());
		for (int32 Slot = 0; Slot < DecalPolys.Num(); ++Slot)
		{
			Order.Add(Slot);
		}
		Order.Sort([&DecalPolys](int32 A, int32 B)
		{
			const double PA = DecalPolys[A]->GetTrafficPriority();
			const double PB = DecalPolys[B]->GetTrafficPriority();
			return (PA != PB) ? (PA > PB) : (A < B);
		});
		return Order;
	}

	/**
	 * Connected runs of a triangle set, with each run's physical size.
	 *
	 * Size is the diagonal of the run's bounding box rather than a triangle count: a count means different
	 * things at different mesh densities, and this threshold has to mean the same on every road.
	 */
	void SplitIntoRuns(
		const FRoadTriangulationData& Data,
		const LaneGeom::FTriAdjacency& Adjacency,
		const TArray<int32>& Tris,
		TArray<TPair<TArray<int32>, double>>& OutRuns)
	{
		const TSet<int32> Pool(Tris);
		TArray<TArray<int32>> Regions;
		LaneGeom::ConnectedRegions(Adjacency, Tris, [&Pool](int32 TID) { return Pool.Contains(TID); }, Regions);
		for (TArray<int32>& Region : Regions)
		{
			const double SizeCm = LaneGeom::BoundsDiagonalCm(Data, Region);
			OutRuns.Add({ MoveTemp(Region), SizeCm });
		}
	}

	/** A region of one lane's triangles as the report names it: where (the mean of its corners), how big (its
	 *  bounding diagonal), whose, and which triangles. */
	FDecalCutReport::FCutSite MakeSite(const FRoadTriangulationData& Data, int32 Slot, const TArray<int32>& TIDs)
	{
		FVector Sum = FVector::ZeroVector;
		for (const int32 TID : TIDs)
		{
			const FIndex3i& T = Data.Triangles[TID];
			Sum += Data.Vertices3d[T.A].Vertex + Data.Vertices3d[T.B].Vertex + Data.Vertices3d[T.C].Vertex;
		}
		FDecalCutReport::FCutSite Site;
		Site.Centre = TIDs.IsEmpty() ? FVector::ZeroVector : Sum / static_cast<double>(3 * TIDs.Num());
		Site.SizeCm = LaneGeom::BoundsDiagonalCm(Data, TIDs);
		Site.Slot = Slot;
		Site.TIDs = TIDs;
		return Site;
	}

	/**
	 * THE SEAM FADE. A fade is a handover and needs someone to hand to: the share re-normalises the survivors
	 * over what the victim still draws, so a fade is taken up only where a survivor shares the kept triangle.
	 * Per seam segment: compensated (a survivor draws both sides) fades in full by distance; uncompensated by
	 * one minus how far the survivors beyond continue the rut -- by distance under a crossing survivor, on the
	 * seam's own vertices only beside a parallel one, each by the width the lane is missing there (CrossingOf
	 * blends the two); a ring vertex carries nothing. Pinned by MetaRoad.Decal.CapOneSeams. [D4]
	 */
	void AccumulateSeamFade(
		const FRoadTriangulationData& Data,
		int32 Slot,
		TConstArrayView<const FProceduralPolygon*> DecalPolys,
		const TMap<int32, TArray<int32, TInlineAllocator<4>>>& Survivors,
		const LaneGeom::FTriAdjacency& Adjacency,
		const FDecalRutCoincidenceRule& Rule,
		const TArray<int32>& Emitted,
		const TArray<int32>& Dropped,
		double RadiusCm,
		FDecalCutPlan& Plan,
		TSet<uint64>& OutWithheld)
	{
		if (Emitted.IsEmpty() || Dropped.IsEmpty() || RadiusCm <= 0.0)
		{
			return;
		}

		const TSet<int32> EmittedSet(Emitted);
		TSet<int32> EmittedVerts;
		TMap<int32, TArray<int32, TInlineAllocator<8>>> KeptAtVertex;
		for (const int32 TID : Emitted)
		{
			const FIndex3i& T = Data.Triangles[TID];
			for (int32 K = 0; K < 3; ++K)
			{
				EmittedVerts.Add(T[K]);
				KeptAtVertex.FindOrAdd(T[K]).Add(TID);
			}
		}

		const FProceduralPolygon* Victim = DecalPolys.IsValidIndex(Slot) ? DecalPolys[Slot] : nullptr;
		const FProceduralPolygon_RoadLane* VictimLane =
			(Victim && Victim->GetType() == ERoadPolygonType::RoadLane) ? static_cast<const FProceduralPolygon_RoadLane*>(Victim) : nullptr;

		// The victim's rings: an uncompensated fade stops at them. A lane's end is a handover to whatever continues
		// it, exact by the end rules, and dimming it is a step against the next lane's start. Compensated fades
		// still apply there -- they are taken up by the survivor that shares the ground. [D4]
		TSet<int32> RingVerts;
		if (VictimLane)
		{
			RingVerts.Append(LaneGeom::CapRing(*VictimLane, true));
			RingVerts.Append(LaneGeom::CapRing(*VictimLane, false));
		}

		// A lane's direction at the middle of an edge, by the lane's own frame at the edge's two vertices.
		auto LaneTangentAt = [&Data](const FProceduralPolygon* Poly, int32 A, int32 B, FVector& OutTangent) -> bool
		{
			const FProceduralPolygon_RoadLane* Lane = LaneGeom::AsLane(Poly);
			const FRoadVertexInfo* IA = Lane ? Data.Vertices3d[A].Infos.Find(Poly) : nullptr;
			const FRoadVertexInfo* IB = Lane ? Data.Vertices3d[B].Infos.Find(Poly) : nullptr;
			if (!IA || !IB)
			{
				return false;
			}
			const double S = 0.5 * (Lane->ResolveFrameSOffset(IA->Pos.SOffset) + Lane->ResolveFrameSOffset(IB->Pos.SOffset));
			OutTangent = LaneGeom::LaneDirectionAtS(*Lane, S);
			return !OutTangent.IsNearlyZero();
		};

		// How much of its width the lane still has at a seam vertex: the farthest any vertex of a kept triangle at
		// it sits across the lane, in the lane's own frame, where Alpha0 spans the lane's width. Negative when
		// the lane's frame is unknown here.
		auto WidthPresentAt = [&](int32 VID) -> double
		{
			const FRoadVertexInfo* Info = VictimLane ? Data.Vertices3d[VID].Infos.Find(Victim) : nullptr;
			const TArray<int32, TInlineAllocator<8>>* Tris = KeptAtVertex.Find(VID);
			if (!Info || !Tris)
			{
				return -1.0;
			}
			double Widest = 0.0;
			for (const int32 TID : *Tris)
			{
				const FIndex3i& T = Data.Triangles[TID];
				for (int32 K = 0; K < 3; ++K)
				{
					if (const FRoadVertexInfo* Other = Data.Vertices3d[T[K]].Infos.Find(Victim))
					{
						Widest = FMath::Max(Widest, FMath::Abs(Other->Alpha0 - Info->Alpha0));
					}
				}
			}
			return Widest;
		};

		// The seam as segments: edges of lost triangles whose both ends survive. An edge, not a vertex, because
		// the distance to a chain of points is lumpy between them while the distance to the chain itself is not.
		// Each carries the weight the judgement below leaves it, and whether a survivor takes up its fade.
		struct FSeamSegment
		{
			FVector A;
			FVector B;
			float Weight;
			bool bCompensated;
		};
		TArray<FSeamSegment> Seam;
		// Seam vertices beside a nearly parallel survivor, with how much of that fade they carry: the fade lives
		// on them and reaches no further -- see the loop below.
		TMap<int32, float> TipVerts;
		TSet<uint64> SeenEdges;
		for (const int32 TID : Dropped)
		{
			const FIndex3i& T = Data.Triangles[TID];
			const TArray<int32, TInlineAllocator<4>>* OnLost = Survivors.Find(TID);
			for (int32 K = 0; K < 3; ++K)
			{
				const int32 A = T[K];
				const int32 B = T[(K + 1) % 3];
				if (!EmittedVerts.Contains(A) || !EmittedVerts.Contains(B))
				{
					continue;
				}
				bool bAlready = false;
				SeenEdges.Add(RegionUtils::MakeEdgeKey(A, B), &bAlready);
				if (bAlready)
				{
					continue;
				}
				++Plan.Report.SeamSegments;
				const FVector& PA = Data.Vertices3d[A].Vertex;
				const FVector& PB = Data.Vertices3d[B].Vertex;

				// The kept triangle on the other side of this edge, when the edge is a true border of the kept
				// ground. An edge that merely has both ends among the kept vertices is still part of the seam as
				// a shape, but has no side to judge: it keeps the full fade.
				int32 KeptAcross = INDEX_NONE;
				if (const TArray<int32, TInlineAllocator<3>>* Near = Adjacency.Find(TID))
				{
					for (const int32 NB : *Near)
					{
						if (!EmittedSet.Contains(NB))
						{
							continue;
						}
						const FIndex3i& N = Data.Triangles[NB];
						const bool bHasA = N.A == A || N.B == A || N.C == A;
						const bool bHasB = N.A == B || N.B == B || N.C == B;
						if (bHasA && bHasB)
						{
							KeptAcross = NB;
							break;
						}
					}
				}

				// WHAT THIS SEGMENT IS: does it border kept ground of the victim at all, and does a survivor draw
				// both its sides. The rule itself is JudgeSeamSegment; here it is only measured.
				FDecalSeamFacts Facts;
				Facts.bBorder = KeptAcross != INDEX_NONE;
				if (Facts.bBorder)
				{
					const TArray<int32, TInlineAllocator<4>>* OnKept = Survivors.Find(KeptAcross);
					if (OnLost && OnKept)
					{
						for (const int32 Other : *OnLost)
						{
							if (OnKept->Contains(Other))
							{
								Facts.bCompensated = true;
								break;
							}
						}
					}
				}

				// HOW THE SURVIVORS BEYOND LIE, measured only where the judgement reads it: a chord and a
				// compensated segment are decided by the two flags above, while this costs a lane tangent and a
				// coincidence per survivor -- and at a cap of two nearly every segment is compensated.
				FDecalCutReport::FSeamReport Report;
				if (Facts.bBorder && !Facts.bCompensated)
				{
					Report.Mid = 0.5 * (PA + PB);
					Report.Victim = Slot;
					FVector VictimTangent;
					const bool bVictimTangent = LaneTangentAt(Victim, A, B, VictimTangent);
					if (bVictimTangent)
					{
						Report.EdgeAngleDeg = static_cast<float>(LaneGeom::AngleBetweenLinesDeg(VictimTangent, (PB - PA).GetSafeNormal()));
					}
					if (OnLost && bVictimTangent)
					{
						for (const int32 Other : *OnLost)
						{
							FVector OtherTangent;
							if (Other == Slot || !DecalPolys.IsValidIndex(Other) || !LaneTangentAt(DecalPolys[Other], A, B, OtherTangent))
							{
								continue;
							}
							const double AngleDeg = LaneGeom::AngleBetweenLinesDeg(VictimTangent, OtherTangent);
							if (AngleDeg < Report.LaneAngleDeg)
							{
								Report.LaneAngleDeg = static_cast<float>(AngleDeg);
								Report.Survivor = Other;
							}
							Facts.Crossing = FMath::Min(Facts.Crossing, static_cast<float>(Rule.CrossingOf(AngleDeg)));
						}
					}
					// Continued by whoever draws the far side, at their least coincident along the edge.
					if (OnLost)
					{
						for (const int32 Other : *OnLost)
						{
							if (!DecalPolys.IsValidIndex(Other))
							{
								continue;
							}
							Facts.Continued = FMath::Max(Facts.Continued, FMath::Min(
								DecalRutCoincidence(Data, Victim, DecalPolys[Other], A, Rule).Get(0.0f),
								DecalRutCoincidence(Data, Victim, DecalPolys[Other], B, Rule).Get(0.0f)));
						}
					}
				}

				const FDecalSeamVerdict Verdict = JudgeSeamSegment(Facts);
				switch (Verdict.Kind)
				{
				case FDecalSeamVerdict::EKind::Chord:       ++Plan.Report.SeamSegmentsUnjudged; break;
				case FDecalSeamVerdict::EKind::Compensated: ++Plan.Report.SeamSegmentsCompensated; break;
				case FDecalSeamVerdict::EKind::Continued:   ++Plan.Report.SeamSegmentsContinued; break;
				case FDecalSeamVerdict::EKind::AlongLane:   ++Plan.Report.SeamSegmentsAlongLane; break;
				case FDecalSeamVerdict::EKind::Ending:      ++Plan.Report.SeamSegmentsEnding; break;
				}
				if (Verdict.bWithheld)
				{
					OutWithheld.Add(RegionUtils::MakeEdgeKey(A, B));
				}
				const bool bCompensated = Verdict.Kind == FDecalSeamVerdict::EKind::Compensated;
				if (!bCompensated && Verdict.Kind != FDecalSeamVerdict::EKind::Chord)
				{
					Report.Continued = Facts.Continued;
					Report.Weight = Verdict.Weight;
					Report.Crossing = Facts.Crossing;
					Plan.Report.UncompensatedSegments.Add(Report);
				}

				if (Verdict.ByDistance > 0.0f)
				{
					Seam.Add({ PA, PB, Verdict.ByDistance, bCompensated });
				}
				if (Verdict.ByGround > 0.0f)
				{
					for (const int32 V : { A, B })
					{
						float& Carried = TipVerts.FindOrAdd(V);
						Carried = FMath::Max(Carried, Verdict.ByGround);
					}
				}
			}
		}
		if (Seam.IsEmpty() && TipVerts.IsEmpty())
		{
			return;
		}

		for (const int32 VID : EmittedVerts)
		{
			const FVector& P = Data.Vertices3d[VID].Vertex;
			float Compensated = 0.0f;
			float Uncompensated = 0.0f;
			for (const FSeamSegment& Segment : Seam)
			{
				const double Distance = LaneGeom::DistanceToSegment(P, Segment.A, Segment.B);
				if (Distance >= RadiusCm)
				{
					continue;
				}
				// SmoothStep: the one fade curve every distance fade in this layer uses.
				const float Here = static_cast<float>(FMath::SmoothStep(0.0, 1.0, 1.0 - Distance / RadiusCm)) * Segment.Weight;
				float& Bucket = Segment.bCompensated ? Compensated : Uncompensated;
				Bucket = FMath::Max(Bucket, Here);
			}
			float Beside = 0.0f; // the parallel survivor's fade, carried by the seam's own vertices
			if (const float* Carried = TipVerts.Find(VID))
			{
				const double Present = WidthPresentAt(VID);
				const double Missing = Present < 0.0 ? 1.0 : 1.0 - FMath::Clamp(Present, 0.0, 1.0);
				Beside = *Carried * static_cast<float>(FMath::SmoothStep(0.0, 1.0, Missing));
			}
			Uncompensated = FMath::Max(Uncompensated, Beside);
			if (Uncompensated > 0.0f && RingVerts.Contains(VID))
			{
				++Plan.Report.RingVerticesSpared;
				Uncompensated = 0.0f;
				Beside = 0.0f;
			}
			if (Beside > 0.0f)
			{
				++Plan.Report.ParallelSeamVertices;
				Plan.Report.ParallelSeamFadeSum += Beside;
			}
			const float Fade = FMath::Max(Compensated, Uncompensated);
			if (Fade > 0.0f)
			{
				// One write per (lane, vertex): this runs once per cut lane over a set of its vertices.
				const FDecalLaneVertexKey Key(Slot, VID);
				checkSlow(!Plan.SeamFade.Contains(Key));
				Plan.SeamFade.Add(Key, Fade);
				if (Compensated <= 0.0f)
				{
					Plan.UncompensatedFade.Add(Key);
				}
			}
		}
	}
}

TOptional<float> DecalRutCoincidence(
	const FRoadTriangulationData& Data,
	const FProceduralPolygon* A,
	const FProceduralPolygon* B,
	int32 VID,
	const FDecalRutCoincidenceRule& Rule)
{
	if (!A || !B || A == B
		|| A->GetType() != ERoadPolygonType::RoadLane || B->GetType() != ERoadPolygonType::RoadLane
		|| !Data.Vertices3d.IsValidIndex(VID))
	{
		return TOptional<float>();
	}
	const FRoadVertexInfo* IA = Data.Vertices3d[VID].Infos.Find(A);
	const FRoadVertexInfo* IB = Data.Vertices3d[VID].Infos.Find(B);
	if (!IA || !IB)
	{
		return TOptional<float>();
	}
	// Linear on purpose: fully coincident recovers the equal split exactly, and unscaled it reaches zero a whole
	// lane apart -- the fall-off the rule's switch changes.
	double Apart = FMath::Abs(IA->Alpha0 - IB->Alpha0);
	if (Rule.bScaleToTrackWidth)
	{
		// |dAlpha0| times the lane width is how far apart the two ruts physically sit; over a track's width that
		// is how far apart they may be and still be one rut. The wider of the two lanes, so that a lane tapered
		// to nothing, whose Alpha0 is noise, cannot make its neighbour divide with a decal the width mask has
		// already faded away. [D18]
		const double WidthA = static_cast<const FProceduralPolygon_RoadLane*>(A)->GetLaneWidthAt(IA->Pos.SOffset);
		const double WidthB = static_cast<const FProceduralPolygon_RoadLane*>(B)->GetLaneWidthAt(IB->Pos.SOffset);
		Apart *= FMath::Max(WidthA, WidthB) / FMath::Max(1.0, Rule.TrackWidthCm);
	}
	double Coincidence = FMath::Clamp(1.0 - Apart, 0.0, 1.0);

	if (Rule.bGateByAngle && Rule.CrossingAngleDeg > 0.0 && Coincidence > 0.0)
	{
		// The angle between the two lanes' directions here, from their splines at the resolved S -- direction-
		// agnostic, since a lane drawn the other way carries the same rut. Whole up to half the angle, gone at
		// the angle, smooth between (CrossingOf). [D7]
		FVector TA, TB;
		if (LaneGeom::LaneDirectionAtVertex(Data, A, VID, TA) && LaneGeom::LaneDirectionAtVertex(Data, B, VID, TB))
		{
			Coincidence *= 1.0 - Rule.CrossingOf(LaneGeom::AngleBetweenLinesDeg(TA, TB));
		}
	}
	return static_cast<float>(Coincidence);
}

FDecalSeamVerdict JudgeSeamSegment(const FDecalSeamFacts& Facts)
{
	FDecalSeamVerdict Verdict;
	if (!Facts.bBorder)
	{
		// A CHORD, not a border: both ends are kept vertices, but no kept triangle of the victim lies across the
		// edge, so there is no side to judge and nothing for a fade of its own to hold on to. Its vertices sit on
		// the true border edges beside it, which set their fade. [D25]
		Verdict.Kind = FDecalSeamVerdict::EKind::Chord;
		return Verdict;
	}
	if (Facts.bCompensated)
	{
		// A survivor draws the kept side as well as the lost one, so the share hands it what the fade lets go:
		// this is the fade as it always was, over the cut's radius, at full strength.
		Verdict.Kind = FDecalSeamVerdict::EKind::Compensated;
		Verdict.Weight = 1.0f;
		Verdict.ByDistance = 1.0f;
		return Verdict;
	}

	// UNCOMPENSATED: only what the survivors beyond do not continue is faded, and how it is faded depends on how
	// they lie. A crossing survivor ends the rut within a metre, so the cut's radius is the taper; a nearly
	// parallel one crosses the tracks so slowly that the cut itself is the taper, so the seam's own vertices
	// carry the fade instead and it reaches no further. Crossing blends the two, so the seam and the share agree
	// on what is one rut and what is two. [D4]
	Verdict.Weight = 1.0f - Facts.Continued;
	Verdict.ByDistance = Verdict.Weight * Facts.Crossing;
	Verdict.ByGround = Verdict.Weight * (1.0f - Facts.Crossing);
	Verdict.Kind =
		(Facts.Continued >= FDecalRutCoincidenceRule::CoincidentFloor) ? FDecalSeamVerdict::EKind::Continued :
		(Facts.Crossing < 0.5f) ? FDecalSeamVerdict::EKind::AlongLane :
		FDecalSeamVerdict::EKind::Ending;
	// Withheld below the mark the hard-edge check uses, so that check can tell a hole in the fade from a seam
	// the rule decided not to fade by distance.
	Verdict.bWithheld = Verdict.ByDistance < 0.5f;
	return Verdict;
}

namespace
{
	/**
	 * ONE CUT, as a sequence of passes over shared state, in the order PlanDecalCut runs them -- the order is a
	 * rule, stated there. Shared: the claims as authored (DecalPolys, TriCoverList, SlotToTris, DecalTIDs,
	 * Adjacency, Order -- built once, never changed), the decision in the making (Kept, and NoRestore for
	 * claims sealed against every later rule), and the plan being filled. Nothing here reads the table's Kept
	 * map before Commit; until then the local Kept set is the truth.
	 */
	struct FDecalCutRun
	{
		const FRoadTriangulationData& Data;
		FDecalClaimTable& Table;
		const int32 Cap;
		const double FadeRadiusCm;
		const FDecalEndKinship& Kinship;
		const TOptional<double> RestoreShorterThanCm;
		const FDecalRutCoincidenceRule& CoincidenceRule;
		const TOptional<double> TailLengthCm;
		const bool bWholeWidthOnly;

		FDecalCutPlan Plan;

		// The road as authored: every claim, never pruned.
		const TConstArrayView<const FProceduralPolygon*> DecalPolys;
		const TMap<int32, TArray<int32, TInlineAllocator<4>>>& TriCoverList;
		TArray<int32> DecalTIDs;                 // every claimed triangle, sorted: nothing depends on map order
		TMap<int32, TArray<int32>> SlotToTris;   // what each lane claims, captured before anything is decided
		LaneGeom::FTriAdjacency Adjacency;
		TArray<int32> Order;                     // placement order: priority, then slot

		// The decision in the making.
		TSet<FDecalClaimKey> Kept;
		TSet<FDecalClaimKey> NoRestore;          // claims sealed against every later rule: the remainder past a tail, and the strips whole-width cuts away
		TMap<int32, TSet<uint64>> WithheldSeamEdges; // slot -> edges the fade rule left hard on purpose

		FDecalCutRun(
			const FRoadTriangulationData& InData, FDecalClaimTable& InTable, int32 InCap, double InFadeRadiusCm,
			const FDecalEndKinship& InKinship, TOptional<double> InRestoreShorterThanCm, const FDecalRutCoincidenceRule& InCoincidenceRule,
			TOptional<double> InTailLengthCm, bool bInWholeWidthOnly)
			: Data(InData)
			, Table(InTable)
			, Cap(InCap)
			, FadeRadiusCm(InFadeRadiusCm)
			, Kinship(InKinship)
			, RestoreShorterThanCm(InRestoreShorterThanCm)
			, CoincidenceRule(InCoincidenceRule)
			, TailLengthCm(InTailLengthCm)
			, bWholeWidthOnly(bInWholeWidthOnly)
			, DecalPolys(InTable.Polys)
			, TriCoverList(InTable.Cover)
		{
			DecalTIDs.Reserve(TriCoverList.Num());
			for (const TPair<int32, TArray<int32, TInlineAllocator<4>>>& It : TriCoverList)
			{
				if (Data.Triangles.IsValidIndex(It.Key))
				{
					DecalTIDs.Add(It.Key);
				}
			}
			DecalTIDs.Sort();
			for (const int32 TID : DecalTIDs)
			{
				for (const int32 Slot : TriCoverList[TID])
				{
					SlotToTris.FindOrAdd(Slot).Add(TID);
				}
			}
			Adjacency = LaneGeom::BuildTriAdjacency(Data, DecalTIDs);
			Order = PlacementOrder(DecalPolys);
		}

		bool HasClaims() const { return !DecalTIDs.IsEmpty(); }

		/** Kept claims on a triangle, for the cap + 1 ceiling: no rule adds a claim to a triangle that already
		 *  carries cap + 1 -- see FDecalCutReport::HeldAtCeiling. [D2] */
		int32 KeptCount(int32 TID) const;
		/** Is this lane's rut on this triangle already drawn by a kept survivor -- coincident at all three
		 *  corners? Then a hole in the lane is no hole at all, and giving the claim back would only stack a copy. */
		bool UnderCoincidentSurvivor(int32 TID, int32 Slot) const;

		void PlaceByPriority();
		void KeepTailsAtJoints();
		void CutToWholeWidth();
		void RestoreShortCuts();
		void Commit() { Table.Commit(Kept); }
		void ReportCutSites();
		void FadeSeamsAndCountRuns();
		void CheckHardEdges();
	};

int32 FDecalCutRun::KeptCount(int32 TID) const
{
	int32 Count = 0;
	if (const TArray<int32, TInlineAllocator<4>>* Cover = TriCoverList.Find(TID))
	{
		for (const int32 Other : *Cover)
		{
			Count += Kept.Contains(FDecalClaimKey(TID, Other)) ? 1 : 0;
		}
	}
	return Count;
}

bool FDecalCutRun::UnderCoincidentSurvivor(int32 TID, int32 Slot) const
{
	const TArray<int32, TInlineAllocator<4>>* Cover = TriCoverList.Find(TID);
	if (!Cover || !DecalPolys.IsValidIndex(Slot))
	{
		return false;
	}
	const FIndex3i& T = Data.Triangles[TID];
	for (const int32 Other : *Cover)
	{
		if (Other == Slot || !DecalPolys.IsValidIndex(Other) || !Kept.Contains(FDecalClaimKey(TID, Other)))
		{
			continue;
		}
		bool bAllCorners = true;
		for (int32 K = 0; K < 3 && bAllCorners; ++K)
		{
			bAllCorners = DecalRutCoincidence(Data, DecalPolys[Slot], DecalPolys[Other], T[K], CoincidenceRule).Get(0.0f) >= FDecalRutCoincidenceRule::CoincidentFloor;
		}
		if (bAllCorners)
		{
			return true;
		}
	}
	return false;
}

void FDecalCutRun::PlaceByPriority()
{
	// ---- Place the lanes ----------------------------------------------------------------------------------
	//
	// Best first, each taking whatever room is left, every piece of it however short. Everything not placed is
	// a dropped claim.
	TMap<int32, int32> Drawn;
	Drawn.Reserve(DecalTIDs.Num());
	for (const int32 TID : DecalTIDs)
	{
		Drawn.Add(TID, 0);
	}

	// The order is recomputed every step, and the second key does the work. Priority stays first: it is the
	// author saying which movement matters, and an estimate must not overrule a statement. The second key is
	// blocked area -- how many of the lane's own triangles are already full, lowest first -- so lanes that still
	// fit whole are placed while they still fit, and the ones certain to be cut go last, taking only room nobody
	// else wanted. Greedy, not optimal; the slot stays the last key so two builds of one road agree. [D1]
	TSet<int32> Placed;
	while (Placed.Num() < Order.Num())
	{
		int32 Slot = INDEX_NONE;
		double BestPriority = -TNumericLimits<double>::Max();
		int32 BestBlocked = TNumericLimits<int32>::Max();
		for (const int32 Candidate : Order)
		{
			if (Placed.Contains(Candidate))
			{
				continue;
			}
			const TArray<int32>* Tris = SlotToTris.Find(Candidate);
			int32 Blocked = 0;
			if (Tris)
			{
				for (const int32 TID : *Tris)
				{
					if (Drawn[TID] >= Cap)
					{
						++Blocked;
					}
				}
			}
			const double Priority = DecalPolys[Candidate]->GetTrafficPriority();
			// Order is already priority-then-slot, so a strict improvement on the pair below is enough; equal
			// pairs keep the earlier candidate and therefore the lower slot.
			if (Slot == INDEX_NONE || Priority > BestPriority || (Priority == BestPriority && Blocked < BestBlocked))
			{
				Slot = Candidate;
				BestPriority = Priority;
				BestBlocked = Blocked;
			}
		}
		Placed.Add(Slot);

		const TArray<int32>* Mine = SlotToTris.Find(Slot);
		if (!Mine)
		{
			continue;
		}

		TArray<int32> Available;
		Available.Reserve(Mine->Num());
		for (const int32 TID : *Mine)
		{
			if (Drawn[TID] < Cap)
			{
				Available.Add(TID);
			}
		}
		if (Available.IsEmpty())
		{
			continue;
		}

		// Every piece is kept, however short: a piece inside its own fade reads as a rut trailing off, which is
		// better than bare asphalt with a hard border. [D1]
		for (const int32 TID : Available)
		{
			Kept.Add(FDecalClaimKey(TID, Slot));
			++Drawn[TID];
		}
	}
}

void FDecalCutRun::KeepTailsAtJoints()
{
	// ---- Tails: no lane's rut is severed from a joint it leaves ------------------------------------------
	//
	// A lane whose rut no longer leaves one of its rings -- a lost triangle within the ring's span of it spans
	// the lane's centre line; the slivers a loser keeps past the winner's edge are margins, not its rut -- gets
	// the lost ground connected to that ring back, as far as the tail's length along the lane. The cap is
	// exceeded in the tail and nowhere else, and the plan says by how much. Pinned by
	// MetaRoad.Decal.TailsAtJoints. [D5]
	if (TailLengthCm.IsSet())
	{
		// Every lane's rings, with the direction its rut leaves the joint in -- along the spline at a begin
		// ring, against it at an end ring -- and where the ring sits, so that "does a rut already leave this
		// joint my way" is a question about directions and places, not about texels.
		struct FRing
		{
			int32 Slot = INDEX_NONE;
			bool bBegin = true;
			TSet<int32> Verts;
			FVector Centre = FVector::ZeroVector;
			double Span = 0.0;
			FVector Dir = FVector::ZeroVector;
		};
		TArray<FRing> Rings;
		for (int32 Slot = 0; Slot < DecalPolys.Num(); ++Slot)
		{
			const FProceduralPolygon* Poly = DecalPolys[Slot];
			if (!Poly || Poly->GetType() != ERoadPolygonType::RoadLane || !SlotToTris.Contains(Slot))
			{
				continue;
			}
			const auto* Lane = static_cast<const FProceduralPolygon_RoadLane*>(Poly);
			for (const bool bBegin : { true, false })
			{
				const TArray<int32>& Ring = LaneGeom::CapRing(*Lane, bBegin);
				if (Ring.Num() < 2)
				{
					continue;
				}
				FRing R;
				R.Slot = Slot;
				R.bBegin = bBegin;
				R.Verts = TSet<int32>(Ring);
				FBox Bounds(ForceInit);
				for (const int32 VID : Ring)
				{
					R.Centre += Data.Vertices3d[VID].Vertex;
					Bounds += Data.Vertices3d[VID].Vertex;
				}
				R.Centre /= static_cast<double>(Ring.Num());
				R.Span = Bounds.GetSize().Length();
				R.Dir = LaneGeom::LaneDirectionAtS(*Lane, bBegin ? Lane->GetStartOffset() : Lane->GetEndOffset());
				if (!bBegin)
				{
					R.Dir = -R.Dir;
				}
				Rings.Add(MoveTemp(R));
			}
		}

		// The rut leaves a ring when nothing interrupts the lane's centre line within the ring's span of it: no
		// lost triangle that close spans the centre line. The kept triangles are not asked: every loser at a fan
		// keeps a wedge hugging its whole ring while its rut dives under the winner just beyond it. [D19]
		auto RutLeavesRing = [&](const FRing& R) -> bool
		{
			const FProceduralPolygon* Poly = DecalPolys[R.Slot];
			const auto* Lane = static_cast<const FProceduralPolygon_RoadLane*>(Poly);
			const double RingS = R.bBegin ? Lane->GetStartOffset() : Lane->GetEndOffset();
			for (const int32 TID : SlotToTris[R.Slot])
			{
				if (Kept.Contains(FDecalClaimKey(TID, R.Slot)))
				{
					continue;
				}
				const FIndex3i& T = Data.Triangles[TID];
				double MinAlpha = 1.0, MaxAlpha = 0.0, SumS = 0.0;
				int32 Count = 0;
				for (int32 K = 0; K < 3; ++K)
				{
					if (const FRoadVertexInfo* Info = Data.Vertices3d[T[K]].Infos.Find(Poly))
					{
						MinAlpha = FMath::Min(MinAlpha, Info->Alpha0);
						MaxAlpha = FMath::Max(MaxAlpha, Info->Alpha0);
						SumS += Lane->ResolveFrameSOffset(Info->Pos.SOffset);
						++Count;
					}
				}
				if (Count == 0 || MinAlpha > 0.5 || MaxAlpha < 0.5)
				{
					continue; // a margin, not the rut
				}
				const double Along = R.bBegin ? (SumS / Count - RingS) : (RingS - SumS / Count);
				if (Along >= -1.0 && Along <= R.Span)
				{
					return false;
				}
			}
			return true;
		};
		const double CosSameDirection = FMath::Cos(FMath::DegreesToRadians(CoincidenceRule.CrossingAngleDeg));

		for (const FRing& R : Rings)
		{
			const FProceduralPolygon* Poly = DecalPolys[R.Slot];
			const auto* Lane = static_cast<const FProceduralPolygon_RoadLane*>(Poly);
			const TArray<int32>& Mine = SlotToTris[R.Slot];

			TArray<int32> LostAtRing;
			for (const int32 TID : Mine)
			{
				if (Kept.Contains(FDecalClaimKey(TID, R.Slot)))
				{
					continue;
				}
				const FIndex3i& T = Data.Triangles[TID];
				if (R.Verts.Contains(T.A) || R.Verts.Contains(T.B) || R.Verts.Contains(T.C))
				{
					LostAtRing.Add(TID);
				}
			}
			if (LostAtRing.IsEmpty() || RutLeavesRing(R))
			{
				continue; // nothing was taken from it here, or the rut leaves the joint already
			}

			// One tail per joint and direction, not one per lane: if a rut already leaves this joint the way this
			// lane goes, this lane would only stack a copy, and it draws its own rut later where it has ground of
			// its own. Tails granted earlier in this pass count, so a direction nobody covers gets exactly one.
			//
			// By direction first: another lane whose rut leaves this same joint -- the joint the end rule knows, rings
			// sharing an edge, a vertex across splines, or sitting in the same place (FDecalEndKinship) -- within the
			// crossing angle of this lane's direction. A fan's sisters are one rut at the joint by direction; by
			// coincidence their ruts part within metres, which is true and beside the point. Pinned by
			// MetaRoad.Decal.TailsAtJoints. [D19] [D26]
			bool bRepresented = false;
			for (const FRing& Other : Rings)
			{
				if (Other.Slot == R.Slot
					|| FVector::DotProduct(R.Dir, Other.Dir) < CosSameDirection
					|| !Kinship.AtSameJoint(R.Slot, R.bBegin, Other.Slot, Other.bBegin))
				{
					continue;
				}
				if (RutLeavesRing(Other))
				{
					bRepresented = true;
					break;
				}
			}
			// By coincidence second: every triangle lost at the ring lies under a kept survivor drawing the same
			// rut there -- a lane starting inside another that keeps going, at no joint of the other's.
			if (!bRepresented)
			{
				bool bAllCovered = true;
				for (const int32 TID : LostAtRing)
				{
					bool bCovered = false;
					if (const TArray<int32, TInlineAllocator<4>>* Cover = TriCoverList.Find(TID))
					{
						const FIndex3i& T = Data.Triangles[TID];
						for (const int32 Other : *Cover)
						{
							if (Other == R.Slot || !DecalPolys.IsValidIndex(Other) || !Kept.Contains(FDecalClaimKey(TID, Other)))
							{
								continue;
							}
							float Least = 1.0f;
							for (int32 K = 0; K < 3; ++K)
							{
								if (R.Verts.Contains(T[K]))
								{
									Least = FMath::Min(Least, DecalRutCoincidence(Data, Poly, DecalPolys[Other], T[K], CoincidenceRule).Get(0.0f));
								}
							}
							if (Least >= FDecalRutCoincidenceRule::CoincidentFloor)
							{
								bCovered = true;
								break;
							}
						}
					}
					if (!bCovered)
					{
						bAllCovered = false;
						break;
					}
				}
				bRepresented = bAllCovered;
			}
			if (bRepresented)
			{
				continue;
			}

			// THE TAIL: the lost ground connected to the ring, as far as the tail's length along the lane. Whole,
			// not trimmed to where the lane first has ground of its own: a tail that stops short of its region
			// leaves a seam inside the lane, and the fade from that seam dims the lane's own ground beside it.
			// The lane's own S of a triangle is the mean of its corners' resolved S.
			auto TriangleS = [&](int32 TID) -> double
			{
				const FIndex3i& T = Data.Triangles[TID];
				double Sum = 0.0;
				int32 Count = 0;
				for (int32 K = 0; K < 3; ++K)
				{
					if (const FRoadVertexInfo* Info = Data.Vertices3d[T[K]].Infos.Find(Poly))
					{
						Sum += Lane->ResolveFrameSOffset(Info->Pos.SOffset);
						++Count;
					}
				}
				return Count > 0 ? Sum / Count : 0.0;
			};
			const double RingS = R.bBegin ? Lane->GetStartOffset() : Lane->GetEndOffset();
			auto AlongFromRing = [&](int32 TID) -> double
			{
				return R.bBegin ? (TriangleS(TID) - RingS) : (RingS - TriangleS(TID));
			};

			// The lost ground connected to the ring: every lost region a ring triangle belongs to, as one.
			TSet<int32> Lost;
			for (const int32 TID : Mine)
			{
				if (!Kept.Contains(FDecalClaimKey(TID, R.Slot)))
				{
					Lost.Add(TID);
				}
			}
			TArray<TArray<int32>> Connected;
			LaneGeom::ConnectedRegions(Adjacency, LostAtRing, [&Lost](int32 TID) { return Lost.Contains(TID); }, Connected);

			TArray<int32> Tail;
			TArray<int32> Remainder;
			for (const TArray<int32>& Region : Connected)
			{
				for (const int32 TID : Region)
				{
					if (AlongFromRing(TID) > TailLengthCm.GetValue())
					{
						Remainder.Add(TID);
						continue;
					}
					if (KeptCount(TID) >= Cap + 1)
					{
						++Plan.Report.HeldAtCeiling;
						continue;
					}
					Tail.Add(TID);
				}
			}
			if (Tail.IsEmpty())
			{
				continue;
			}
			for (const int32 TID : Tail)
			{
				Kept.Add(FDecalClaimKey(TID, R.Slot));
			}
			for (const int32 TID : Remainder)
			{
				NoRestore.Add(FDecalClaimKey(TID, R.Slot));
			}
			++Plan.Report.TailRegions;
			Plan.Report.TailClaims += Tail.Num();
			Plan.Report.TailSites.Add(MakeSite(Data, R.Slot, Tail));
		}
	}
}

void FDecalCutRun::CutToWholeWidth()
{
	// ---- Whole width only: a lane is drawn where it has (nearly) all of its width, and nowhere else ---------
	//
	// Beside a sister a lane keeps a strip of its width: a needle or a ghost at any colour, a step in brightness
	// next to the sister drawn whole. So a strip is not drawn where the lane lacks more than half a track of its
	// width, measured as coverage of the lane's cross-section by its kept triangles in the lane's own plane
	// (station, Alpha0) so that the verdict does not depend on the mesh; the lane resumes where it has its width
	// back, across a seam that fades like any rut ending. The ground given up stays bare (the sisters' ruts are
	// the direction's rut) and is not a short cut to give back. Pinned by MetaRoad.Decal.CapOneSeams. [D6]
	if (bWholeWidthOnly)
	{
		const double Tolerance = 0.5 * FMath::Max(0.0, CoincidenceRule.TrackWidthCm);
		for (int32 Slot = 0; Slot < DecalPolys.Num(); ++Slot)
		{
			const FProceduralPolygon* Poly = DecalPolys[Slot];
			const TArray<int32>* Mine = SlotToTris.Find(Slot);
			if (!Poly || Poly->GetType() != ERoadPolygonType::RoadLane || !Mine)
			{
				continue;
			}
			const auto* Lane = static_cast<const FProceduralPolygon_RoadLane*>(Poly);

			// The lane's kept triangles in the lane's own plane -- station along it, Alpha0 across it -- where
			// "how much of its width does the lane have at this station" is coverage of the cross-section, the
			// same whatever the mesh. [D6]
			struct FLaneTriangle
			{
				int32 TID = INDEX_NONE;
				double S[3] = { 0.0, 0.0, 0.0 };
				double A[3] = { 0.0, 0.0, 0.0 };
				double MinS = 0.0;
				double MaxS = 0.0;
				double Width = 0.0;
			};
			TArray<FLaneTriangle> KeptTris;
			for (const int32 TID : *Mine)
			{
				if (!Kept.Contains(FDecalClaimKey(TID, Slot)))
				{
					continue;
				}
				const FIndex3i& T = Data.Triangles[TID];
				FLaneTriangle Tri;
				Tri.TID = TID;
				bool bWhole = true;
				for (int32 K = 0; K < 3; ++K)
				{
					const FRoadVertexInfo* Info = Data.Vertices3d[T[K]].Infos.Find(Poly);
					if (!Info)
					{
						bWhole = false;
						break;
					}
					Tri.S[K] = Lane->ResolveFrameSOffset(Info->Pos.SOffset);
					Tri.A[K] = Info->Alpha0;
					Tri.Width = FMath::Max(Tri.Width, Lane->GetLaneWidthAt(Info->Pos.SOffset));
				}
				if (!bWhole)
				{
					continue;
				}
				Tri.MinS = FMath::Min3(Tri.S[0], Tri.S[1], Tri.S[2]);
				Tri.MaxS = FMath::Max3(Tri.S[0], Tri.S[1], Tri.S[2]);
				KeptTris.Add(Tri);
			}
			if (KeptTris.IsEmpty())
			{
				continue;
			}
			auto Covers = [](const FLaneTriangle& Tri, double S, double A) -> bool
			{
				// Same-side test in the lane's plane, with a little slack so a sample on an edge counts.
				auto Side = [&](int32 I, int32 J) { return (Tri.S[J] - Tri.S[I]) * (A - Tri.A[I]) - (Tri.A[J] - Tri.A[I]) * (S - Tri.S[I]); };
				const double D0 = Side(0, 1), D1 = Side(1, 2), D2 = Side(2, 0);
				constexpr double Slack = 1e-6;
				const bool bNeg = D0 < -Slack || D1 < -Slack || D2 < -Slack;
				const bool bPos = D0 > Slack || D1 > Slack || D2 > Slack;
				return !(bNeg && bPos);
			};

			constexpr int32 Samples = 16;
			TArray<int32> Gone;
			for (const FLaneTriangle& Tri : KeptTris)
			{
				const double S = (Tri.S[0] + Tri.S[1] + Tri.S[2]) / 3.0;
				int32 Covered = 0;
				for (int32 I = 0; I < Samples; ++I)
				{
					const double A = (I + 0.5) / Samples;
					for (const FLaneTriangle& Other : KeptTris)
					{
						if (Other.MinS <= S && S <= Other.MaxS && Covers(Other, S, A))
						{
							++Covered;
							break;
						}
					}
				}
				const double MissingCm = Tri.Width * (1.0 - static_cast<double>(Covered) / Samples);
				if (MissingCm <= Tolerance)
				{
					continue;
				}
				Gone.Add(Tri.TID);
			}
			if (Gone.IsEmpty())
			{
				continue;
			}
			for (const int32 TID : Gone)
			{
				Kept.Remove(FDecalClaimKey(TID, Slot));
				NoRestore.Add(FDecalClaimKey(TID, Slot));
			}
			++Plan.Report.WholeWidthLanes;
			Plan.Report.WholeWidthClaims += Gone.Num();
			Plan.Report.WholeWidthSites.Add(MakeSite(Data, Slot, Gone));
		}
	}
}

void FDecalCutRun::RestoreShortCuts()
{
	// ---- Give back the cuts too short to be worth a hole ---------------------------------------------------
	//
	// A cut always removes a rut; the length decides what it buys, and below the given length a hole in a rut
	// is not worth the few claims it saves, so the region is drawn after all and the cap is exceeded there by
	// exactly the count the plan reports. Before the commit and the seams, so that a restored region is simply
	// never a cut: no seam, no fade, no site in the list, and the survivors' shares re-normalise over a cover
	// that still includes it. Pinned by MetaRoad.Decal.ShortCutsRestored. [D3]
	if (RestoreShorterThanCm.IsSet())
	{
		TMap<int32, TArray<int32>> LostBySlot;
		for (const int32 TID : DecalTIDs)
		{
			for (const int32 Slot : TriCoverList[TID])
			{
				if (!Kept.Contains(FDecalClaimKey(TID, Slot)))
				{
					LostBySlot.FindOrAdd(Slot).Add(TID);
				}
			}
		}
		for (TPair<int32, TArray<int32>>& It : LostBySlot)
		{
			It.Value.Sort();
			TArray<TPair<TArray<int32>, double>> Regions;
			SplitIntoRuns(Data, Adjacency, It.Value, Regions);
			for (const TPair<TArray<int32>, double>& Region : Regions)
			{
				if (Region.Value >= RestoreShorterThanCm.GetValue())
				{
					continue;
				}
				if (Region.Key.ContainsByPredicate([&](int32 TID) { return NoRestore.Contains(FDecalClaimKey(TID, It.Key)); }))
				{
					continue; // sealed: the remainder past a tail, or a strip the whole-width rule cut away
				}
				// A hidden hole is no hole: where kept survivors draw this lane's rut over most of the region
				// (coincident at all three corners, UnderCoincidentSurvivor) the cut cannot be seen, and giving it
				// back would only stack a copy. [D3]
				int32 Hidden = 0;
				for (const int32 TID : Region.Key)
				{
					Hidden += UnderCoincidentSurvivor(TID, It.Key) ? 1 : 0;
				}
				if (2 * Hidden > Region.Key.Num())
				{
					++Plan.Report.RestoreSkippedHidden;
					continue;
				}
				// ...and never above cap + 1.
				TArray<int32> Back;
				for (const int32 TID : Region.Key)
				{
					if (KeptCount(TID) >= Cap + 1)
					{
						++Plan.Report.HeldAtCeiling;
						continue;
					}
					Back.Add(TID);
				}
				if (Back.IsEmpty())
				{
					continue;
				}
				for (const int32 TID : Back)
				{
					Kept.Add(FDecalClaimKey(TID, It.Key));
				}
				++Plan.Report.RestoredRegions;
				Plan.Report.RestoredClaims += Back.Num();
				Plan.Report.RestoredSites.Add(MakeSite(Data, It.Key, Back));
			}
		}
	}
}

void FDecalCutRun::ReportCutSites()
{
	// ---- Where the cuts landed -----------------------------------------------------------------------------
	//
	// Grouped into connected regions of dropped ground, per lane, so one lane losing one area reports one site
	// rather than one per triangle. A user comparing "the places I see it" against this list settles in one
	// glance what no count of claims can: whether the seams the build made are the seams they are looking at.
	{
		TMap<int32, TArray<int32>> DroppedBySlot;
		for (const FDecalClaimKey& Claim : Table.Dropped)
		{
			DroppedBySlot.FindOrAdd(Claim.Slot).Add(Claim.TID);
		}
		for (TPair<int32, TArray<int32>>& It : DroppedBySlot)
		{
			It.Value.Sort();
			TArray<TPair<TArray<int32>, double>> Regions;
			SplitIntoRuns(Data, Adjacency, It.Value, Regions);
			for (const TPair<TArray<int32>, double>& Region : Regions)
			{
				if (!Region.Key.IsEmpty())
				{
					Plan.Report.CutSites.Add(MakeSite(Data, It.Key, Region.Key));
				}
			}
		}
		Plan.Report.CutSites.Sort([](const FDecalCutReport::FCutSite& A, const FDecalCutReport::FCutSite& B)
		{
			return A.SizeCm > B.SizeCm; // biggest first: the one most likely to be the one being looked at
		});
	}
}

void FDecalCutRun::FadeSeamsAndCountRuns()
{
	// ---- What shipped, and the cut edges ------------------------------------------------------------------
	Plan.Report.TotalLanes = SlotToTris.Num();
	Plan.Report.IntactLanes = Plan.Report.TotalLanes; // every lane, until the walk below finds one cut
	if (!Table.Dropped.IsEmpty())
	{
		double Shortest = TNumericLimits<double>::Max();
		for (const TPair<int32, TArray<int32>>& It : SlotToTris)
		{
			TArray<int32> Emitted;
			TArray<int32> Dropped;
			for (const int32 TID : It.Value)
			{
				(Table.Dropped.Contains(FDecalClaimKey(TID, It.Key)) ? Dropped : Emitted).Add(TID);
			}
			if (Dropped.IsEmpty())
			{
				continue;
			}
			++Plan.Report.CutLanes;
			--Plan.Report.IntactLanes;
			if (!Emitted.IsEmpty())
			{
				TArray<TPair<TArray<int32>, double>> Runs;
				SplitIntoRuns(Data, Adjacency, Emitted, Runs);
				Plan.Report.SurvivingRuns += Runs.Num();
				for (const TPair<TArray<int32>, double>& Run : Runs)
				{
					Shortest = FMath::Min(Shortest, Run.Value);
				}
			}
			AccumulateSeamFade(Data, It.Key, DecalPolys, Table.Kept, Adjacency, CoincidenceRule,
				Emitted, Dropped, FadeRadiusCm, Plan, WithheldSeamEdges.FindOrAdd(It.Key));
		}
		Plan.Report.ShortestRunCm = (Shortest == TNumericLimits<double>::Max()) ? 0.0 : Shortest;
	}
}

void FDecalCutRun::CheckHardEdges()
{
	// ---- Did every border actually get faded? -------------------------------------------------------------
	//
	// The question a screenshot cannot answer: "the edges are not all soft" could mean the fade has a hole in
	// it, or that these borders were never the cut's business. So each drawn triangle is asked about the
	// neighbours this same lane does not draw, and the shared edge counts as hard when neither of its two
	// vertices was dimmed.
	{
		constexpr float FadedEnough = 0.5f;
		for (const FDecalClaimKey& Claim : Kept)
		{
			const int32 TID = Claim.TID;
			const int32 Slot = Claim.Slot;
			const TArray<int32, TInlineAllocator<3>>* Near = Adjacency.Find(TID);
			if (!Near)
			{
				continue;
			}
			const FIndex3i& T = Data.Triangles[TID];
			for (const int32 NB : *Near)
			{
				if (Kept.Contains(FDecalClaimKey(NB, Slot)))
				{
					continue; // the lane continues across this edge
				}

				// The two vertices this triangle shares with that neighbour.
				const FIndex3i& N = Data.Triangles[NB];
				bool bAnyFaded = false;
				int32 Shared = 0;
				int32 SharedVerts[3] = { INDEX_NONE, INDEX_NONE, INDEX_NONE };
				for (int32 K = 0; K < 3; ++K)
				{
					if (N.A != T[K] && N.B != T[K] && N.C != T[K])
					{
						continue;
					}
					SharedVerts[Shared++] = T[K];
					const float* Fade = Plan.SeamFade.Find(FDecalLaneVertexKey(Slot, T[K]));
					bAnyFaded |= (Fade && *Fade >= FadedEnough);
				}
				if (Shared < 2 || bAnyFaded)
				{
					continue;
				}
				// A seam the rule chose not to fade -- along the lane, or handed over to a survivor that continues
				// the rut -- is hard by design, and counted apart so the number below stays a verdict on the fade.
				if (const TSet<uint64>* Withheld = WithheldSeamEdges.Find(Slot);
					Withheld && Withheld->Contains(RegionUtils::MakeEdgeKey(SharedVerts[0], SharedVerts[1])))
				{
					++Plan.Report.HardEdgesWithheld;
					continue;
				}

				// Did this lane ever want the neighbour? That is what separates a hole in the fade from ground
				// the cut never had an opinion about.
				const TArray<int32>* MineAll = SlotToTris.Find(Slot);
				if (MineAll && MineAll->Contains(NB))
				{
					++Plan.Report.HardEdgesAtCut;
				}
				else
				{
					++Plan.Report.HardEdgesAtOwnBorder;
				}
			}
		}
	}
}

} // namespace

FDecalCutPlan PlanDecalCut(
	const FRoadTriangulationData& Data,
	FDecalClaimTable& Table,
	int32 Cap,
	double FadeRadiusCm,
	const FDecalEndKinship& Kinship,
	TOptional<double> RestoreShorterThanCm,
	const FDecalRutCoincidenceRule& CoincidenceRule,
	TOptional<double> TailLengthCm,
	bool bWholeWidthOnly)
{
	FDecalCutRun Run(Data, Table, FMath::Max(1, Cap), FadeRadiusCm, Kinship, RestoreShorterThanCm, CoincidenceRule, TailLengthCm, bWholeWidthOnly);
	if (Run.HasClaims())
	{
		// THE ORDER is a rule: placement takes the room at the cap; tails add claims over it; the whole-width rule
		// cuts strips away, tail or not; short cuts are given back; the cap + 1 ceiling applies to every addition.
		// The table commits once, and everything after it only measures.
		Run.PlaceByPriority();
		Run.KeepTailsAtJoints();
		Run.CutToWholeWidth();
		Run.RestoreShortCuts();
		Run.Commit();
		Run.ReportCutSites();
		Run.FadeSeamsAndCountRuns();
		Run.CheckHardEdges();
	}

	// What the table now holds, measured once for the log and the tests: the same histogram as before the cut,
	// over the survivors, and how many triangles broke the cap + 1 ceiling -- see FDecalCutReport::HeldAtCeiling.
	FDecalCutReport& Report = Run.Plan.Report;
	Report.DroppedClaims = Table.Dropped.Num();
	Report.SeamFadedVertices = Run.Plan.SeamFade.Num();
	Report.AfterCut = MeasureDecalOverlap(Table.KeptCount);
	Report.TrianglesAboveCeiling = Report.AfterCut.TrianglesOverCap(Run.Cap + 1);
	return MoveTemp(Run.Plan);
}

} // namespace MetaRoad
