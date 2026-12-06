/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "LaneProxy.h"

#include "Components/RoadSplineComponent.h"
#include "MetaRoadSettings.h"
#include "MetaRoadEditorSettings.h"
#include "Attributes/RoadLaneAttributeZone.h" // FRoadLaneZoneSpan + BuildRoadLaneZoneSpans (schematic zone colouring)
#include "RoadSceneProxy.h"
#include "SceneInterface.h"
#include "EngineGlobals.h"
#include "RenderingThread.h"
#include "RenderResource.h"
#include "VertexFactory.h"
#include "LocalVertexFactory.h"
#include "PrimitiveViewRelevance.h"
#include "PrimitiveSceneProxy.h"
#include "Engine/Engine.h"
#include "MaterialShared.h"
#include "Materials/Material.h"
#include "UObject/UObjectHash.h"
#include "UObject/UObjectIterator.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "ConstrainedDelaunay2.h"
#include "Polygon2.h"
#include "LoopFillMesh.h"             // MetaRoad::BuildLoopFillMeshLocal (shared closed-loop Delaunay fill)
#include "DynamicMesh/DynamicMesh3.h"
#include "Styling/StyleColors.h"

using namespace UE::Geometry;
using namespace MetaRoad;

static const FColor GetSplineColor()
{
	return FStyleColors::AccentPink.GetSpecifiedColor().ToFColor(true);
}

static bool BuildRoadMesh(const TArray<FSplinePositionLinearApproximation>& Side1, const TArray<FSplinePositionLinearApproximation>& Side2, FConstrainedDelaunay2d::EFillRule FillRule, const URoadSplineComponent* Component, int LaneIndex, const FRoadLaneSection& LaneSection, FDynamicMesh3& OutMesh)
{
	check(Side1.Num() == Side2.Num());

	const int N = Side1.Num();
	const double LaneDefWidth = MetaRoad::DefaultRoadLaneWidth * 0.8;

	for (int i = 0; i < N; ++i)
	{
		const FRoadLane& Lane = LaneSection.GetLaneByIndex(LaneIndex);
		const double S = Component->GetDistanceAlongSplineAtSplineInputKey(Side1[i].SplineParam);
		const double Width = Lane.Width.Eval(S - LaneSection.SOffset);
		const bool bIsRever = ((LaneIndex < 0) ^ (Lane.Direction == ERoadLaneDirection::Invert) ^ (Component->RoadLayout.Direction == ERoadDirection::LeftHand));
		FVertexInfo Vertex{};
		Vertex.Position = Side1[i].Position;
		Vertex.UV = FVector2f(0 - Width / LaneDefWidth / 2 + 0.5, S / LaneDefWidth * (bIsRever ? -1 : 1));
		Vertex.Color = FVector3f(0.0);
		Vertex.bHaveC = true;
		Vertex.bHaveUV = true;
		OutMesh.AppendVertex(Vertex);
	}

	for (int i = 0; i < N; ++i)
	{
		const FRoadLane& Lane = LaneSection.GetLaneByIndex(LaneIndex);
		const double S = Component->GetDistanceAlongSplineAtSplineInputKey(Side2[i].SplineParam);
		const double Width = Lane.Width.Eval(S - LaneSection.SOffset);
		const bool bIsRever = ((LaneIndex < 0) ^ (Lane.Direction == ERoadLaneDirection::Invert) ^ (Component->RoadLayout.Direction == ERoadDirection::LeftHand));
		FVertexInfo Vertex{};
		Vertex.Position = Side2[i].Position;
		Vertex.UV = FVector2f(Width / LaneDefWidth - Width / LaneDefWidth / 2  + 0.5, S / LaneDefWidth * (bIsRever ? -1 : 1));
		Vertex.Color = FVector3f(0.0);
		Vertex.bHaveC = true;
		Vertex.bHaveUV = true;
		OutMesh.AppendVertex(Vertex);
	}

	for (int i = 0; i < N - 1; ++i)
	{
		OutMesh.AppendTriangle({ i, i + 1, i + N });
		OutMesh.AppendTriangle({ i + N , i + 1, i + 1 + N });
	}

	return true;
}

