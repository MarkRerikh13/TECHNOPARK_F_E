/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "IPropertyTypeCustomization.h"

class IPropertyHandle;

/**
 * Hides the CURB block of FRoadLaneAttributeValueZone::RoadZone.
 *
 * The RoadZone attribute overrides ZoneType + the four override pairs and nothing else
 * (MetaRoad::ApplyRoadZoneOverride) -- the curb is excluded because FCurbsOp sweeps one curb per POLYGON while
 * this attribute resolves per S-span. That exclusion used to be enforced by the class boundary: the curb lived
 * on FRoadZoneSidewalk and the key's field is a bare FRoadZone, so there was nothing to show. Once the curb
 * moved onto the base struct the fields became visible on every key -- editable, and silently ignored, which is
 * the exact failure shape this plugin spends most of its comments avoiding.
 *
 * Registered on FRoadLaneAttributeValueZone rather than on FRoadZone: the curb must stay editable everywhere a
 * real surface carries one (lanes, LoopedRoadZone, the sidewalk spline's own zone). This customization is the
 * MIRROR of ApplyRoadZoneOverride's copy list -- a field added to one belongs in the other.
 */
class FRoadZoneAttributeValueDetails : public IPropertyTypeCustomization
{
public:
	static TSharedRef<IPropertyTypeCustomization> MakeInstance();

	virtual void CustomizeHeader(TSharedRef<IPropertyHandle> StructPropertyHandle, class FDetailWidgetRow& HeaderRow,
		IPropertyTypeCustomizationUtils& CustomizationUtils) override;
	virtual void CustomizeChildren(TSharedRef<IPropertyHandle> StructPropertyHandle, class IDetailChildrenBuilder& ChildBuilder,
		IPropertyTypeCustomizationUtils& CustomizationUtils) override;
};
