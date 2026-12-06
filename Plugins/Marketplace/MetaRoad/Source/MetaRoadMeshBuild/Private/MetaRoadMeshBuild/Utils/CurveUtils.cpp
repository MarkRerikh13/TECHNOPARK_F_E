/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */


#include "MetaRoadMeshBuild/Utils/CurveUtils.h"


constexpr float TangetScale = 1.0;



FKeyHandle CurveUtils::GetKeyHandle(const FRichCurve& RichCurve, int KeyIndex)
{
	struct FRichCurve_Private : public FRichCurve
	{
		FKeyHandle GetKeyHandle(int32 KeyIndex) const
		{
			return FRichCurve::GetKeyHandle(KeyIndex);
		}
	};
	return static_cast<const FRichCurve_Private*>(&RichCurve)->GetKeyHandle(KeyIndex);
}

FVector2D CurveUtils::ComputeTangentOffset(float Tangent, float Weight)
{
	const float Angle = FMath::Atan(-Tangent);
	FVector2D Offset;
	FMath::SinCos(&Offset.Y, &Offset.X, Angle);
	Offset *= Weight;

	Offset.X *= TangetScale;
	Offset.Y *= -TangetScale;
	return Offset;
}

void CurveUtils::TangentAndWeightFromOffset(const FVector2D& TangentOffset, float& OutTangent, float& OutWeight)
{
	double X = TangentOffset.X / TangetScale;
	double Y = TangentOffset.Y / TangetScale;

	OutTangent = Y / X;
	OutWeight = FMath::Sqrt(X * X + Y * Y);
}

FVector2D CurveUtils::GetVectorFromSlopeAndLength(float Slope, float Length)
{
	float x = Length / FMath::Sqrt(Slope * Slope + 1.f);
	float y = -Slope * x;
	return FVector2D(x, y);
}




// OutValues and OutTimes include TimeEnd and exclude TimeStart
static void CurveToPolyline_RecursiveHelper(const FRichCurve& Curve, const FInterpCurveFloat& DistanceToTimeTable, const FInterpCurveFloat& TimeToDistanceTable, float TimeStart, float TimeEnd, float MaxSquareDistanceFromSpline, TArray<float>& OutValues, TArray<float>& OutTimes)
{
	if (TimeEnd - TimeStart <= 0.0f)
	{
		return;
	}

	float DistancesStart = TimeToDistanceTable.Eval(TimeStart);
	float DistancesEnd = TimeToDistanceTable.Eval(TimeEnd);
	float TimeMiddle = DistanceToTimeTable.Eval(DistancesStart + (DistancesEnd - DistancesStart) * 0.5);

	float Values[3];
	Values[0] = Curve.Eval(TimeStart);
	Values[1] = Curve.Eval(TimeMiddle);
	Values[2] = Curve.Eval(TimeEnd);

	FVector Points[3];
	Points[0] = FVector(TimeStart, Values[0], 0.0);
	Points[1] = FVector(TimeMiddle, Values[1], 0.0);
	Points[2] = FVector(TimeEnd, Values[2], 0.0);

	if (FMath::PointDistToSegmentSquared(Points[1], Points[0], Points[2]) > MaxSquareDistanceFromSpline)
	{
		TArray<float> NewValues[2];
		TArray<float> NewTimes[2];
		CurveToPolyline_RecursiveHelper(Curve, DistanceToTimeTable, TimeToDistanceTable, TimeStart, TimeMiddle, MaxSquareDistanceFromSpline, NewValues[0], NewTimes[0]);
		CurveToPolyline_RecursiveHelper(Curve, DistanceToTimeTable, TimeToDistanceTable, TimeMiddle, TimeEnd, MaxSquareDistanceFromSpline, NewValues[1], NewTimes[1]);

		OutValues.Append(NewValues[0]);
		OutTimes.Append(NewTimes[0]);

		OutValues.Append(NewValues[1]);
		OutTimes.Append(NewTimes[1]);
	}
	else
	{
		OutValues.Add(Values[2]);
		OutTimes.Add(TimeEnd);
	}
}