static void ConvertSplineToPolyLine(const USplineComponent* SplineComp, TArray<FVector>& OutPoints)
{
	const FInterpCurveVector& SplineInfo = SplineComp->GetSplinePointsPosition();
	const int32 NumPoints = SplineInfo.Points.Num();
	const int32 NumSegments = SplineInfo.bIsLooped ? NumPoints : NumPoints - 1;

	OutPoints.Add(SplineComp->GetLocationAtSplineInputKey(0.0, ESplineCoordinateSpace::Local));

	for (int32 KeyIdx = 0; KeyIdx < NumSegments + 1; KeyIdx++)
	{
		// If not the first keypoint, draw a line to the previous keypoint.
		if (KeyIdx > 0)
		{
			const int32 EndIdx = KeyIdx - 1;

			// Then draw a line for each substep.
			constexpr int32 NumSteps = 20;

			for (int32 StepIdx = 1; StepIdx <= NumSteps; StepIdx++)
			{
				const float StepRatio = StepIdx / static_cast<float>(NumSteps);
				const float Key = EndIdx + StepRatio;
				const FVector NewPos = SplineComp->GetLocationAtSplineInputKey(Key, ESplineCoordinateSpace::Local);
				OutPoints.Add(NewPos);
			}
		}
	}
}


/** Zone editor material per zone-type NAME, cached for one MakeLaneProxysFromSpline pass: GetEditorMaterial()
 *  re-stamps the MID's BaseColor on every call, and with zone spans it would now be called once per span per
 *  lane per section. */
static FMaterialRenderProxy* ResolveLaneMaterial(FRoadZoneType ZoneType, TMap<FName, FMaterialRenderProxy*>& Cache)
{
	if (FMaterialRenderProxy** Found = Cache.Find(ZoneType.GetName()))
	{
		return *Found;
	}

	UMaterialInterface* Material = GetDefault<UMetaRoadEditorSettings>()->GetEditorLaneMatrtial(ZoneType);
	check(Material);
	FMaterialRenderProxy* Proxy = Material->GetRenderProxy();
	check(Proxy);

	Cache.Add(ZoneType.GetName(), Proxy);
	return Proxy;
}

/**
 * Fill LaneProxy.ZoneSections from the lane's RoadZone attribute, or leave it EMPTY when the lane has none
 * (then a single whole-buffer batch is emitted, exactly as before).
 *
 * BuildRoadMesh appends 2 triangles per quad in S order, so quad i owns indices [6i, 6i+6). The sections are a
 * TOTAL partition of the index buffer: the stretch before the first attribute key gets the lane's own material,
 * because a span starts AT its key (BuildRoadLaneZoneSpans) and S before the first span means "the lane's zone".
 *
 * The zone is resolved at each quad's MIDPOINT, never at a rung: BuildLinearApproximation converts S -> param
 * and this converts back, both through the piecewise-linear ReparamTable, so the round trip is not exact — and
 * FindRoadLaneZoneSpan is half-open [S0, S1), so a boundary rung landing one ULP low would resolve into the
 * previous span.
 */
