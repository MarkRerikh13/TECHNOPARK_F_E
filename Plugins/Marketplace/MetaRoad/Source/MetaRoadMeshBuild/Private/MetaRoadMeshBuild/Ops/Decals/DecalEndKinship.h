/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "Containers/ArrayView.h"
#include "DecalKeys.h"

namespace MetaRoad
{
	struct FRoadTriangulationData;
	struct FProceduralPolygon;

/**
 * END KINSHIP. At a decal's own end only its kin divide its strength, and kin is a joint, not a direction: a joint
 * is a set of lane ends whose cap rings abut (BuildDecalEndKinship says when), every end at it is kin of every
 * other, and the relation is symmetric -- chain, fan-out and merge are one rule. One lane parting into two thus
 * continues its strength across the split, while two adjacent lanes' offspring that merely run over each other
 * are not dimmed at their own ends: the ground reads brighter there until the ordinary rule takes over [D8].
 */
struct FDecalEndKinship
{
	/** Which of a decal's two ends a vertex is near, and how near. */
	struct FNearEnd
	{
		float Proximity = 1.0f; // 0 at the ring, 1 a radius inside
		bool bIsBegin = false;
	};

	/**
	 * (decal, vertex) -> the nearer of this decal's two ends. Which end matters, not only how far: a lane may have
	 * kin at both ends (parted from one lane, merged into another) and the two sets are unrelated. Proximity is a
	 * blend, not a mask -- at 0 only kin divide the strength, at 1 the ordinary rule is fully back -- or the end
	 * rule would only move the step to where the end zone stops. Absent beyond a radius from any end: read as 1.
	 */
	TMap<FDecalLaneVertexKey, FNearEnd> EndProximity;

	/** (slot, bIsBegin) -> the other lanes meeting it at that joint. Absent means the end abuts nothing, which
	 *  is the normal state of a road's outermost ends; never present and empty. */
	TMap<TPair<int32, bool>, TSet<int32>> Kin;

	/** (slot, bIsBegin) -> the joint this end belongs to: an index with no meaning but equality. Two ends with the
	 *  same joint abut, by shared vertices or by place (BuildDecalEndKinship says when); absent for an end that
	 *  abuts nothing. The tails ask it, so that "the same joint" is one rule for the share and the cut [D26]. */
	TMap<TPair<int32, bool>, int32> JointOf;

	bool AtSameJoint(int32 SlotA, bool bBeginA, int32 SlotB, bool bBeginB) const
	{
		const int32* A = JointOf.Find({ SlotA, bBeginA });
		const int32* B = JointOf.Find({ SlotB, bBeginB });
		return A && B && *A == *B;
	}
};

/**
 * Groups lane ends into joints and records every vertex's nearness to its own decal's ends. Two rings abut when
 * they share an edge (two vertices; one is enough across different splines, whose caps meet at a point) or when
 * their caps sit in the same place -- the offset, in both rings' frames, within a fraction of the narrower ring
 * across the road and within a longer leash along it. MetaRoad.Decal.EndKinship, MetaRoad.Decal.FanFromOneJoint.
 * @param RadiusCm how far from an end ring the end rule still has weight -- the end-kinship radius [D13].
 */
METAROADMESHBUILD_API FDecalEndKinship BuildDecalEndKinship(
	const FRoadTriangulationData& Data,
	TConstArrayView<const FProceduralPolygon*> DecalPolys,
	double RadiusCm);

} // namespace MetaRoad
