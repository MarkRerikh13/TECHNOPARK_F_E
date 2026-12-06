/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "Utils/CurveEditorUtils.h"
#include "MetaRoadMeshBuild/Utils/CurveUtils.h" // the runtime half: GetKeyHandle, ComputeTangentOffset, TangentAndWeightFromOffset, GetVectorFromSlopeAndLength
#include "RichCurveEditorModel.h"

namespace
{
	constexpr float TangentCrossoverThresholdPx = 1.f;
	constexpr float TangentLength = 300.0f;
}

bool CurveUtils::GetArriveTangentOffset(const FRichCurve& RichCurve, const UObject* Owner, int KeyIndex, bool bIsLeftSide, FVector2D& OutTangentOffset)
{
	FKeyHandle KeyHandle = GetKeyHandle(RichCurve, KeyIndex);
	check(KeyHandle != FKeyHandle::Invalid());
	FRichCurveEditorModelRaw CurveModel(const_cast<FRichCurve*>(&RichCurve), (UObject*)Owner);
	TArray<FKeyAttributes> Attributes;
	Attributes.SetNum(1);
	CurveModel.GetKeyAttributes({ KeyHandle }, Attributes);

	if (Attributes[0].HasArriveTangent())
	{
		float ArriveTangent = Attributes[0].GetArriveTangent();
		if (Attributes[0].HasTangentWeightMode() && Attributes[0].HasArriveTangentWeight() &&
			(Attributes[0].GetTangentWeightMode() == RCTWM_WeightedBoth || Attributes[0].GetTangentWeightMode() == RCTWM_WeightedArrive))
		{
			OutTangentOffset = ComputeTangentOffset(ArriveTangent, -Attributes[0].GetArriveTangentWeight());
		}
		else
		{
			OutTangentOffset = GetVectorFromSlopeAndLength(-ArriveTangent, -TangentLength);
		}
		if (bIsLeftSide)
		{
			OutTangentOffset.Y = -OutTangentOffset.Y;
		}
		return true;
	}
	return false;
}

bool CurveUtils::GetLeaveTangentOffset(const FRichCurve& RichCurve, const UObject* Owner, int KeyIndex, bool bIsLeftSide, FVector2D& OutTangentOffset)
{
	FKeyHandle KeyHandle = GetKeyHandle(RichCurve, KeyIndex);
	check(KeyHandle != FKeyHandle::Invalid());
	FRichCurveEditorModelRaw CurveModel(const_cast<FRichCurve*>(&RichCurve), (UObject*)Owner);
	TArray<FKeyAttributes> Attributes;
	Attributes.SetNum(1);
	CurveModel.GetKeyAttributes({ KeyHandle }, Attributes);

	if (Attributes[0].HasLeaveTangent())
	{
		float LeaveTangent = Attributes[0].GetLeaveTangent();
		if (Attributes[0].HasTangentWeightMode() && Attributes[0].HasLeaveTangentWeight() &&
			(Attributes[0].GetTangentWeightMode() == RCTWM_WeightedBoth || Attributes[0].GetTangentWeightMode() == RCTWM_WeightedLeave))
		{
			OutTangentOffset = ComputeTangentOffset(LeaveTangent, Attributes[0].GetLeaveTangentWeight());
		}
		else
		{
			OutTangentOffset = GetVectorFromSlopeAndLength(-LeaveTangent, TangentLength);
		}
		if (bIsLeftSide)
		{
			OutTangentOffset.Y = -OutTangentOffset.Y;
		}
		return true;
	}
	return false;
}