static void BuildZoneSections(FLaneProxy& LaneProxy, const URoadSplineComponent* Component, const FRoadLane& Lane,
	const TArray<FSplinePositionLinearApproximation>& Points, const FDynamicMesh3& Mesh, TMap<FName, FMaterialRenderProxy*>& MaterialCache)
{
	TArray<MetaRoad::FRoadLaneZoneSpan> ZoneSpans;
	MetaRoad::BuildRoadLaneZoneSpans(Lane, Lane.GetStartOffset(), Lane.GetEndOffset(), ZoneSpans);
	if (ZoneSpans.IsEmpty())
	{
		return;
	}

	const int32 NumRungs = Points.Num();
	const int32 NumQuads = NumRungs - 1;
	if (NumQuads < 1)
	{
		return;
	}

	// The [6i, 6i+6) mapping relies on the mesh being freshly built and never edited, which is also what the
	// vertex flattening below already assumes (it uses raw Triangle.A/B/C as MeshVertices indices).
	checkSlow(Mesh.IsCompactT() && Mesh.TriangleCount() == 2 * NumQuads);

	TArray<double> RungS;
	RungS.SetNumUninitialized(NumRungs);
	for (int32 i = 0; i < NumRungs; ++i)
	{
		RungS[i] = Component->GetDistanceAlongSplineAtSplineInputKey(Points[i].SplineParam);
	}

	FMaterialRenderProxy* const LaneMaterial = ResolveLaneMaterial(Lane.GetType(), MaterialCache);

	for (int32 Quad = 0; Quad < NumQuads; ++Quad)
	{
		const double MidS = (RungS[Quad] + RungS[Quad + 1]) * 0.5;
		const int32 SpanIndex = MetaRoad::FindRoadLaneZoneSpan(ZoneSpans, MidS);

		FMaterialRenderProxy* QuadMaterial = LaneMaterial;
		if (SpanIndex != INDEX_NONE)
		{
			// From the RESOLVED zone, not the key's raw value: ApplyRoadZoneOverride deliberately keeps the
			// lane's own ZoneType when the key leaves it unset, and unset is a normal authoring state.
			if (const FRoadZone* SpanZone = ZoneSpans[SpanIndex].Zone.GetPtr<FRoadZone>())
			{
				QuadMaterial = ResolveLaneMaterial(SpanZone->ZoneType, MaterialCache);
			}
		}

		if (LaneProxy.ZoneSections.Num() && LaneProxy.ZoneSections.Last().Material == QuadMaterial)
		{
			LaneProxy.ZoneSections.Last().NumIndices += 6;
		}
		else
		{
			LaneProxy.ZoneSections.Add({ (uint32)(6 * Quad), 6u, QuadMaterial });
		}
	}

	// A single run of the LANE's own material is exactly the no-attribute path — drop the sections and let the
	// whole-buffer batch handle it. Only when it IS the lane material: a key covering the whole lane with a
	// different zone type also yields one run, and discarding that one would silently lose the override.
	if (LaneProxy.ZoneSections.Num() == 1 && LaneProxy.ZoneSections[0].Material == LaneMaterial)
	{
		LaneProxy.ZoneSections.Reset();
	}
}

static TSharedPtr<FLaneProxy> MakeLaneProxy(TArray<FSplinePositionLinearApproximation>& PrevPoints, const URoadSplineComponent* Component, int SectionIndex, int LaneIndex, double S0, double S1, bool bDrawStartCap, bool bDrawEndCap, ERHIFeatureLevel::Type FeatureLevel, const TArray<double>& AdditionalS, TMap<FName, FMaterialRenderProxy*>& MaterialCache)
{
	const int NumPointPerSegmaent = GetDefault<UMetaRoadSettings>()->NumPointPerSegmaent;
	const int NumPointPerSection = GetDefault<UMetaRoadSettings>()->NumPointPerSection;

	auto& Section = Component->GetLaneSection(SectionIndex);
	auto& Lane = Section.GetLaneByIndex(LaneIndex);

	if ((S1 - S0) < KINDA_SMALL_NUMBER)
	{
		return {};
	}

	auto LaneProxy = MakeShared< FLaneProxy>(SectionIndex, LaneIndex, FeatureLevel);

	TArray<FSplinePositionLinearApproximation> Points;
	Component->BuildLinearApproximation(Points, [&](double S)
	{
		return Section.EvalLaneROffset(LaneIndex, S) + Component->EvalROffset(S);
	}, S0, S1, NumPointPerSegmaent, NumPointPerSection, ESplineCoordinateSpace::Local, AdditionalS);

	check(Points.Num());

	LaneProxy->LanePoints.Reserve(Points.Num() + 2);

	if (bDrawStartCap)
	{
		LaneProxy->LanePoints.Add(PrevPoints[0].Position);
	}
	for (const auto& Pt : Points)
	{
		LaneProxy->LanePoints.Add(Pt.Position);
	}
	if (bDrawEndCap)
	{
		LaneProxy->LanePoints.Add(PrevPoints.Last().Position);
	}

	FDynamicMesh3 Mesh(false /*bWantNormals*/, true /* bWantColors*/, true /*bWantUVs*/, false /*bWantTriGroups*/);
	if (BuildRoadMesh(PrevPoints, Points, LaneIndex >= 0 ? FConstrainedDelaunay2d::EFillRule::Positive : FConstrainedDelaunay2d::EFillRule::Negative, Component, LaneIndex, Section, Mesh))
	{
		LaneProxy->Material = ResolveLaneMaterial(Lane.GetType(), MaterialCache);

		BuildZoneSections(*LaneProxy, Component, Lane, Points, Mesh, MaterialCache);

		TArray<FDynamicMeshVertex> MeshVertices;
		TArray<uint32> MeshIndices;

		MeshVertices.Reserve(Mesh.VertexCount());
		MeshIndices.Reserve(3 * Mesh.TriangleCount());
		for (int VertexIndex : Mesh.VertexIndicesItr())
		{
			FVertexInfo VertexInfo;
			const bool bWantColors = true;
			const bool bWantNormals = false;
			const bool bWantUVs = true;
			Mesh.GetVertex(VertexIndex, VertexInfo, bWantNormals, bWantColors, bWantUVs);

			const FVector3f LocalSpacePosition = FVector3f(VertexInfo.Position);
			FDynamicMeshVertex MeshVertex(LocalSpacePosition);

			MeshVertex.Color = FColor(255, 255, 255, 255);
			MeshVertex.TextureCoordinate[0] = VertexInfo.UV;
			MeshVertices.Add(MeshVertex);
		}
		for (FIndex3i Triangle : Mesh.TrianglesItr())
		{
			MeshIndices.Append({ (uint32)Triangle.A, (uint32)Triangle.B, (uint32)Triangle.C });
		}
		LaneProxy->InitMesh(MeshVertices, MeshIndices);
	}

	PrevPoints = MoveTemp(Points);

	return LaneProxy;
};