// This is similar CurveToPolyline_RecursiveHelper() but split segment in center to check S-spline form
static void CurveToPolyline_Helper(const FRichCurve& Curve, const FInterpCurveFloat& DistanceToTimeTable, const FInterpCurveFloat& TimeToDistanceTable, float TimeStart, float TimeEnd, float MaxSquareDistanceFromSpline, TArray<float>& OutValues, TArray<float>& OutTimes)
{
	/*/
	if (TimeEnd - TimeStart <= 0.0f)
	{
		return;
	}
	const double TimeMiddle = TimeStart + (TimeEnd - TimeStart) * 0.5;

	float Samples[3];
	Samples[0] = Curve.Eval(TimeStart);
	Samples[1] = Curve.Eval(TimeMiddle);
	Samples[2] = Curve.Eval(TimeEnd);

	FVector Points[3];
	Points[0] = FVector(TimeStart, Samples[0], 0.0);
	Points[1] = FVector(TimeMiddle, Samples[1], 0.0);
	Points[2] = FVector(TimeEnd, Samples[2], 0.0);

	TArray<float> NewValues[2];
	TArray<float> NewTimes[2];
	CurveToPolyline_RecursiveHelper(Curve, DistanceToTimeTable, TimeStart, TimeMiddle, MaxSquareDistanceFromSpline, NewValues[0], NewTimes[0]);
	CurveToPolyline_RecursiveHelper(Curve, DistanceToTimeTable, TimeMiddle, TimeEnd, MaxSquareDistanceFromSpline, NewValues[1], NewTimes[1]);

	if (NewValues[0].Num() == 1 && NewValues[1].Num() == 1 && FMath::PointDistToSegmentSquared(Points[1], Points[0], Points[2]) < MaxSquareDistanceFromSpline)
	{
		OutValues.Add(NewValues[1][0]);
		OutTimes.Add(NewTimes[1][0]);
	}
	else
	{
		OutValues.Append(NewValues[0]);
		OutTimes.Append(NewTimes[0]);

		OutValues.Append(NewValues[1]);
		OutTimes.Append(NewTimes[1]);
	}
	*/


	CurveToPolyline_RecursiveHelper(Curve, DistanceToTimeTable, TimeToDistanceTable, TimeStart, TimeEnd, MaxSquareDistanceFromSpline, OutValues, OutTimes);
}



