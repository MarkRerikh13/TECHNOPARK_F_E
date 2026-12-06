/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "DecalEndKinship.h"

#include "MetaRoadMeshBuild/Ops/RoadLaneGeometry.h"
#include "MetaRoadMeshBuild/ProceduralPolygon.h"
#include "MetaRoadMeshBuild/RoadTriangulationData.h"

namespace MetaRoad
{
namespace
{
	/** One end of one decal: which slot, which of its two rings, and the ring itself. */
	struct FEndRing
	{
		int32 Slot = INDEX_NONE;
		bool bIsBegin = false;
		int32 SplineIndex = INDEX_NONE;
		TArray<int32> Verts;

		FVector Centre = FVector::ZeroVector; // mean of the ring's vertices
		FVector Across = FVector::ZeroVector; // unit, first vertex to last: the ring runs across the road
		double Span = 0.0;                    // end to end, i.e. the lane's width at this cap
	};

	/**
	 * Does an offset between two cap centres read as "the same place" in this ring's frame? The ring runs across
	 * the road, so the offset's component along it is lateral separation (lanes side by side) and the component
	 * perpendicular to it is longitudinal (one end further down the road); each has its own allowance.
	 */
	bool SplitOffsetFits(const FVector& Offset, const FEndRing& Ring, double AcrossTol, double AlongTol)
	{
		if (Ring.Across.IsNearlyZero())
		{
			return false; // a degenerate cap has no frame to decide in
		}
		const double Across = FMath::Abs(Offset | Ring.Across);
		const double Along = (Offset - Ring.Across * (Offset | Ring.Across)).Length();
		return Across < AcrossTol && Along < AlongTol;
	}

