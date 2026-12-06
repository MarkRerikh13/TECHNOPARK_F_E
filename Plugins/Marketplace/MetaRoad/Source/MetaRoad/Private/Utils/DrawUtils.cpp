/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */


#include "Utils/DrawUtils.h"

#if WITH_EDITOR

#include "EngineUtils.h"
#include "MetaRoadSettings.h"
#include "DynamicMeshBuilder.h"
#include "SceneManagement.h"
#include "SceneView.h"
#include "Utils/ViewMatricesCompat.h" // FViewMatrices accessors were renamed in 5.8
#include "Styling/StyleColors.h"


const FColor FMetaRoadColors::EmptyColor(106, 145, 196);
const FColor FMetaRoadColors::SelectedColor = FStyleColors::AccentOrange.GetSpecifiedColor().ToFColor(true);
const FColor FMetaRoadColors::ReadOnlyColor(255, 0, 255, 255);
const FColor FMetaRoadColors::ErrColor(184, 15, 10, 255);
const FColor FMetaRoadColors::RestrictedColor(104, 151, 187, 255);
const FColor FMetaRoadColors::AccentColorHi(129, 106, 196);
const FColor FMetaRoadColors::AccentColorLow = DrawUtils::MakeLowAccent(FMetaRoadColors::AccentColorHi).ToFColor(true);

const FColor FMetaRoadColors::SplineColor = FStyleColors::AccentPink.GetSpecifiedColor().ToFColor(true);
const FColor FMetaRoadColors::CrossSplineColor = FColor::Yellow;
const FColor FMetaRoadColors::TangentColor = FLinearColor(0.718f, 0.589f, 0.921f).ToFColor(true);
const FColor FMetaRoadColors::MagnetizedColor(40, 200, 40, 255);