void CurveUtils::DragTangent(const FRichCurve& RichCurve, const UObject* Owner, int KeyIndex, const FVector2D& InDelta, bool bIsLeftSide, bool bIsArrivel)
{
	FKeyHandle KeyHandle = RichCurve.FindKey(RichCurve.Keys[KeyIndex].Time);
	check(KeyHandle != FKeyHandle::Invalid());
	FRichCurveEditorModelRaw CurveModel(const_cast<FRichCurve*>(&RichCurve), (UObject*)Owner);
	TArray<FKeyAttributes> Attributes;
	Attributes.SetNum(1);
	CurveModel.GetKeyAttributes({ KeyHandle }, Attributes);

	FVector2D Delta = InDelta;

	if (bIsLeftSide)
	{
		Delta.Y = -Delta.Y;
	}

	FKeyAttributes NewAttributes;

	if (Attributes[0].HasArriveTangent() && bIsArrivel)
	{
		const float ArriveTangent = Attributes[0].GetArriveTangent();
		if (Attributes[0].HasTangentWeightMode() && Attributes[0].HasArriveTangentWeight() &&
			(Attributes[0].GetTangentWeightMode() == RCTWM_WeightedBoth || Attributes[0].GetTangentWeightMode() == RCTWM_WeightedArrive))
		{
			FVector2D TangentOffset = ComputeTangentOffset(ArriveTangent, -Attributes[0].GetArriveTangentWeight());
			TangentOffset += Delta;


			// We prevent the handle from crossing over the 0 point... the code handles it but it creates an ugly pop in your curve and it lets your Arrive tangents become Leave tangents which defeats the point.
			TangentOffset.X = FMath::Min(TangentOffset.X, -TangentCrossoverThresholdPx);

			float Tangent, Weight;
			TangentAndWeightFromOffset(TangentOffset, Tangent, Weight);

			NewAttributes.SetArriveTangent(Tangent);
			NewAttributes.SetArriveTangentWeight(Weight);
		}
		else
		{
			FVector2D TangentOffset = GetVectorFromSlopeAndLength(-ArriveTangent, -TangentLength);
			TangentOffset += Delta;

			// We prevent the handle from crossing over the 0 point... the code handles it but it creates an ugly pop in your curve and it lets your Arrive tangents become Leave tangents which defeats the point.
			TangentOffset.X = FMath::Min(TangentOffset.X, -TangentCrossoverThresholdPx);

			const float Tangent = (TangentOffset.Y / TangentOffset.X);

			NewAttributes.SetArriveTangent(Tangent);
		}
	}

	if (Attributes[0].HasLeaveTangent() && !bIsArrivel)
	{
		const float LeaveTangent = Attributes[0].GetLeaveTangent();

		if (Attributes[0].HasTangentWeightMode() && Attributes[0].HasLeaveTangentWeight() &&
			(Attributes[0].GetTangentWeightMode() == RCTWM_WeightedBoth || Attributes[0].GetTangentWeightMode() == RCTWM_WeightedLeave))
		{
			FVector2D TangentOffset = ComputeTangentOffset(LeaveTangent, Attributes[0].GetLeaveTangentWeight());
			TangentOffset += Delta;

			// We prevent the handle from crossing over the 0 point... the code handles it but it creates an ugly pop in your curve and it lets your Arrive tangents become Leave tangents which defeats the point.
			TangentOffset.X = FMath::Max(TangentOffset.X, TangentCrossoverThresholdPx);

			float Tangent, Weight;
			TangentAndWeightFromOffset(TangentOffset, Tangent, Weight);

			NewAttributes.SetLeaveTangent(Tangent);
			NewAttributes.SetLeaveTangentWeight(Weight);
		}
		else
		{
			FVector2D TangentOffset = GetVectorFromSlopeAndLength(-LeaveTangent, TangentLength);
			TangentOffset += Delta;

			// We prevent the handle from crossing over the 0 point... the code handles it but it creates an ugly pop in your curve and it lets your Arrive tangents become Leave tangents which defeats the point.
			TangentOffset.X = FMath::Max(TangentOffset.X, TangentCrossoverThresholdPx);

			const float Tangent = (TangentOffset.Y / TangentOffset.X);

			NewAttributes.SetLeaveTangent(Tangent);
		}
	}

	CurveModel.SetKeyAttributes({ KeyHandle }, { NewAttributes }, EPropertyChangeType::Interactive);
}
