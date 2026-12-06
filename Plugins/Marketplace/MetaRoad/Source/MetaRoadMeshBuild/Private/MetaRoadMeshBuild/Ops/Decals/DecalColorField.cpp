/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "DecalColorField.h"

#include "DecalClaimTable.h"
#include "MetaRoadMeshBuild/Ops/RoadLaneGeometry.h"
#include "MetaRoadMeshBuild/ProceduralPolygon.h"
#include "MetaRoadMeshBuild/RoadTriangulationData.h"

namespace MetaRoad
{
namespace
{
	// The lane's width at this vertex, or a negative value when the polygon is not a lane. GetLaneWidthAt
	// resolves the ring-seam S itself -- hand it the raw SOffset, never one resolved twice.
	double LaneWidthAt(const FProceduralPolygon* Poly, const FRoadVertexInfo& Info)
	{
		if (Poly->GetType() != ERoadPolygonType::RoadLane)
		{
			return -1.0;
		}
		return static_cast<const FProceduralPolygon_RoadLane*>(Poly)->GetLaneWidthAt(Info.Pos.SOffset);
	}
}

FDecalColorField::FDecalColorField(
	const FRoadTriangulationData& InData,
	const FDecalClaimTable& InTable,
	const FDecalCutPlan& InPlan,
	const FDecalEndKinship& InKinship,
	const FDecalColorRules& Rules)
	: Data(InData)
	, Table(InTable)
	, CutPlan(InPlan)
	, Kinship(InKinship)
	, bDimOnOverlap(Rules.bDimOnOverlap)
	, bDimOnKinOverlap(Rules.bDimOnKinOverlap)
	, bDimOnStrangerOverlap(Rules.bDimOnStrangerOverlap)
	, bKinshipAtEnds(Rules.bKinshipAtEnds)
	, bDimAtCuts(Rules.bDimAtCuts)
	, bDimOnLaneWidth(Rules.bDimOnLaneWidth)
	, bAverageAcrossTriangles(Rules.bAverageAcrossTriangles)
	, BandMin(Rules.LaneWidthMin)
	, BandMax(FMath::Max(Rules.LaneWidthMax, Rules.LaneWidthMin))
	, BandFalloff(FMath::Max(1.0, Rules.LaneWidthFalloff))
	, CoincidenceRule(Rules.Coincidence)
{
}

void FDecalColorField::Build()
{
	// RING OWNERS. Whose cap ring passes through a vertex -- every lane's, kin or not: the split below is about a
	// decal that keeps going where another one ends, and that other need not be related to it at all.
	for (const TPair<const FProceduralPolygon*, int32>& It : Table.SlotOf)
	{
		if (It.Key->GetType() != ERoadPolygonType::RoadLane)
		{
			continue;
		}
		const auto* Lane = static_cast<const FProceduralPolygon_RoadLane*>(It.Key);
		for (const int32 VID : LaneGeom::CapRing(*Lane, true))  { RingOwnersAtVertex.FindOrAdd(VID).AddUnique(It.Value); }
		for (const int32 VID : LaneGeom::CapRing(*Lane, false)) { RingOwnersAtVertex.FindOrAdd(VID).AddUnique(It.Value); }
	}

	for (const TPair<const FProceduralPolygon*, int32>& It : Table.SlotOf)
	{
		for (const int32 TID : It.Key->TrianglesIDs)
		{
			if (!Table.IsKept(TID, It.Value))
			{
				continue;
			}
			const FIndex3i& T = Data.Triangles[TID];

			// BY AREA: a vertex's value is interpolated across every triangle it belongs to, so the
			// ground painted with a compromise value is proportional to area, and area is the weight that
			// minimises it; by count a sliver outvotes its size [D9][D22]. Floored so a degenerate triangle
			// never leaves a vertex with no weight at all. MetaRoad.Decal.AverageByArea.
			const double Weight = FMath::Max(1.0, LaneGeom::TriangleArea(Data, TID));
			for (int32 K = 0; K < 3; ++K)
			{
				const FDecalLaneVertexKey Key(It.Value, T[K]);
				const float Value = Weakest(It.Key, TID, T[K]);

				TPair<double, double>& Acc =
					(BeforeSomeonesEnd(It.Value, TID, T[K]) ? WeakestSumBeforeEnd : WeakestSum).FindOrAdd(Key);
				Acc.Key += Value * Weight;
				Acc.Value += Weight;


				// THE SPREAD. The diagnostic the sum cannot give: a decal can hold the partition perfectly and
				// still step from full strength to nothing between two neighbouring triangles, because the sum
				// constrains the total, not any one contributor. That step is the hard edge a viewer sees.
				TPair<float, float>& Range = WeakestRange.FindOrAdd(Key, { Value, Value });
				Range.Key = FMath::Min(Range.Key, Value);
				Range.Value = FMath::Max(Range.Value, Value);
			}
		}
	}
}

float FDecalColorField::Coincidence(const FProceduralPolygon* A, const FProceduralPolygon* B, int32 VID) const
{
	// Unset -- no lane frame to compare -- reads as 1 here: two decals with nothing to say about each other divide.
	return DecalRutCoincidence(Data, A, B, VID, CoincidenceRule).Get(1.0f);
}

/** A property of the pair, not of where you stand: whether two ruts continue one another stays true however far
 *  along the road you ask. The kinship ramp in Share asks the narrower question ("am I near an end, and is this
 *  decal kin at that end"), which is why that one acts only within a radius. */
bool FDecalColorField::AreConnected(int32 SlotA, int32 SlotB) const
{
	for (const bool bIsBegin : { true, false })
	{
		if (const TSet<int32>* Set = Kinship.Kin.Find({ SlotA, bIsBegin }))
		{
			if (Set->Contains(SlotB))
			{
				return true;
			}
		}
	}
	return false;
}

/** Read by Share as well: a rival that has faded out must not go on dividing anybody. */
float FDecalColorField::SeamFadeAt(const FProceduralPolygon* Poly, int32 VID) const
{
	if (!bDimAtCuts)
	{
		return 0.0f;
	}
	if (const int32* Slot = Table.SlotOf.Find(Poly))
	{
		if (const float* Found = CutPlan.SeamFade.Find(FDecalLaneVertexKey(*Slot, VID)))
		{
			return *Found;
		}
	}
	return 0.0f;
}

// Independent of the overlap: it removes the decal where the mapping is wrong, whether or not anything covers
// it twice.
float FDecalColorField::WidthMask(const FProceduralPolygon* Poly, int32 VID) const
{
	if (!bDimOnLaneWidth)
	{
		return 0.0f;
	}
	const FRoadVertexInfo* Info = Data.Vertices3d[VID].Infos.Find(Poly);
	if (!Info)
	{
		return 0.0f;
	}
	const double Width = LaneWidthAt(Poly, *Info);
	if (Width < 0.0)
	{
		return 0.0f; // not a lane: no lane-width mapping to be wrong about
	}
	const double Outside = (Width < BandMin) ? (BandMin - Width)
	                     : (Width > BandMax) ? (Width - BandMax)
	                     : 0.0;
	return static_cast<float>(FMath::Clamp(Outside / BandFalloff, 0.0, 1.0));
}

float FDecalColorField::Share(const FProceduralPolygon* Poly, int32 TID, int32 VID) const
{
	{
		// One decal's full strength unless something kept on this triangle shares it.
		float Share = 1.0f;

		const uint8 Cover = Table.KeptCount.IsValidIndex(TID) ? Table.KeptCount[TID] : 1;
		if (Cover > 1 && bDimOnOverlap)
		{
			// EQUAL SHARES, counted by coincidence rather than by head: one over the weighed count, so fully
			// coincident decals partition one decal's strength exactly, at every point of the triangle and not
			// only deep inside the overlap, while a rival whose rut lands elsewhere weighs less and neither
			// pays for the other (see FDecalRutCoincidenceRule). MetaRoad.Decal.OverlapBudget [D20].
			const int32* MySlot = Table.SlotOf.Find(Poly);
			const TArray<int32, TInlineAllocator<4>>* Here = MySlot ? Table.KeptAt(TID) : nullptr;

			// The end rule, resolved in the same pass so the two counts cannot disagree about who covers
			// what: at a decal's own end only its kin divide it -- see FDecalEndKinship.
			const FDecalEndKinship::FNearEnd* Near = nullptr;
			const TSet<int32>* MyKin = nullptr;
			if (MySlot && bKinshipAtEnds)
			{
				const FDecalLaneVertexKey Key(*MySlot, VID);
				Near = Kinship.EndProximity.Find(Key);
				if (Near)
				{
					// The kin of this end, not of the other -- see FDecalEndKinship::EndProximity.
					MyKin = Kinship.Kin.Find({ *MySlot, Near->bIsBegin });
				}
			}

			float CoverWeight = 1.0f; // myself
			float KinWeight = 1.0f;   // myself
			if (Here)
			{
				for (const int32 Slot : *Here)
				{
					if (Slot == *MySlot || !Table.Polys.IsValidIndex(Slot))
					{
						continue;
					}
					// Connected decals share one rut's worth between them; unrelated ones that merely run
					// over each other have no such claim. Two questions, two switches -- which of them is
					// responsible for a dark patch cannot be told apart by looking.
					if (AreConnected(*MySlot, Slot) ? !bDimOnKinOverlap : !bDimOnStrangerOverlap)
					{
						continue;
					}
					// A rival weighs its coincidence with this rut times what the cut still lets it draw: a
					// rival the seam is fading out halves nobody, so the survivors take up what the fade
					// lets go and the sum holds across the whole fade. MetaRoad.Decal.CutFadeRenormalises.
					const float W = Coincidence(Poly, Table.Polys[Slot], VID) * (1.0f - SeamFadeAt(Table.Polys[Slot], VID));
					CoverWeight += W;
					KinWeight += (MyKin && MyKin->Contains(Slot)) ? W : 0.0f;
				}
			}

			Share = 1.0f / FMath::Max(1.0f, CoverWeight);
			if (Near)
			{
				// Blended by distance from that end, so the special rule hands over to the ordinary one
				// across a radius rather than ending at a hard line of its own.
				Share = FMath::Lerp(1.0f / FMath::Max(1.0f, KinWeight), Share, Near->Proximity);
			}

		}

		return Share;
	}
}

/**
 * The strongest of the three reasons, max rather than product, so a degenerate lane inside an overlap fades away
 * instead of handing its strength to the other. The cut fade is one of the three or the budget draws a hard line
 * across the road; it lives on vertices, so its width is bounded below by one triangle, and a mesh with no
 * density setting keeps a crisp edge there -- graceful degradation, not a reason to require one [D4][D9].
 */
float FDecalColorField::Weakest(const FProceduralPolygon* Poly, int32 TID, int32 VID) const
{
	return FMath::Max3(1.0f - Share(Poly, TID, VID), WidthMask(Poly, VID), SeamFadeAt(Poly, VID));
}

/**
 * Where lane A ends inside lane X and X keeps going, X's triangles at A's cap vertex are of two kinds -- still
 * under A, where X is owed half, and past the cap, where X is owed all of it -- and one mean puts a band across
 * X's rut where A stops. So the two kinds are averaged apart, and the only line along which X's paint is
 * discontinuous is A's own cap, where A's texture ends anyway. A vertex on nobody's cap has one kind of
 * triangle and one mean. MetaRoad.Decal.SplitAverageAtEnds [D9].
 */
bool FDecalColorField::BeforeSomeonesEnd(int32 Slot, int32 TID, int32 VID) const
{
	const TArray<int32, TInlineAllocator<2>>* Owners = RingOwnersAtVertex.Find(VID);
	const TArray<int32, TInlineAllocator<4>>* Here = Owners ? Table.KeptAt(TID) : nullptr;
	if (!Owners || !Here)
	{
		return false;
	}
	for (const int32 Owner : *Owners)
	{
		if (Owner != Slot && Here->Contains(Owner))
		{
			return true;
		}
	}
	return false;
}

/**
 * The one resolver of a vertex's final weakening; the mesh writer and every probe ask it [D10]. A cut seam takes
 * the exact corner value (there the error draws a line); everything else takes the mean over the vertex's own
 * triangles, the two sides of another lane's end apart (BeforeSomeonesEnd) -- smoothness bought at the price of
 * the sum drifting where the cover changes.
 */
float FDecalColorField::Resolve(const FProceduralPolygon* Poly, int32 TID, int32 VID) const
{
	const int32* Slot = Table.SlotOf.Find(Poly);
	if (!Slot)
	{
		return 0.0f;
	}
	const FDecalLaneVertexKey Key(*Slot, VID);
	if (CutPlan.SeamFade.Contains(Key))
	{
		return Weakest(Poly, TID, VID);
	}
	if (!bAverageAcrossTriangles)
	{
		return Weakest(Poly, TID, VID); // the raw per-corner value, facets and all
	}
	// The near side of another lane's end has a mean of its own -- see BeforeSomeonesEnd.
	const TMap<FDecalLaneVertexKey, TPair<double, double>>& Sum = BeforeSomeonesEnd(*Slot, TID, VID) ? WeakestSumBeforeEnd : WeakestSum;
	if (const TPair<double, double>* Found = Sum.Find(Key))
	{
		return Found->Value > 0.0 ? static_cast<float>(Found->Key / Found->Value) : 0.0f;
	}
	return 0.0f;
}

} // namespace MetaRoad
