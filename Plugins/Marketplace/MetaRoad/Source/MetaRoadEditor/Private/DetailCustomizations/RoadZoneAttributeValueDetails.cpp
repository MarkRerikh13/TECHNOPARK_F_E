/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "RoadZoneAttributeValueDetails.h"

#include "DetailWidgetRow.h"
#include "IDetailChildrenBuilder.h"
#include "PropertyHandle.h"
#include "MetaRoadTypes.h"
#include "Attributes/RoadLaneAttributeZone.h"

#define LOCTEXT_NAMESPACE "FRoadZoneAttributeValueDetails"

namespace
{
	/** The curb block of FRoadZone, which this attribute does not override. Mirror of ApplyRoadZoneOverride's
	 *  copy list, from the other side: a field is in exactly one of the two. */
	bool IsCurbProperty(FName PropertyName)
	{
		static const TSet<FName> CurbProperties = {
			GET_MEMBER_NAME_CHECKED(FRoadZone, bInsideCurb),
			GET_MEMBER_NAME_CHECKED(FRoadZone, bOutsideCurb),
			GET_MEMBER_NAME_CHECKED(FRoadZone, bBeginCurb),
			GET_MEMBER_NAME_CHECKED(FRoadZone, BeginCapCurve),
			GET_MEMBER_NAME_CHECKED(FRoadZone, bEndCurb),
			GET_MEMBER_NAME_CHECKED(FRoadZone, EndCapCurve),
			GET_MEMBER_NAME_CHECKED(FRoadZone, CurbProfile),
			GET_MEMBER_NAME_CHECKED(FRoadZone, bOverrideCurbMaterial),
			GET_MEMBER_NAME_CHECKED(FRoadZone, OverrideCurbMaterial),
		};
		return CurbProperties.Contains(PropertyName);
	}
}

TSharedRef<IPropertyTypeCustomization> FRoadZoneAttributeValueDetails::MakeInstance()
{
	return MakeShareable(new FRoadZoneAttributeValueDetails);
}

void FRoadZoneAttributeValueDetails::CustomizeHeader(TSharedRef<IPropertyHandle> StructPropertyHandle,
	FDetailWidgetRow& HeaderRow, IPropertyTypeCustomizationUtils& CustomizationUtils)
{
	// No header of our own -- the value struct is a plain container and its one member does the talking.
	HeaderRow
		.NameContent()[ StructPropertyHandle->CreatePropertyNameWidget() ]
		.ValueContent()[ StructPropertyHandle->CreatePropertyValueWidget() ];
}

void FRoadZoneAttributeValueDetails::CustomizeChildren(TSharedRef<IPropertyHandle> StructPropertyHandle,
	IDetailChildrenBuilder& ChildBuilder, IPropertyTypeCustomizationUtils& CustomizationUtils)
{
	// FRoadLaneAttributeValueZone -> RoadZone -> the FRoadZone fields. Two levels, because the fields to drop
	// belong to the NESTED struct: adding the RoadZone handle whole would bring the curb rows with it.
	uint32 NumOuter = 0;
	StructPropertyHandle->GetNumChildren(NumOuter);

	for (uint32 i = 0; i < NumOuter; ++i)
	{
		TSharedPtr<IPropertyHandle> Outer = StructPropertyHandle->GetChildHandle(i);
		if (!Outer.IsValid())
		{
			continue;
		}

		// Anything that is not the zone itself (today: nothing) passes through untouched, so a field added to
		// FRoadLaneAttributeValueZone later appears without anyone having to come back here.
		if (Outer->GetProperty() == nullptr
			|| Outer->GetProperty()->GetFName() != GET_MEMBER_NAME_CHECKED(FRoadLaneAttributeValueZone, RoadZone))
		{
			ChildBuilder.AddProperty(Outer.ToSharedRef());
			continue;
		}

		uint32 NumZoneFields = 0;
		Outer->GetNumChildren(NumZoneFields);
		for (uint32 j = 0; j < NumZoneFields; ++j)
		{
			TSharedPtr<IPropertyHandle> Field = Outer->GetChildHandle(j);
			if (!Field.IsValid() || Field->GetProperty() == nullptr)
			{
				continue;
			}
			if (IsCurbProperty(Field->GetProperty()->GetFName()))
			{
				continue; // not overridable by this attribute -- see the class comment
			}
			ChildBuilder.AddProperty(Field.ToSharedRef());
		}
	}
}

#undef LOCTEXT_NAMESPACE
