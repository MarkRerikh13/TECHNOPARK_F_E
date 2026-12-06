/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "Components/RoadSplineComponent.h"

class FPrimitiveDrawInterface;
class FMaterialRenderProxy;
class FSceneView;

#if WITH_EDITOR

struct FMetaRoadColors
{
	static METAROAD_API const FColor EmptyColor;
	static METAROAD_API const FColor SelectedColor;
	static METAROAD_API const FColor ReadOnlyColor;
	static METAROAD_API const FColor ErrColor;
	static METAROAD_API const FColor RestrictedColor;

	static METAROAD_API const FColor SplineColor;
	static METAROAD_API const FColor CrossSplineColor;
	static METAROAD_API const FColor TangentColor;
	static METAROAD_API const FColor AccentColorHi;
	static METAROAD_API const FColor AccentColorLow;

	/** Magnetized (curve-following) magnetic-spline segments — drawn thicker + dashed so they read as
	 *  "following a target". Shared by the editor visualizer and the Mark/Sidewalk scene proxies. */
	static METAROAD_API const FColor MagnetizedColor;
};



namespace DrawUtils
{
	METAROAD_API void TrimPoints(double SplineParam0, double SplineParam1, TArray<FSplinePositionLinearApproximation>& Points);

	METAROAD_API void  DrawLaneBorder(FPrimitiveDrawInterface* PDI, const URoadSplineComponent* SplineComp, int SectionIndex, int LaneIndex, double S0, double S1, const FColor& Color1, const FColor& Color2, uint8 DepthPriorityGroup, float Thickness = 0.0f, float DepthBias = 0.0f, bool bScreenSpace = false);
	METAROAD_API void  DrawLaneBorder(FPrimitiveDrawInterface* PDI, const URoadSplineComponent* SplineComp, int SectionIndex, int LaneIndex, const FColor& Color1, const FColor& Color2, uint8 DepthPriorityGroup, float Thickness = 0.0f, float DepthBias = 0.0f, bool bScreenSpace = false);

	/** Attribute-segment strip: follows the ATTRIBUTE ANCHOR (EvalAttributeAnchorROffset with the
	 *  attribute value evaluated per S), unlike DrawLaneBorder which follows the lane outer edge
	 *  (Alpha = 1.0; centre line -> R = 0). Used by the base descriptor Draw(). */
	METAROAD_API void  DrawAttributeAnchorBorder(FPrimitiveDrawInterface* PDI, const URoadSplineComponent* SplineComp, int SectionIndex, int LaneIndex, const FRoadLaneAttribute& Attribute, double S0, double S1, const FColor& Color1, const FColor& Color2, uint8 DepthPriorityGroup, float Thickness = 0.0f, float DepthBias = 0.0f, bool bScreenSpace = false);

	METAROAD_API void  DrawSpline(FPrimitiveDrawInterface* PDI, const URoadSplineComponent* SplineComp, double S0, double S1, const FColor& Color, uint8 DepthPriorityGroup, float Thickness = 0.0f, float DepthBias = 0.0f, bool bScreenSpace = false);

	METAROAD_API void  DrawCrossSpline(FPrimitiveDrawInterface* PDI, const URoadSplineComponent* Spline, float SplineKey, const FColor& Color, uint8 DepthPriorityGroup, float Thickness = 0.0f, float DepthBias = 0.0f, bool bScreenSpace = false);

	/** Draws a world-space polyline as a THICK, DASHED line — the house style for a magnetized (curve-following)
	 *  magnetic-spline segment. Colour defaults to FMetaRoadColors::MagnetizedColor (green); the editor visualizer
	 *  passes the selection colour when the segment is selected. Dash size is perspective-scaled from View
	 *  (matching the road/spline visualizers' dotted lines); a null/ortho/behind-camera View falls back to a solid
	 *  thick line so the segment is never invisible. Engine DrawDashedLine carries no thickness, so the dashes are
	 *  rolled out of thick DrawLine calls. No-op for fewer than 2 points. */
	METAROAD_API void  DrawMagnetizedSegment(FPrimitiveDrawInterface* PDI, const FSceneView* View, const TArray<FVector>& WorldPoints, uint8 DepthPriorityGroup, FColor Color = FMetaRoadColors::MagnetizedColor);

	METAROAD_API FLinearColor HSVMul(const FLinearColor& Color, float Saturation, float Brightness);

	METAROAD_API void DrawDisc(class FPrimitiveDrawInterface* PDI, const FVector& Base, const FVector& XAxis, const FVector& YAxis, FColor Color, double Radius, int32 NumSides, const FMaterialRenderProxy* MaterialRenderProxy, uint8 DepthPriority);

	/** Camera-facing filled disc with a CONSTANT SCREEN-SPACE radius (PixelRadius). The world
	 *  radius is derived from View at Base; a null View (or a degenerate projection) falls back
	 *  to FallbackWorldRadius with a horizontal disc. NOTE: the disc mesh carries NO hit proxy -
	 *  callers that need a click zone must draw their own DrawPoint underneath. */
	METAROAD_API void DrawScreenSizedDisc(FPrimitiveDrawInterface* PDI, const FSceneView* View, const FVector& Base, FColor Color, float PixelRadius, double FallbackWorldRadius, int32 NumSides, const FMaterialRenderProxy* MaterialRenderProxy, uint8 DepthPriority);

	inline FLinearColor MakeLowAccent(const FLinearColor& Color, float Saturation = 0.5, float Brightness = 0.5)
	{ 
		return HSVMul(Color, Saturation, Brightness);
	}



} // MetaRoad

#endif