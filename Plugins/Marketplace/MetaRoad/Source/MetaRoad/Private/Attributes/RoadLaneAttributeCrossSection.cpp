/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "Attributes/RoadLaneAttributeCrossSection.h"

#define LOCTEXT_NAMESPACE "RoadLaneAttributeCrossSection"

bool FRoadLaneAttributeCrossSectionValue::Interpolate(const UScriptStruct* ValueType, const FRoadLaneAttributeValue* InOther, float Alpha, FRoadLaneAttributeValue* InOut) const
{
	if (ValueType != FRoadLaneAttributeCrossSectionValue::StaticStruct())
	{
		return false;
	}

	check(InOther && InOut);

	const FRoadLaneAttributeCrossSectionValue& Other = *static_cast<const FRoadLaneAttributeCrossSectionValue*>(InOther);
	FRoadLaneAttributeCrossSectionValue& Out = *static_cast<FRoadLaneAttributeCrossSectionValue*>(InOut);

	// Cubic like every other interpolating attribute (Landscape, SidewalkHeight), so a gutter that deepens
	// along the road eases in and out instead of ramping linearly.
	Out.Profile.Depth = FMath::CubicInterp<double>(Profile.Depth, 0.0, Other.Profile.Depth, 0.0, Alpha);
	Out.Profile.FalloffWidth = FMath::CubicInterp<double>(Profile.FalloffWidth, 0.0, Other.Profile.FalloffWidth, 0.0, Alpha);
	Out.Profile.Exponent = FMath::CubicInterp<double>(Profile.Exponent, 0.0, Other.Profile.Exponent, 0.0, Alpha);

	return true;
}

#undef LOCTEXT_NAMESPACE
