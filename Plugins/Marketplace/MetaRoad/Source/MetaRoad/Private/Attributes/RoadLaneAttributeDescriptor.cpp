/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "Attributes/RoadLaneAttributeDescriptor.h"
#include "Textures/SlateIcon.h"
#include "Utils/DrawUtils.h"
#include "Components/RoadSplineComponent.h"
#include "PrimitiveDrawInterface.h"
#include "UObject/Package.h"

#if WITH_EDITOR
#include "Styling/SlateIconFinder.h"
#endif

URoadLaneAttributeDescriptor::FOnAttributeBeginDestroyDelegate URoadLaneAttributeDescriptor::OnAttributeBeginDestroy;

void URoadLaneAttributeDescriptor::BeginDestroy()
{
	OnAttributeBeginDestroy.Broadcast(this);
	Super::BeginDestroy();
}

TConstStructView<FRoadLaneAttributeValue> URoadLaneAttributeDescriptor::GetAttributeValueTemplate() const
{
	static FRoadLaneAttributeValue Dummy;
	return Dummy;
}

#if WITH_EDITOR

FRoadLaneAttribute* URoadLaneAttributeDescriptor::FAttributeKeyRef::GetAttribute() const
{
	if (!Spline || !IsValid(Descriptor.Get()))
	{
		return nullptr;
	}
	if (!Spline->GetLaneSections().IsValidIndex(SectionIndex))
	{
		return nullptr;
	}

	FRoadLaneSection& Section = Spline->GetLaneSections()[SectionIndex];
	if (LaneIndex != MetaRoad::ZeroLaneIndex && !Section.CheckLaneIndex(LaneIndex))
	{
		return nullptr;
	}
	return Section.FindAttribute(LaneIndex, Descriptor);
}

FRoadLaneAttributeKey* URoadLaneAttributeDescriptor::FAttributeKeyRef::GetKey() const
{
	FRoadLaneAttribute* Attribute = GetAttribute();
	return (Attribute && Attribute->Keys.IsValidIndex(KeyIndex)) ? &Attribute->Keys[KeyIndex] : nullptr;
}

TPair<double, double> URoadLaneAttributeDescriptor::FAttributeDrawParams::GetRange(bool bInTrafficDirection) const
{
	const auto& Section = Spline->GetLaneSection(SectionIndex);

	if (LaneIndex == MetaRoad::ZeroLaneIndex)
	{
		// Centre line: keys are section-relative; the centre has no traffic direction.
		const double S0 = Section.SOffset + Attribute->Keys[AttributeIndex].SOffset;
		const double S1 = (AttributeIndex < (Attribute->Keys.Num() - 1)
			? Section.SOffset + Attribute->Keys[AttributeIndex + 1].SOffset
			: Section.SOffsetEnd_Cached);
		return { S0, S1 };
	}

	const auto& Lane = Section.GetLaneByIndex(LaneIndex);
	// Keys are lane-start-relative (see FRoadLane::Trim). Lane.GetStartOffset() equals
	// Section.SOffset today (a lane's start section is its storing section), but the lane
	// base is the semantically correct one - use it consistently for BOTH ends.
	const double LaneStart = Lane.GetStartOffset();

	if (bInTrafficDirection && !Lane.IsForwardLane())
	{
		// Traffic order on a REVERSE lane runs toward decreasing S: the key's validity
		// segment is [previous key S, key S], with the lane start as the first-key fallback.
		const double S1 = LaneStart + Attribute->Keys[AttributeIndex].SOffset;
		const double S0 = (AttributeIndex > 0)
			? LaneStart + Attribute->Keys[AttributeIndex - 1].SOffset
			: LaneStart;
		return { S0, S1 };
	}

	const double S0 = LaneStart + Attribute->Keys[AttributeIndex].SOffset;
	const double S1 = (AttributeIndex < (Attribute->Keys.Num() - 1)
		? LaneStart + Attribute->Keys[AttributeIndex + 1].SOffset
		: Lane.GetEndOffset());
	return { S0, S1 };
}