namespace DrawUtils
{

void TrimPoints(double SplineParam0, double SplineParam1, TArray<FSplinePositionLinearApproximation>& Points)
{
	int32 StartKey = INDEX_NONE;
	int32 EndKey = INDEX_NONE;

	for (int32 KeyIndex = 0; KeyIndex < Points.Num(); ++KeyIndex)
	{
		const double CurrentS = Points[KeyIndex].SplineParam;
		if (CurrentS <= SplineParam0)
		{
			StartKey = KeyIndex;
		}
		if (CurrentS >= SplineParam1)
		{
			EndKey = KeyIndex;
			break;
		}
	}

	if (EndKey != INDEX_NONE && (Points.Num() - 1 != EndKey))
	{
		Points.SetNumUninitialized(EndKey + 1);
	}

	if (StartKey != INDEX_NONE && StartKey != 0)
	{
		Points.RemoveAt(0, StartKey);
	}

	if (Points.Num())
	{
		if (Points[0].SplineParam < SplineParam0)
		{
			if (Points.Num() > 1)
			{
				double Alpha = (SplineParam0 - Points[0].SplineParam) / (Points[1].SplineParam - Points[0].SplineParam);
				Points[0].Position = FMath::Lerp(Points[0].Position, Points[1].Position, Alpha);
			}
			Points[0].SplineParam = SplineParam0;
		}

		if (Points[Points.Num() - 1].SplineParam > SplineParam1)
		{
			if (Points.Num() > 1)
			{
				double Alpha = (SplineParam1 - Points[Points.Num() - 2].SplineParam) / (Points[Points.Num() - 1].SplineParam - Points[Points.Num() - 2].SplineParam);
				Points[Points.Num() - 1].Position = FMath::Lerp(Points[Points.Num() - 2].Position, Points[Points.Num() - 1].Position, Alpha);
			}
			Points[Points.Num() - 1].SplineParam = SplineParam1;
		}
	}
};

void DrawLaneBorder(FPrimitiveDrawInterface* PDI, const URoadSplineComponent* SplineComp, int SectionIndex, int LaneIndex, double S0, double S1, const FColor& Color1, const FColor& Color2, uint8 DepthPriorityGroup, float Thickness, float DepthBias, bool bScreenSpace)
{
	const auto& Section = SplineComp->GetLaneSection(SectionIndex);

	double StartS, EndS;
	if (LaneIndex == MetaRoad::ZeroLaneIndex)
	{
		StartS = Section.SOffset;
		EndS = Section.SOffsetEnd_Cached;
	}
	else
	{
		auto& Lane = Section.GetLaneByIndex(LaneIndex);
		StartS = Lane.GetStartOffset();
		EndS = Lane.GetEndOffset();
	}

	const int NumPointPerSegmaent = GetDefault<UMetaRoadSettings>()->NumPointPerSegmaent;
	const int NumPointPerSection = GetDefault<UMetaRoadSettings>()->NumPointPerSection;

	TArray<FSplinePositionLinearApproximation> Points;
	SplineComp->BuildLinearApproximation(
		Points,
		[&](double S)
		{
			return (LaneIndex == MetaRoad::ZeroLaneIndex ? 0 : Section.EvalLaneROffset(LaneIndex, S, 1.0)) + SplineComp->EvalROffset(S);
		},
		StartS, EndS, NumPointPerSegmaent, NumPointPerSection, ESplineCoordinateSpace::World);

	if (!FMath::IsNearlyEqual(S0, StartS) || !FMath::IsNearlyEqual(S1, EndS))
	{
		TrimPoints(SplineComp->SplineCurves.ReparamTable.Eval(S0, 0.0f), SplineComp->SplineCurves.ReparamTable.Eval(S1, 0.0f), Points);
	}

	for (int32 StepIdx = 1; StepIdx < Points.Num(); StepIdx++)
	{
		if (StepIdx % 2)
		{
			PDI->DrawTranslucentLine(Points[StepIdx - 1].Position, Points[StepIdx].Position, Color1, DepthPriorityGroup, Thickness, DepthBias, bScreenSpace);
		}
		else
		{
			PDI->DrawTranslucentLine(Points[StepIdx - 1].Position, Points[StepIdx].Position, Color2, DepthPriorityGroup, Thickness, DepthBias, bScreenSpace);
		}
	}
}

void DrawLaneBorder(FPrimitiveDrawInterface* PDI, const URoadSplineComponent* SplineComp, int SectionIndex, int LaneIndex, const FColor& Color1, const FColor& Color2, uint8 DepthPriorityGroup, float Thickness, float DepthBias, bool bScreenSpace)
{
	const FRoadLaneSection& Section = SplineComp->GetLaneSection(SectionIndex);
	DrawLaneBorder(PDI, SplineComp, SectionIndex, LaneIndex, Section.SOffset, Section.SOffsetEnd_Cached, Color1, Color2, DepthPriorityGroup, Thickness, DepthBias, bScreenSpace);
}

void DrawAttributeAnchorBorder(FPrimitiveDrawInterface* PDI, const URoadSplineComponent* SplineComp, int SectionIndex, int LaneIndex, const FRoadLaneAttribute& Attribute, double S0, double S1, const FColor& Color1, const FColor& Color2, uint8 DepthPriorityGroup, float Thickness, float DepthBias, bool bScreenSpace)
{
	const auto& Section = SplineComp->GetLaneSection(SectionIndex);

	double StartS, EndS;
	if (LaneIndex == MetaRoad::ZeroLaneIndex)
	{
		StartS = Section.SOffset;
		EndS = Section.SOffsetEnd_Cached;
	}
	else
	{
		auto& Lane = Section.GetLaneByIndex(LaneIndex);
		StartS = Lane.GetStartOffset();
		EndS = Lane.GetEndOffset();
	}

	const int NumPointPerSegmaent = GetDefault<UMetaRoadSettings>()->NumPointPerSegmaent;
	const int NumPointPerSection = GetDefault<UMetaRoadSettings>()->NumPointPerSection;

	TInstancedStruct<FRoadLaneAttributeValue> TempAttribute;

	TArray<FSplinePositionLinearApproximation> Points;
	SplineComp->BuildLinearApproximation(
		Points,
		[&](double S)
		{
			Attribute.Evaluate(S - StartS, TempAttribute);
			return SplineComp->EvalAttributeAnchorROffset(SectionIndex, LaneIndex, S, TempAttribute.Get());
		},
		StartS, EndS, NumPointPerSegmaent, NumPointPerSection, ESplineCoordinateSpace::World);

	if (!FMath::IsNearlyEqual(S0, StartS) || !FMath::IsNearlyEqual(S1, EndS))
	{
		TrimPoints(SplineComp->SplineCurves.ReparamTable.Eval(S0, 0.0f), SplineComp->SplineCurves.ReparamTable.Eval(S1, 0.0f), Points);
	}

	for (int32 StepIdx = 1; StepIdx < Points.Num(); StepIdx++)
	{
		if (StepIdx % 2)
		{
			PDI->DrawTranslucentLine(Points[StepIdx - 1].Position, Points[StepIdx].Position, Color1, DepthPriorityGroup, Thickness, DepthBias, bScreenSpace);
		}
		else
		{
			PDI->DrawTranslucentLine(Points[StepIdx - 1].Position, Points[StepIdx].Position, Color2, DepthPriorityGroup, Thickness, DepthBias, bScreenSpace);
		}
	}
}

void DrawSpline(FPrimitiveDrawInterface* PDI, const URoadSplineComponent* SplineComp, double S0, double S1, const FColor& Color, uint8 DepthPriorityGroup, float Thickness, float DepthBias, bool bScreenSpace)
{
	const int NumPointPerSegmaent = GetDefault<UMetaRoadSettings>()->NumPointPerSegmaent;
	const int NumPointPerSection = GetDefault<UMetaRoadSettings>()->NumPointPerSection;

	TArray<FSplinePositionLinearApproximation> Points;
	SplineComp->BuildLinearApproximation(
		Points,
		[&](double S)
		{
			return 0;
		},
		S0, S1, NumPointPerSegmaent, NumPointPerSection, ESplineCoordinateSpace::World);

	for (int32 StepIdx = 1; StepIdx < Points.Num(); StepIdx++)
	{
		PDI->DrawLine(Points[StepIdx - 1].Position, Points[StepIdx].Position, Color, DepthPriorityGroup, Thickness, DepthBias, bScreenSpace);
	}
}

void DrawCrossSpline(FPrimitiveDrawInterface* PDI, const URoadSplineComponent* Spline, float SplineKey, const FColor& Color, uint8 DepthPriorityGroup, float Thickness, float DepthBias, bool bScreenSpace)
{
	int SectionIndex = Spline->FindRoadSectionOnSplineKey(SplineKey);

	if (SectionIndex == INDEX_NONE)
	{
		return;
	}

	int LeftSectionIndex = Spline->GetRoadLayout().FindSideSection(SectionIndex, ERoadLaneSectionSide::Left);
	int RightSectionIndex = Spline->GetRoadLayout().FindSideSection(SectionIndex, ERoadLaneSectionSide::Right);

	if (LeftSectionIndex == INDEX_NONE)
	{
		LeftSectionIndex = 0;
	}

	if (RightSectionIndex == INDEX_NONE)
	{
		RightSectionIndex = 0;
	}

	const float SOffset = Spline->GetDistanceAlongSplineAtSplineInputKey(SplineKey);
	const auto LeftLoc = Spline->EvalLanePoistion(LeftSectionIndex, -Spline->GetLaneSection(LeftSectionIndex).Left.Num(), SOffset, 1.0, ESplineCoordinateSpace::World);
	const auto RightLoc = Spline->EvalLanePoistion(RightSectionIndex, +Spline->GetLaneSection(RightSectionIndex).Right.Num(), SOffset, 1.0, ESplineCoordinateSpace::World);

	PDI->DrawLine(LeftLoc, RightLoc, Color, DepthPriorityGroup, Thickness, DepthBias, bScreenSpace);
}

void DrawMagnetizedSegment(FPrimitiveDrawInterface* PDI, const FSceneView* View, const TArray<FVector>& WorldPoints, uint8 DepthPriorityGroup, FColor Color)
{
	if (!PDI || WorldPoints.Num() < 2)
	{
		return;
	}

	constexpr float  Thickness = 3.0f;  // screen-space px — visibly thicker than the normal segment line
	constexpr double DashFrac  = 0.03;  // perspective dash fraction, matching the road/spline dotted lines

	// Perspective-scaled dash size from the polyline endpoints (short enough that end-to-end perspective drift
	// is irrelevant, exactly as the CIM_Constant branch of the spline visualizers computes it).
	double DashSize = 0.0;
	if (View)
	{
		const double W0 = View->WorldToScreen(WorldPoints[0]).W;
		const double W1 = View->WorldToScreen(WorldPoints.Last()).W;
		if (W0 > 10.0 || W1 > 10.0)
		{
			DashSize = FMath::Max(W0, W1) * DashFrac;
		}
	}

	if (DashSize <= 0.0)
	{
		// No usable perspective (ortho / behind camera): solid thick line so the segment is still marked.
		for (int32 i = 0; i + 1 < WorldPoints.Num(); ++i)
		{
			PDI->DrawLine(WorldPoints[i], WorldPoints[i + 1], Color, DepthPriorityGroup, Thickness, 0.0f, true);
		}
		return;
	}

	// Dash continuously along the whole polyline: one cycle is DashSize "on" + DashSize "off". CyclePos carries
	// across vertices so the pattern doesn't restart at every bend.
	double CyclePos = 0.0;
	for (int32 i = 0; i + 1 < WorldPoints.Num(); ++i)
	{
		FVector A = WorldPoints[i];
		const FVector B = WorldPoints[i + 1];
		double SegLen = FVector::Dist(A, B);
		if (SegLen <= KINDA_SMALL_NUMBER)
		{
			continue;
		}
		const FVector Dir = (B - A) / SegLen;
		while (SegLen > 0.0)
		{
			const bool bOn = (CyclePos < DashSize);
			const double CycleRemaining = (bOn ? DashSize : 2.0 * DashSize) - CyclePos;
			const double Step = FMath::Min(CycleRemaining, SegLen);
			const FVector Next = A + Dir * Step;
			if (bOn)
			{
				PDI->DrawLine(A, Next, Color, DepthPriorityGroup, Thickness, 0.0f, true);
			}
			A = Next;
			SegLen -= Step;
			CyclePos += Step;
			if (CyclePos >= 2.0 * DashSize - KINDA_SMALL_NUMBER)
			{
				CyclePos = 0.0;
			}
		}
	}
}

FLinearColor HSVMul(const FLinearColor& Color, float Saturation, float Brightness)
{
	auto HSV = Color.LinearRGBToHSV();
	HSV.G *= Saturation;
	HSV.B *= Brightness;
	return HSV.HSVToLinearRGB();
}

void DrawDisc(class FPrimitiveDrawInterface* PDI, const FVector& Base, const FVector& XAxis, const FVector& YAxis, FColor Color, double Radius, int32 NumSides, const FMaterialRenderProxy* MaterialRenderProxy, uint8 DepthPriority)
{
	check(NumSides >= 3);

	const float	AngleDelta = 2.0f * UE_PI / NumSides;

	FVector2D TC = FVector2D(0.0f, 0.0f);
	float TCStep = 1.0f / NumSides;

	FVector ZAxis = (XAxis) ^ YAxis;

	FDynamicMeshBuilder MeshBuilder(PDI->View->GetFeatureLevel());

	//Compute vertices for base circle.
	for (int32 SideIndex = 0; SideIndex < NumSides; SideIndex++)
	{
		const FVector Vertex = Base + (XAxis * FMath::Cos(AngleDelta * (SideIndex)) + YAxis * FMath::Sin(AngleDelta * (SideIndex))) * Radius;

		FDynamicMeshVertex MeshVertex;
		MeshVertex.Position = (FVector3f)Vertex;
		MeshVertex.Color = Color;


		FVector Normal = ZAxis;// Vertex - Base;
		Normal.Normalize();

		MeshVertex.TextureCoordinate[0] = FVector2f(TC);
		MeshVertex.TextureCoordinate[0].X += TCStep * SideIndex;

		MeshVertex.SetTangents(
			(FVector3f)-ZAxis,
			FVector3f((-ZAxis) ^ Normal),
			(FVector3f)Normal
		);


		MeshBuilder.AddVertex(MeshVertex); //Add bottom vertex
	}

	//Add top/bottom triangles, in the style of a fan.
	for (int32 SideIndex = 0; SideIndex < NumSides - 1; SideIndex++)
	{
		int32 V0 = 0;
		int32 V1 = SideIndex;
		int32 V2 = (SideIndex + 1);

		MeshBuilder.AddTriangle(V0, V1, V2);
		MeshBuilder.AddTriangle(V0, V2, V1);
	}

	MeshBuilder.Draw(PDI, FMatrix::Identity, MaterialRenderProxy, DepthPriority, false, false);
}

void DrawScreenSizedDisc(FPrimitiveDrawInterface* PDI, const FSceneView* View, const FVector& Base, FColor Color, float PixelRadius, double FallbackWorldRadius, int32 NumSides, const FMaterialRenderProxy* MaterialRenderProxy, uint8 DepthPriority)
{
	double Radius = FallbackWorldRadius;
	// Fallback orientation: horizontal disc.
	FVector XAxis = FVector::ForwardVector;
	FVector YAxis = FVector::RightVector;

	if (View)
	{
		const FMatrix& Proj = MetaRoad::ViewCompat::GetViewToClip(View->ViewMatrices);
		const double W = View->WorldToScreen(Base).W;
		if (View->UnscaledViewRect.Width() > 0 && !FMath::IsNearlyZero(Proj.M[0][0]) && W > 0.0)
		{
			// World units per pixel at Base: NDC.x = dx * Proj[0][0] / W; pixels = NDC.x * Width / 2.
			const double UnitsPerPixel = W * 2.0 / (View->UnscaledViewRect.Width() * Proj.M[0][0]);
			Radius = PixelRadius * UnitsPerPixel;

			// Billboard: camera right/up in world space (world-to-view rotation columns).
			const FMatrix& ViewMatrix = MetaRoad::ViewCompat::GetWorldToView(View->ViewMatrices);
			XAxis = ViewMatrix.GetColumn(0);
			YAxis = ViewMatrix.GetColumn(1);
		}
	}

	// Qualified: the engine declares a global ::DrawDisc (SceneManagement.h) that is
	// otherwise ambiguous with ours from inside this namespace.
	DrawUtils::DrawDisc(PDI, Base, XAxis, YAxis, Color, Radius, NumSides, MaterialRenderProxy, DepthPriority);
}



} // DrawUtils

#endif