static bool HasLeftSide(ERoadLaneSectionSide Side)
{
	return Side == ERoadLaneSectionSide::Both || Side == ERoadLaneSectionSide::Left;
}

static bool HasRightSide(ERoadLaneSectionSide Side)
{
	return Side == ERoadLaneSectionSide::Both || Side == ERoadLaneSectionSide::Right;
}

// ---------------------------------------------------------------------------------------------------------------------------------------------

void FLaneProxy::InitMesh(TArray<FDynamicMeshVertex>& Vertices, TArray<uint32>& Indices)
{
	if (Indices.Num() > 3)
	{
		IndexBuffer.Indices = Indices;
		VertexBuffers.InitFromDynamicVertex(&VertexFactory, Vertices);
		BeginInitResource(&VertexBuffers.PositionVertexBuffer);
		BeginInitResource(&VertexBuffers.StaticMeshVertexBuffer);
		BeginInitResource(&VertexBuffers.ColorVertexBuffer);
		BeginInitResource(&VertexFactory);
		BeginInitResource(&IndexBuffer);
	}
}

void FLaneProxy::ReleaseResources()
{
	VertexBuffers.PositionVertexBuffer.ReleaseResource();
	VertexBuffers.StaticMeshVertexBuffer.ReleaseResource();
	VertexBuffers.ColorVertexBuffer.ReleaseResource();
	VertexFactory.ReleaseResource();
	IndexBuffer.ReleaseResource();
}

