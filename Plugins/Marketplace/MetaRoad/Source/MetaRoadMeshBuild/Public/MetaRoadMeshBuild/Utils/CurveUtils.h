/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "Curves/RichCurve.h"

//#include "Kismet/BlueprintFunctionLibrary.h"
//#include "CurveUtils.generated.h"


namespace CurveUtils 
{
	//~ Runtime curve math only. The tangent-HANDLE helpers (GetArriveTangentOffset / GetLeaveTangentOffset /
	//~ DragTangent) construct FRichCurveEditorModelRaw — CurveEditor module — and live in
	//~ MetaRoadEditor/Utils/CurveEditorUtils.h since the build core went runtime (stage A3).
	METAROADMESHBUILD_API FKeyHandle GetKeyHandle(const FRichCurve& RichCurve, int KeyIndex);
	METAROADMESHBUILD_API FVector2D ComputeTangentOffset(float Tangent, float Weight);
	METAROADMESHBUILD_API void TangentAndWeightFromOffset(const FVector2D& TangentOffset, float& OutTangent, float& OutWeight);
	METAROADMESHBUILD_API FVector2D  GetVectorFromSlopeAndLength(float Slope, float Length);
	METAROADMESHBUILD_API bool CurveToPolyline(const FRichCurve& Curve, float TimeStart, float TimeEnd, float MaxSquareDistanceFromCurve, float Tolerance, int ReparamSteps, TArray<float>& OutValues, TArray<float>& OutTimes);
	METAROADMESHBUILD_API bool DoesContaintKey(const FRichCurve& Curve, float Time, float Tolerance);
} // CurveUtils

// For  debug
/*
UCLASS()
class METAROADMESHBUILD_API UOpUtils : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	UFUNCTION(BlueprintCallable)
	static bool BakeCurve(const UCurveFloat* SrcCurve, UCurveFloat* TargetCurve, float TimeStart, float TimeEnd, float MaxSquareDistanceFromCurve, float Tolerance, int ReparamSteps = 200);
};
*/