FColor URoadLaneAttributeDescriptor::FAttributeDrawParams::ResolveAccentColor(const FColor& BaseColor) const
{
	if (bIsAttributeSelected)
	{
		return FMetaRoadColors::SelectedColor;
	}
	if (bLowAccent)
	{
		return DrawUtils::MakeLowAccent(BaseColor).ToFColor(true);
	}
	return BaseColor;
}

FText URoadLaneAttributeDescriptor::GetDisplayName() const
{
	if (!LabelOverride.IsEmpty())
	{
		return LabelOverride;
	}

	if (!GetClass()->HasAnyClassFlags(CLASS_CompiledFromBlueprint))
	{
		if (const UPackage* Package = GetPackage())
		{
			const FString FileName = FPaths::GetBaseFilename(Package->GetLoadedPath().GetPackageName());
			if (!FileName.IsEmpty())
			{
				return FText::FromString(*FileName);
			}
		}
	}

	return GetClass()->GetDisplayNameText();
}

FText URoadLaneAttributeDescriptor::GetAssetDisplayName() const
{
	return GetDisplayName();
}

FText URoadLaneAttributeDescriptor::GetToolTip() const
{
	return ToolTipOverride.IsEmpty() ? GetClass()->GetToolTipText() : ToolTipOverride;
}

FSlateIcon URoadLaneAttributeDescriptor::GetIcon() const
{
	return FSlateIconFinder::FindIconForClass(GetClass());
}

bool URoadLaneAttributeDescriptor::CanBeAddedTo(const URoadSplineComponent* Spline, int SectionIndex, int LaneIndex) const
{
	if (!IsValid(Spline))
	{
		return false;
	}

	if (!Spline->GetRoadLayout().Sections.IsValidIndex(SectionIndex))
	{
		return false;
	}

	return Spline->GetRoadLayout().Sections[SectionIndex].CheckLaneIndex(LaneIndex) || LaneIndex == MetaRoad::ZeroLaneIndex;
}

void URoadLaneAttributeDescriptor::Draw(const FAttributeDrawParams& Params) const
{
	const auto [S0, S1] = Params.GetRange();
	const FColor Color = Params.ResolveAccentColor(FMetaRoadColors::AccentColorHi);

	DrawUtils::DrawAttributeAnchorBorder(Params.PDI, Params.Spline, Params.SectionIndex, Params.LaneIndex, *Params.Attribute, S0, S1, Color, Color, SDPG_Foreground, 4.0, 0, true);

	DrawStandardKeyHandle(Params, FMetaRoadColors::AccentColorHi);
}

void URoadLaneAttributeDescriptor::DrawStandardKeyHandle(const FAttributeDrawParams& Params, const FColor& HandleColor) const
{
	// Key handles show only on the selected lane (the pre-merge DrawKey gate).
	if (Params.bLowAccent)
	{
		return;
	}
	if (Params.SetKeyHitProxy)
	{
		Params.SetKeyHitProxy();
	}

	const auto& AttributeKey = Params.Attribute->Keys[Params.AttributeIndex];
	const auto [S0, S1] = Params.GetRange();
	const auto* Value = AttributeKey.GetValuePtr<FRoadLaneAttributeValue>();

	const float GrabHandleSize = 14.0f;// +GetDefault<ULevelEditorViewportSettings>()->SelectedSplinePointSizeAdjustment;

	const FColor Color = Params.bIsAttributeSelected ? FMetaRoadColors::SelectedColor : HandleColor;

	FVector Pos;
	if (Value)
	{
		Pos = Params.Spline->EvalAttributeAnchorPosition(Params.SectionIndex, Params.LaneIndex, S0, *Value, ESplineCoordinateSpace::World).Location;
	}
	else
	{
		// No value: fall back to lane centre (Alpha is ignored for ZeroLaneIndex -> R=0).
		Pos = Params.Spline->EvalLanePoistion(Params.SectionIndex, Params.LaneIndex, S0, 0.5, ESplineCoordinateSpace::World);
	}
	Params.PDI->DrawPoint(Pos, Color, GrabHandleSize, SDPG_Foreground);
}

#endif // WITH_EDITOR
