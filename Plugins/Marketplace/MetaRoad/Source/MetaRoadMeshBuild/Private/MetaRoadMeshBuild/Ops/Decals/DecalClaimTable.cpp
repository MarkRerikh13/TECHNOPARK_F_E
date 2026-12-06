/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "DecalClaimTable.h"

#include "MetaRoadMeshBuild/ProceduralPolygon.h"
#include "MetaRoadMeshBuild/RoadSplineEditorComponent.h"
#include "MetaRoadMeshBuild/RoadTriangulationData.h"

namespace MetaRoad
{

int32 FDecalClaimTable::Slot(const FProceduralPolygon* Poly) const
{
	const int32* Found = SlotOf.Find(Poly);
	return Found ? *Found : INDEX_NONE;
}

bool FDecalClaimTable::IsClaimed(int32 TID, int32 InSlot) const
{
	const TArray<int32, TInlineAllocator<4>>* Slots = Cover.Find(TID);
	return Slots && Slots->Contains(InSlot);
}

void FDecalClaimTable::Commit(const TSet<FDecalClaimKey>& KeptClaims)
{
	Dropped.Reset();
	Kept = Cover;
	for (TPair<int32, TArray<int32, TInlineAllocator<4>>>& It : Kept)
	{
		TArray<int32, TInlineAllocator<4>>& Slots = It.Value;
		for (int32 Index = Slots.Num() - 1; Index >= 0; --Index)
		{
			if (!KeptClaims.Contains(FDecalClaimKey(It.Key, Slots[Index])))
			{
				Dropped.Add(FDecalClaimKey(It.Key, Slots[Index]));
				Slots.RemoveAt(Index);
			}
		}
		if (KeptCount.IsValidIndex(It.Key))
		{
			KeptCount[It.Key] = static_cast<uint8>(FMath::Min(Slots.Num(), static_cast<int32>(MAX_uint8)));
		}
	}
}

FString FDecalClaimTable::Describe(int32 InSlot) const
{
	if (!Polys.IsValidIndex(InSlot) || Polys[InSlot] == nullptr)
	{
		return TEXT("?");
	}
	if (Polys[InSlot]->GetType() == ERoadPolygonType::RoadLane)
	{
		const auto* Lane = static_cast<const FProceduralPolygon_RoadLane*>(Polys[InSlot]);
		return FString::Printf(TEXT("%s/L%d"), *Lane->GetRoadSpline().GetOriginSplineName(), Lane->GetLaneIndex());
	}
	return Polys[InSlot]->GetDescription().ToString();
}

FDecalClaimTable BuildDecalClaimTable(
	const FRoadTriangulationData& Data,
	TFunctionRef<bool(const FProceduralPolygon&)> WantsPolygon,
	TFunctionRef<bool(const FProceduralPolygon&, int32 TID)> WantsTriangle)
{
	FDecalClaimTable Table;
	Table.CoverCount.Init(0, Data.Triangles.Num());

	for (const TUniquePtr<FProceduralPolygon>& Poly : Data.Polygons)
	{
		if (!Poly || !WantsPolygon(*Poly))
		{
			continue;
		}
		const int32 Slot = Table.Polys.Num();
		Table.Polys.Add(Poly.Get());
		Table.SlotOf.Add(Poly.Get(), Slot);

		for (const int32 TID : Poly->TrianglesIDs)
		{
			if (!Table.CoverCount.IsValidIndex(TID) || !WantsTriangle(*Poly, TID))
			{
				continue;
			}
			// Saturating, because this counter is read as a measurement: a wrapped count would report the deepest
			// stack in the scope as zero, i.e. as no decal at all -- the one answer that sends a reader away
			// satisfied.
			Table.CoverCount[TID] = static_cast<uint8>(FMath::Min<int32>(Table.CoverCount[TID] + 1, MAX_uint8));
			Table.Cover.FindOrAdd(TID).Add(Slot);
		}
	}

	Table.Kept = Table.Cover;
	Table.KeptCount = Table.CoverCount;
	return Table;
}

} // namespace MetaRoad
