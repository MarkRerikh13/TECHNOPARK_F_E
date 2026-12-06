/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "Attributes/RoadLaneAttributeSidewalkHeight.h"
#include "Components/RoadSplineComponent.h"

bool FRoadLaneAttributeSidewalkHeightValue::Interpolate(const UScriptStruct* ValueType, const FRoadLaneAttributeValue* InOther, float AttrAlpha, FRoadLaneAttributeValue* InOut) const
{
	if (ValueType != FRoadLaneAttributeSidewalkHeightValue::StaticStruct())
	{
		return false;
	}

	check(InOther && InOut);

	const FRoadLaneAttributeSidewalkHeightValue& Other = *static_cast<const FRoadLaneAttributeSidewalkHeightValue*>(InOther);
	FRoadLaneAttributeSidewalkHeightValue& Out = *static_cast<FRoadLaneAttributeSidewalkHeightValue*>(InOut);

	Out.Height = FMath::CubicInterp<double>(Height, 0.f, Other.Height, 0.f, AttrAlpha);

	return true;
}


#if WITH_EDITOR
bool URoadLaneAttributeSidewalkHeightDescriptor::CanBeAddedTo(const URoadSplineComponent* Spline, int SectionIndex, int LaneIndex) const
{
	// The centre line carries no lane zone of its own, so it only qualifies as the boundary of a SIDEWALK RING
	// (closed spline + sidewalk LoopedRoadZone) — there the key drives FProceduralPolygon_RoadLoop's lift.
	// Must be resolved BEFORE GetLaneByIndex below, which check()s against ZeroLaneIndex.
	if (LaneIndex == MetaRoad::ZeroLaneIndex)
	{
		return Super::CanBeAddedTo(Spline, SectionIndex, LaneIndex) && MetaRoad::IsSidewalkLoopHost(Spline);
	}
	if (!Super::CanBeAddedTo(Spline, SectionIndex, LaneIndex))
	{
		return false;
	}
	return Spline->GetRoadLayout().Sections[SectionIndex].GetLaneByIndex(LaneIndex).RoadZone.GetPtr<FRoadZoneSidewalk>() != nullptr;
}
#endif // WITH_EDITOR