bool CurveUtils::CurveToPolyline(const FRichCurve& Curve, float TimeStart, float TimeEnd, float MaxSquareDistanceFromSpline, float Tolerance, int ReparamSteps, TArray<float>& OutValues, TArray<float>& OutTimes)
{
	if (TimeEnd <= TimeStart)
	{
		return false;
	}

	if (Curve.GetNumKeys() == 0)
	{
		return false;
	}

	FInterpCurveFloat DistanceToTimeTable; // Input: distance along curve, output: time.
	FInterpCurveFloat TimeToDistanceTable; // Input: time along curve, output: distance.

	DistanceToTimeTable.Points.Reset(ReparamSteps + 1);
	DistanceToTimeTable.Points.Emplace(0.0, TimeStart, 0.0f, 0.0f, CIM_Linear);

	TimeToDistanceTable.Points.Reset(ReparamSteps + 1);
	TimeToDistanceTable.Points.Emplace(TimeStart, 0.0, 0.0f, 0.0f, CIM_Linear);

	const float TimeStep = (TimeEnd - TimeStart) / ReparamSteps;
	float AccumulatedLength = 0;
	float PreValue = Curve.Eval(TimeStart);
	for (int32 Step = 1; Step <= ReparamSteps; ++Step)
	{
		const float Time = static_cast<float>(Step) * TimeStep + TimeStart;
		const float Value = Curve.Eval(Time);
		AccumulatedLength += FMath::Sqrt(FMath::Square(PreValue - Value) + FMath::Square(TimeStep));
		DistanceToTimeTable.Points.Emplace(AccumulatedLength, Time, 0.0f, 0.0f, CIM_Linear);
		TimeToDistanceTable.Points.Emplace(Time, AccumulatedLength, 0.0f, 0.0f, CIM_Linear);
		PreValue = Value;
	}

	int32 StartKey = 0;
	int32 EndKey = Curve.GetNumKeys() - 1;

	for (int32 KeyIndex = 0; KeyIndex < Curve.GetNumKeys(); ++KeyIndex)
	{
		const double KeyTime = Curve.Keys[KeyIndex].Time;
		if (KeyTime <= TimeStart || FMath::IsNearlyEqual(KeyTime, TimeStart, Tolerance))
		{
			StartKey = KeyIndex;
		}
		if (KeyTime >= TimeEnd || FMath::IsNearlyEqual(KeyTime, TimeEnd, Tolerance))
		{
			EndKey = KeyIndex;
			break;
		}
	}

	const bool bStartIsEqual = FMath::IsNearlyEqual(Curve.Keys[StartKey].Time, TimeStart, Tolerance);
	const bool bEndIsEqual = FMath::IsNearlyEqual(Curve.Keys[EndKey].Time, TimeEnd, Tolerance);

	OutValues.Add(Curve.Eval(TimeStart));
	OutTimes.Add(TimeStart);

	if (StartKey == EndKey)
	{
		OutValues.Add(Curve.Eval(TimeEnd));
		OutTimes.Add(TimeEnd);
		return true;
	}

	if (!bStartIsEqual)
	{
		if (Curve.Keys[StartKey].Time < TimeStart)
		{
			++StartKey;
			if (StartKey == EndKey)
			{
				CurveToPolyline_Helper(Curve, DistanceToTimeTable, TimeToDistanceTable, TimeStart, TimeEnd, MaxSquareDistanceFromSpline, OutValues, OutTimes);
				return true;
			}
			else
			{
				CurveToPolyline_Helper(Curve, DistanceToTimeTable, TimeToDistanceTable, TimeStart, Curve.Keys[StartKey].Time, MaxSquareDistanceFromSpline, OutValues, OutTimes);
			}
		}
		else
		{
			CurveToPolyline_Helper(Curve, DistanceToTimeTable, TimeToDistanceTable, TimeStart, Curve.Keys[StartKey].Time, MaxSquareDistanceFromSpline, OutValues, OutTimes);
		}
	}

	if (!bEndIsEqual)
	{
		if (Curve.Keys[EndKey].Time > TimeEnd)
		{
			--EndKey;
		}
	}

	for (int32 KeyIndex = StartKey; KeyIndex < EndKey; ++KeyIndex) // Add inner segments
	{
		CurveToPolyline_Helper(Curve, DistanceToTimeTable, TimeToDistanceTable, Curve.Keys[KeyIndex].Time, Curve.Keys[KeyIndex + 1].Time, MaxSquareDistanceFromSpline, OutValues, OutTimes);
	}


	if (!bEndIsEqual) // Add last segmant
	{
		CurveToPolyline_Helper(Curve, DistanceToTimeTable, TimeToDistanceTable, Curve.Keys[EndKey].Time, TimeEnd, MaxSquareDistanceFromSpline, OutValues, OutTimes);
	}

	OutValues.Last() = Curve.Eval(TimeEnd);
	OutTimes.Last() = TimeEnd;

	return true;
}

bool CurveUtils::DoesContaintKey(const FRichCurve& Curve, float Time, float Tolerance)
{
	for (const FRichCurveKey& Key : Curve.Keys)
	{
		if (FMath::IsNearlyEqual(Key.Time, Time, Tolerance))
		{
			return true;
		}
	}

	return false;
}




