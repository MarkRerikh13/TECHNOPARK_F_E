/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "Curves/RichCurve.h"

/**
 * The tangent-HANDLE half of CurveUtils: querying and dragging a rich curve key's tangent handles through
 * FRichCurveEditorModelRaw (CurveEditor module — editor-only), used by the Offset/Width visualizers and the
 * curve detail rows. The pure curve math (CurveToPolyline & co) stays runtime in the build core's
 * Utils/CurveUtils.h — split when the build core went runtime (stage A3). Same CurveUtils namespace on
 * purpose: it is one API whose halves live where their dependencies allow.
 */
namespace CurveUtils
{
	METAROADEDITOR_API bool GetArriveTangentOffset(const FRichCurve& RichCurve, const UObject* Owner, int KeyIndex, bool bIsLeftSide, FVector2D& OutTangentOffset);
	METAROADEDITOR_API bool GetLeaveTangentOffset(const FRichCurve& RichCurve, const UObject* Owner, int KeyIndex, bool bIsLeftSide, FVector2D& OutTangentOffset);
	METAROADEDITOR_API void DragTangent(const FRichCurve& RichCurve, const UObject* Owner, int KeyIndex, const FVector2D& Delta, bool bIsLeftSide, bool bIsArrivel);
} // CurveUtils