	/** How many vertices two rings have in common; the joint test sets the threshold. */
	int32 CountShared(const TSet<int32>& A, const TArray<int32>& B)
	{
		int32 Count = 0;
		for (const int32 VID : B)
		{
			Count += A.Contains(VID) ? 1 : 0;
		}
		return Count;
	}
}

FDecalEndKinship BuildDecalEndKinship(
	const FRoadTriangulationData& Data,
	TConstArrayView<const FProceduralPolygon*> DecalPolys,
	double RadiusCm)
{
	FDecalEndKinship Out;

	// ---- Every decal's two end rings ----------------------------------------------------------------------
	//
	// Only lanes have them. A fill or a loop island has no direction to have an end in, so it never takes part
	// in this rule at all.
	TArray<FEndRing> Rings;
	for (int32 Slot = 0; Slot < DecalPolys.Num(); ++Slot)
	{
		if (DecalPolys[Slot] == nullptr || DecalPolys[Slot]->GetType() != ERoadPolygonType::RoadLane)
		{
			continue;
		}
		const auto* Lane = static_cast<const FProceduralPolygon_RoadLane*>(DecalPolys[Slot]);
		const int32 SplineIndex = Lane->GetSplineIndexOrNone();
		for (const bool bBegin : { true, false })
		{
			const TArray<int32>& Ring = LaneGeom::CapRing(*Lane, bBegin);
			if (Ring.Num() >= 2)
			{
				Rings.Add({ Slot, bBegin, SplineIndex, Ring });
			}
		}
	}

	// Where each ring sits and how wide it is -- the second way of recognising one joint, below.
	for (FEndRing& Ring : Rings)
	{
		FVector Sum = FVector::ZeroVector;
		int32 Count = 0;
		for (const int32 VID : Ring.Verts)
		{
			if (Data.Vertices3d.IsValidIndex(VID))
			{
				Sum += Data.Vertices3d[VID].Vertex;
				++Count;
			}
		}
		if (Count > 0)
		{
			Ring.Centre = Sum / static_cast<double>(Count);
		}
		const int32 First = Ring.Verts[0];
		const int32 Last = Ring.Verts.Last();
		if (Data.Vertices3d.IsValidIndex(First) && Data.Vertices3d.IsValidIndex(Last))
		{
			const FVector Edge = Data.Vertices3d[Last].Vertex - Data.Vertices3d[First].Vertex;
			Ring.Span = Edge.Length();
			Ring.Across = Edge.GetSafeNormal();
		}
	}
	if (Rings.IsEmpty())
	{
		return Out;
	}

	// ---- Joints -------------------------------------------------------------------------------------------
	//
	// A joint is a set of lane ends whose cap rings abut, and every end at one joint is kin of every other: no
	// parent, no direction, no ranking [D8]. Transitive on purpose: a wide lane whose cap abuts two narrow ones
	// joins all three, since they meet at one place and continue through one another. Lanes merely side by side
	// never join -- their caps are collinear segments touching at a single corner vertex, under the threshold.
	TArray<int32> Group;
	Group.SetNum(Rings.Num());
	for (int32 I = 0; I < Rings.Num(); ++I)
	{
		Group[I] = I;
	}
	TFunction<int32(int32)> FindRoot = [&Group, &FindRoot](int32 I) -> int32
	{
		while (Group[I] != I)
		{
			Group[I] = Group[Group[I]]; // path halving
			I = Group[I];
		}
		return I;
	};

	// Candidates come from the vertices themselves rather than from every pair of rings: a ring can only abut
	// one it shares a vertex with, and a joint has a handful of rings while a junction has hundreds.
	TMap<int32, TArray<int32, TInlineAllocator<4>>> RingsAtVertex;
	TArray<TSet<int32>> RingSets; // built once: the pair test below sits in a nested loop
	RingSets.Reserve(Rings.Num());
	for (int32 I = 0; I < Rings.Num(); ++I)
	{
		RingSets.Emplace(Rings[I].Verts);
		for (const int32 VID : Rings[I].Verts)
		{
			RingsAtVertex.FindOrAdd(VID).AddUnique(I);
		}
	}
	for (const TPair<int32, TArray<int32, TInlineAllocator<4>>>& At : RingsAtVertex)
	{
		for (int32 A = 0; A < At.Value.Num(); ++A)
		{
			for (int32 B = A + 1; B < At.Value.Num(); ++B)
			{
				const int32 I = At.Value[A];
				const int32 J = At.Value[B];
				const int32 RootI = FindRoot(I);
				const int32 RootJ = FindRoot(J);
				if (RootI == RootJ)
				{
					continue; // already one joint; the shared-count test would only re-confirm it
				}
				// THE THRESHOLD. Within one spline two shared vertices, an edge: lanes side by side meet at the
				// single corner where their boundaries touch and must not join there. Across different splines
				// one is enough: roads fanning out of a common point meet it at different angles, so their caps
				// share nothing but that point, and an end left with no kin does not merely decline to help, it
				// cancels the ordinary division (Share -> 1 at the ring). MetaRoad.Decal.FanFromOneJoint [D21].
				const int32 Needed = (Rings[I].SplineIndex != INDEX_NONE
					&& Rings[I].SplineIndex == Rings[J].SplineIndex) ? 2 : 1;
				if (CountShared(RingSets[I], Rings[J].Verts) >= Needed)
				{
					Group[RootI] = RootJ;
				}
			}
		}
	}

	// SAME PLACE. The second way into a joint, MetaRoad.Decal.FanFromOneJoint [D21]: shared vertices need rings
	// welded onto the same arrangement vertices, and ends staggered along S share none, so two caps also join
	// when their centres sit in one place. A plain distance cannot tell caps stacked but staggered along the road
	// from caps adjacent across it, so the offset is split in the ring's frame, a short leash across the road and
	// a long one along it, and both rings' frames must agree or caps meeting at a sharp angle read as stacked.
	for (int32 I = 0; I < Rings.Num(); ++I)
	{
		for (int32 J = I + 1; J < Rings.Num(); ++J)
		{
			if (Rings[I].Slot == Rings[J].Slot)
			{
				continue;
			}
			const int32 RootI = FindRoot(I);
			const int32 RootJ = FindRoot(J);
			if (RootI == RootJ)
			{
				continue;
			}
			const double AcrossTol = 0.4 * FMath::Min(Rings[I].Span, Rings[J].Span);
			const double AlongTol = 1.5 * FMath::Max(Rings[I].Span, Rings[J].Span);
			if (AcrossTol <= 0.0)
			{
				continue;
			}
			const FVector Offset = Rings[J].Centre - Rings[I].Centre;
			if (SplitOffsetFits(Offset, Rings[I], AcrossTol, AlongTol)
				&& SplitOffsetFits(Offset, Rings[J], AcrossTol, AlongTol))
			{
				Group[RootI] = RootJ;
			}
		}
	}

	// ---- Kin ----------------------------------------------------------------------------------------------
	//
	// Keyed by the end that produced it -- why the end matters is on FDecalEndKinship::EndProximity.
	TMap<int32, TArray<int32>> ByJoint; // root -> the ring indices at that joint
	for (int32 I = 0; I < Rings.Num(); ++I)
	{
		ByJoint.FindOrAdd(FindRoot(I)).Add(I);
	}
	for (const TPair<int32, TArray<int32>>& Joint : ByJoint)
	{
		if (Joint.Value.Num() < 2)
		{
			continue; // a lane end that abuts nothing -- the normal state of a road's outermost ends
		}
		for (const int32 I : Joint.Value)
		{
			Out.JointOf.Add({ Rings[I].Slot, Rings[I].bIsBegin }, Joint.Key);
			TSet<int32>& Set = Out.Kin.FindOrAdd({ Rings[I].Slot, Rings[I].bIsBegin });
			for (const int32 J : Joint.Value)
			{
				if (Rings[J].Slot != Rings[I].Slot)
				{
					Set.Add(Rings[J].Slot);
				}
			}
			if (Set.IsEmpty())
			{
				// Both rings of one lane meeting itself -- a loop closing on its own cap. Nothing to divide
				// with, and an empty set would read as "kin exists" at the lookup.
				Out.Kin.Remove({ Rings[I].Slot, Rings[I].bIsBegin });
			}
		}
	}

	// ---- How close each vertex is to its own decal's end --------------------------------------------------
	//
	// Distance to the ring as a line, exactly as the cut fade measures its seam, and for the same reason: this
	// pipeline makes slivers by the hundred, so anything walked along mesh edges comes out torn while distance
	// to a segment set is a continuous function of position and cannot be.
	if (RadiusCm > 0.0)
	{
		// Segments kept per (slot, end) rather than per slot, so the nearer end can be identified and not just
		// the nearer distance.
		TMap<TPair<int32, bool>, TArray<TPair<FVector, FVector>>> SegmentsByEnd;
		for (const FEndRing& Ring : Rings)
		{
			TArray<TPair<FVector, FVector>>& Segments = SegmentsByEnd.FindOrAdd({ Ring.Slot, Ring.bIsBegin });
			for (int32 K = 0; K + 1 < Ring.Verts.Num(); ++K)
			{
				if (Data.Vertices3d.IsValidIndex(Ring.Verts[K]) && Data.Vertices3d.IsValidIndex(Ring.Verts[K + 1]))
				{
					Segments.Add({ Data.Vertices3d[Ring.Verts[K]].Vertex, Data.Vertices3d[Ring.Verts[K + 1]].Vertex });
				}
			}
		}

		for (int32 Slot = 0; Slot < DecalPolys.Num(); ++Slot)
		{
			const TArray<TPair<FVector, FVector>>* BeginSegs = SegmentsByEnd.Find({ Slot, true });
			const TArray<TPair<FVector, FVector>>* EndSegs = SegmentsByEnd.Find({ Slot, false });
			if ((!BeginSegs && !EndSegs) || DecalPolys[Slot] == nullptr)
			{
				continue;
			}
			// Only this lane's own vertices: the rule is about a decal approaching its own end, and a vertex
			// belonging to somebody else's triangles is none of its business.
			TSet<int32> Mine;
			for (const int32 TID : DecalPolys[Slot]->TrianglesIDs)
			{
				if (Data.Triangles.IsValidIndex(TID))
				{
					const FIndex3i& T = Data.Triangles[TID];
					Mine.Add(T.A);
					Mine.Add(T.B);
					Mine.Add(T.C);
				}
			}

			for (const int32 VID : Mine)
			{
				if (!Data.Vertices3d.IsValidIndex(VID))
				{
					continue;
				}
				const FVector& P = Data.Vertices3d[VID].Vertex;
				auto NearestOf = [&P](const TArray<TPair<FVector, FVector>>* Segments) -> double
				{
					double Nearest = TNumericLimits<double>::Max();
					if (Segments)
					{
						for (const TPair<FVector, FVector>& Segment : *Segments)
						{
							Nearest = FMath::Min(Nearest, LaneGeom::DistanceToSegment(P, Segment.Key, Segment.Value));
						}
					}
					return Nearest;
				};

				const double ToBegin = NearestOf(BeginSegs);
				const double ToEnd = NearestOf(EndSegs);
				const bool bBeginIsNearer = ToBegin <= ToEnd;
				const double Nearest = bBeginIsNearer ? ToBegin : ToEnd;
				if (Nearest < RadiusCm)
				{
					// SmoothStep, so the end rule hands over to the ordinary one with no visible kink -- the
					// same curve every other ramp in this layer uses.
					Out.EndProximity.Add(FDecalLaneVertexKey(Slot, VID),
						{ static_cast<float>(FMath::SmoothStep(0.0, 1.0, Nearest / RadiusCm)), bBeginIsNearer });
				}
			}
		}
	}

	return Out;
}

} // namespace MetaRoad