void FLaneProxy::EmitMeshBatches(const class FPrimitiveSceneProxy& SceneProxy, FMeshElementCollector& Collector, int32 ViewIndex, uint8 DepthPriority,
	TFunctionRef<const FMaterialRenderProxy* (const FMaterialRenderProxy*)> StyleMaterial) const
{
	if (IndexBuffer.Indices.Num() <= 3)
	{
		return;
	}

	// ONE uniform buffer for the whole lane, shared by every zone batch: they differ only in the index range
	// and the material, never in transform or bounds.
	FDynamicPrimitiveUniformBuffer& DynamicPrimitiveUniformBuffer = Collector.AllocateOneFrameResource<FDynamicPrimitiveUniformBuffer>();
	{
		bool bHasPrecomputedVolumetricLightmap;
		FMatrix PreviousLocalToWorld;
		int32 SingleCaptureIndex;
		bool bOutputVelocity;
		SceneProxy.GetScene().GetPrimitiveUniformShaderParameters_RenderThread(SceneProxy.GetPrimitiveSceneInfo(), bHasPrecomputedVolumetricLightmap, PreviousLocalToWorld, SingleCaptureIndex, bOutputVelocity);
		DynamicPrimitiveUniformBuffer.Set(Collector.GetRHICommandList(), SceneProxy.GetLocalToWorld(), PreviousLocalToWorld, SceneProxy.GetBounds(), SceneProxy.GetLocalBounds(), SceneProxy.GetLocalBounds(), true, bHasPrecomputedVolumetricLightmap, bOutputVelocity, SceneProxy.GetCustomPrimitiveData());
	}

	auto Emit = [&](uint32 FirstIndex, uint32 NumIndices, FMaterialRenderProxy* NaturalMaterial)
	{
		if (NumIndices < 3)
		{
			return;
		}

		FMeshBatch& MeshBatch = Collector.AllocateMesh();
		MeshBatch.MaterialRenderProxy = StyleMaterial(NaturalMaterial);
		MeshBatch.VertexFactory = &VertexFactory;
		MeshBatch.ReverseCulling = SceneProxy.IsLocalToWorldDeterminantNegative();
		MeshBatch.Type = PT_TriangleList;
		MeshBatch.DepthPriorityGroup = DepthPriority;
		MeshBatch.bCanApplyViewModeOverrides = false;

		// Every zone batch carries the SAME lane hit proxy, so a click on any sub-range selects the lane.
		if (HitProxy.IsValid())
		{
			MeshBatch.BatchHitProxyId = HitProxy->Id;
		}

		FMeshBatchElement& BatchElement = MeshBatch.Elements[0];
		BatchElement.IndexBuffer = &IndexBuffer;
		BatchElement.FirstIndex = FirstIndex;
		BatchElement.NumPrimitives = NumIndices / 3;
		BatchElement.MinVertexIndex = 0;
		BatchElement.MaxVertexIndex = VertexBuffers.PositionVertexBuffer.GetNumVertices() - 1;
		BatchElement.PrimitiveUniformBufferResource = &DynamicPrimitiveUniformBuffer.UniformBuffer;

		Collector.AddMesh(ViewIndex, MeshBatch);
	};

	if (ZoneSections.IsEmpty())
	{
		Emit(0, (uint32)IndexBuffer.Indices.Num(), Material);
		return;
	}

	for (const FZoneSection& Section : ZoneSections)
	{
		Emit(Section.FirstIndex, Section.NumIndices, Section.Material);
	}
}

void FLaneProxy::DrawLines(const FMatrix& LocalToWorld, FPrimitiveDrawInterface* PDI, bool bIsSelected) const
{
//#if WITH_EDITOR
	PDI->SetHitProxy(HitProxy);
//#endif
	for (int i = 0; i < LanePoints.Num() - 1; ++i)
	{
		PDI->DrawLine(
			LocalToWorld.TransformPosition(LanePoints[i]),
			LocalToWorld.TransformPosition(LanePoints[i + 1]),
			bIsSelected ? FStyleColors::AccentOrange.GetSpecifiedColor() : LineColor,
			SDPG_Foreground, 
			0.0f,
			0.0,//bIsSelected ? 0.0f : 0.1f, 
			false);
	}
//#if WITH_EDITOR
	PDI->SetHitProxy(nullptr);
//#endif
}

//#if WITH_EDITOR
HRoadSplineVisProxy* FLaneProxy::CreateHitProxy(const URoadSplineComponent* Component)
{
	HitProxy = new HRoadLaneVisProxy(Component, SectionIndex, LaneIndex);
	return HitProxy;	
}
//#endif

TArray<TSharedPtr<FLaneProxy>> FLaneProxy::MakeLaneProxysFromSpline(URoadSplineComponent* Component, ERHIFeatureLevel::Type FeatureLevel)
{
	const static auto SplineColor = GetSplineColor();
	const int NumPointPerSegmaent = GetDefault<UMetaRoadSettings>()->NumPointPerSegmaent;
	const int NumPointPerSection = GetDefault<UMetaRoadSettings>()->NumPointPerSection;

	TArray<TSharedPtr<FLaneProxy>> LanesProxy;
	TMap<FName, FMaterialRenderProxy*> MaterialCache;

	int PreLeftSectionIndex = -1;
	int PreRighSectionIndex = -1;

	for (int SectionIndex = 0; SectionIndex < Component->GetLaneSectionsNum(); ++SectionIndex)
	{
		auto& Section = Component->GetLaneSection(SectionIndex);

		const double S0 = Section.SOffset;
		const double S1 = Section.SOffsetEnd_Cached;
		if ((S1 - S0) < KINDA_SMALL_NUMBER)
		{
			continue;
		}

		ERoadLaneSectionSide NextSide = ERoadLaneSectionSide::Both;
		if (SectionIndex != Component->GetLaneSectionsNum() - 1)
		{
			NextSide = Component->GetLaneSection(SectionIndex + 1).Side;
		}

		// ===== RoadZone attribute: the S positions every lane of this section must sample at =====
		// BuildRoadMesh requires Side1.Num() == Side2.Num() and PrevPoints chains sideways from lane to lane,
		// so ONE list has to go into every BuildLinearApproximation of the section, the centre line included.
		// The lanes are resolved by repeating the loop's OWN predicate rather than via GetLeftRighLanes:
		// FindSideSection clamps to section 0 when nothing earlier has that side (MetaRoadTypes.cpp), while
		// this loop keeps -1 and draws nothing. Today the two agree; a second source of truth would drift.
		TArray<double> ZoneBoundaryS;
		{
			const int RightLanesSection = HasRightSide(Section.Side) ? SectionIndex : PreRighSectionIndex;
			const int LeftLanesSection = HasLeftSide(Section.Side) ? SectionIndex : PreLeftSectionIndex;

			auto CollectSide = [&](int LaneSectionIndex, bool bRight)
			{
				if (LaneSectionIndex < 0)
				{
					return; // side not drawn in this section
				}
				const auto& LaneSection = Component->GetLaneSection(LaneSectionIndex);
				const auto& Lanes = bRight ? LaneSection.Right : LaneSection.Left;
				for (const FRoadLane& Lane : Lanes)
				{
					// Rebased on the LANE, not on the section: a carried-over lane starts before this S0.
					TArray<MetaRoad::FRoadLaneZoneSpan> Spans;
					MetaRoad::BuildRoadLaneZoneSpans(Lane, Lane.GetStartOffset(), Lane.GetEndOffset(), Spans);
					for (const MetaRoad::FRoadLaneZoneSpan& Span : Spans)
					{
						if (Span.S0 > S0 && Span.S0 < S1)
						{
							ZoneBoundaryS.Add(Span.S0);
						}
					}
				}
			};

			CollectSide(RightLanesSection, true);
			CollectSide(LeftLanesSection, false);
			ZoneBoundaryS.Sort();
		}

		TArray<FSplinePositionLinearApproximation> PrevPoints;

		// Add center lane
		TArray<FSplinePositionLinearApproximation> CenterPoints;
		Component->BuildLinearApproximation(CenterPoints, [&](double S) { return Component->EvalROffset(S); }, S0, S1, NumPointPerSegmaent, NumPointPerSection, ESplineCoordinateSpace::Local, ZoneBoundaryS);
		FLaneProxy& LaneProxy = *LanesProxy.Add_GetRef(MakeShared< FLaneProxy>(SectionIndex, 0, FeatureLevel));
		LaneProxy.LanePoints.SetNum(CenterPoints.Num());
		LaneProxy.LineColor = SplineColor;
		for (int i = 0; i < CenterPoints.Num(); ++i) LaneProxy.LanePoints[i] = CenterPoints[i].Position;


		// Add right lanes
		PrevPoints = CenterPoints;
		if (HasRightSide(Section.Side))
		{
			for (int i = 0; i < Section.Right.Num(); ++i)
			{
				auto& Lane = Section.Right[i];
				if (auto NewProxy = MakeLaneProxy(PrevPoints, Component, SectionIndex, +i + 1, S0, S1, true, HasRightSide(NextSide), FeatureLevel, ZoneBoundaryS, MaterialCache))
				{
					LanesProxy.Add(MoveTemp(NewProxy));
				}
				else
				{
					break;
				}
			}
			PreRighSectionIndex = SectionIndex;
		}
		else if (PreRighSectionIndex >= 0)
		{
			for (int i = 0; i < Component->GetLaneSection(PreRighSectionIndex).Right.Num(); ++i)
			{
				if (auto NewProxy = MakeLaneProxy(PrevPoints, Component, PreRighSectionIndex, +i + 1, S0, S1, false, HasRightSide(NextSide), FeatureLevel, ZoneBoundaryS, MaterialCache))
				{
					LanesProxy.Add(MoveTemp(NewProxy));
				}
				else
				{
					break;
				}
			}
		}

		// Add left lanes
		PrevPoints = CenterPoints;
		if (HasLeftSide(Section.Side))
		{
			for (int i = 0; i < Section.Left.Num(); ++i)
			{
				auto& Lane = Section.Left[i];
				if (auto NewProxy = MakeLaneProxy(PrevPoints, Component, SectionIndex, -i - 1, S0, S1, true, HasLeftSide(NextSide), FeatureLevel, ZoneBoundaryS, MaterialCache))
				{
					LanesProxy.Add(MoveTemp(NewProxy));
				}
				else
				{
					break;
				}
			}
			PreLeftSectionIndex = SectionIndex;
		}
		else if (PreLeftSectionIndex >= 0)
		{
			for (int i = 0; i < Component->GetLaneSection(PreLeftSectionIndex).Left.Num(); ++i)
			{
				if (auto NewProxy = MakeLaneProxy(PrevPoints, Component, PreLeftSectionIndex, -i - 1, S0, S1, false, HasLeftSide(NextSide), FeatureLevel, ZoneBoundaryS, MaterialCache))
				{
					LanesProxy.Add(MoveTemp(NewProxy));
				}
				else
				{
					break;
				}
			}
		}
	}

	return LanesProxy;
}

TSharedPtr<FLaneProxy> FLaneProxy::MakeLoopProxyFromSpline(URoadSplineComponent* Component, ERHIFeatureLevel::Type FeatureLevel)
{
	const static auto SplineColor = GetSplineColor();

	struct FLaneProxyLoop : public FLaneProxy
	{
		FLaneProxyLoop(ERHIFeatureLevel::Type FeatureLevel)
			: FLaneProxy(INDEX_NONE, 0, FeatureLevel)
		{
		}
//#if WITH_EDITOR
		virtual HRoadSplineVisProxy* CreateHitProxy(const URoadSplineComponent* Component) override
		{
			// First-class loop proxy so the section visualizer can pick "the looped fill area" for selection.
			HitProxy = new HRoadLoopVisProxy(Component);
			return HitProxy;
		}
//#endif
	};

	auto LaneProxy = MakeShared< FLaneProxyLoop>(FeatureLevel);

	auto* LoopedRoadZone = Component->GetRoadLayout().LoopedRoadZone.GetPtr();
	UMaterialInterface* Material = GetDefault<UMetaRoadEditorSettings>()->GetEditorLaneMatrtial(LoopedRoadZone ? LoopedRoadZone->ZoneType : FRoadZoneType());
	check(Material);
	LaneProxy->Material = Material->GetRenderProxy();
	LaneProxy->LineColor = SplineColor;
	ConvertSplineToPolyLine(Component, LaneProxy->LanePoints);

	// LanePoints are already in the proxy's local space -> triangulate the fill via the shared local-space core
	// (same Delaunay + FillRule + vertex format the magnetic Mark/Sidewalk fills use).
	TArray<FDynamicMeshVertex> Verts;
	TArray<uint32> Indices;
	MetaRoad::BuildLoopFillMeshLocal(LaneProxy->LanePoints, Verts, Indices);

	LaneProxy->InitMesh(Verts, Indices);
	return MoveTemp(LaneProxy);
}