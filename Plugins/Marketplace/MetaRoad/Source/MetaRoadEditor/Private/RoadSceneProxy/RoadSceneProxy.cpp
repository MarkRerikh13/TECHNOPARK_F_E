/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "RoadSceneProxy.h"

#include "Components/RoadSplineComponent.h"
#include "MetaRoadSettings.h"
#include "MetaRoadEditorSettings.h"
#include "LaneProxy.h"
#include "Math/Color.h"
#include "EngineGlobals.h"
#include "RHI.h"
#include "RenderingThread.h"
#include "RenderResource.h"
#include "VertexFactory.h"
#include "LocalVertexFactory.h"
#include "PrimitiveViewRelevance.h"
#include "PrimitiveSceneProxy.h"
#include "Engine/Engine.h"
#include "MaterialShared.h"
#include "Materials/Material.h"
#include "Engine/CollisionProfile.h"
#include "Engine/World.h"
#include "SceneManagement.h"
#include "DynamicMeshBuilder.h"
#include "UObject/UObjectHash.h"
#include "UObject/UObjectIterator.h"
#include "StaticMeshResources.h"
#include "PrimitiveSceneProxyDesc.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "MetaRoadEditorModule.h"
#include "EditorMode/MetaRoadVisibilitySettings.h"   // bRoadAlwaysVisible (render-thread mirror)
#include "ConstrainedDelaunay2.h"
#include "Polygon2.h"
#include "DynamicMesh/DynamicMesh3.h"
#include "Materials/MaterialRenderProxy.h"
#include "SceneInterface.h"
#include "SceneView.h"
#include "Misc/EngineVersionComparison.h"
#include "Utils/ViewMatricesCompat.h"
#include "Utils/ViewLOD.h"            // MetaRoad::ViewLOD (MetaRoadEditor/Private/Utils) — distance/screen-size gate

using namespace UE::Geometry;


namespace MetaRoad
{

class FOpacityMaterialRenderProxy : public FMaterialRenderProxy
{
public:
	const FMaterialRenderProxy* const Parent;
	float Opacity;
	FName ParamName;

	FOpacityMaterialRenderProxy(const FMaterialRenderProxy* InParent, float InOpacity, FName InParamName = "Opacity")
		: FMaterialRenderProxy(InParent ? InParent->GetMaterialName() : TEXT("FOpacityMaterialRenderProxy"))
		, Parent(InParent)
		, Opacity(InOpacity)
		, ParamName(InParamName)
	{
	}

	const FMaterial* GetMaterialNoFallback(ERHIFeatureLevel::Type InFeatureLevel) const
	{
		return Parent->GetMaterialNoFallback(InFeatureLevel);
	}

	const FMaterialRenderProxy* GetFallback(ERHIFeatureLevel::Type InFeatureLevel) const
	{
		return Parent->GetFallback(InFeatureLevel);
	}

	bool GetParameterValue(EMaterialParameterType Type, const FHashedMaterialParameterInfo& ParameterInfo, FMaterialParameterValue& OutValue, const FMaterialRenderContext& Context) const
	{
		if (Type == EMaterialParameterType::Scalar && ParameterInfo.Name == ParamName)
		{
			OutValue = Opacity;
			return true;
		}
		else
		{
			return Parent->GetParameterValue(Type, ParameterInfo, OutValue, Context);
		}
	}
};

struct FTriProxy
{
	FTriProxy(const FTransform& Transform, ERHIFeatureLevel::Type InFeatureLevel)
		: LocalTransform(Transform.ToMatrixNoScale())
		, VertexFactory(InFeatureLevel, "FTriProxy")
	{
		static const float Width = 20;
		static const float Height = 20;

		TArray<FDynamicMeshVertex> Vertices;
		Vertices.SetNum(3);

		Vertices[0].Position = { 0.0 , -Height / 2.0, 0.0 };
		Vertices[1].Position = { 0.0 , +Height / 2.0, 0.0 };
		Vertices[2].Position = { Width + 0.0, 0.0, 0.0 };

		Vertices[0].Color = FColor::White;
		Vertices[1].Color = FColor::White;
		Vertices[2].Color = FColor::White;

		IndexBuffer.Indices = { 0, 1, 2 };
		VertexBuffers.InitFromDynamicVertex(&VertexFactory, Vertices);
		BeginInitResource(&VertexBuffers.PositionVertexBuffer);
		BeginInitResource(&VertexBuffers.StaticMeshVertexBuffer);
		BeginInitResource(&VertexBuffers.ColorVertexBuffer);
		BeginInitResource(&VertexFactory);
		BeginInitResource(&IndexBuffer);

		Material = GetDefault<UMetaRoadEditorSettings>()->SplineArrowMatrtial->GetRenderProxy();
	}

	virtual ~FTriProxy()
	{ 
		ReleaseResources(); 
	}

	virtual void ReleaseResources()
	{
		VertexBuffers.PositionVertexBuffer.ReleaseResource();
		VertexBuffers.StaticMeshVertexBuffer.ReleaseResource();
		VertexBuffers.ColorVertexBuffer.ReleaseResource();
		VertexFactory.ReleaseResource();
		IndexBuffer.ReleaseResource();
	}

	virtual FMeshBatch* GetDynamicMeshElements(const class FPrimitiveSceneProxy& SceneProxy, const FSceneView*& View, const FSceneViewFamily& ViewFamily, FPrimitiveDrawInterface* PDI, FMeshElementCollector& Collector) const
	{
		float ViewScale = static_cast<float>(View->WorldToScreen(SceneProxy.GetLocalToWorld().TransformPosition(LocalTransform.GetOrigin())).W * (4.0f / View->UnscaledViewRect.Width() / MetaRoad::ViewCompat::GetViewToClip(View->ViewMatrices).M[0][0]));
		ViewScale = FMath::Clamp(ViewScale, 1.f, 30.f);
		FMatrix MyLocalToWorld = (LocalTransform * SceneProxy.GetLocalToWorld()).ApplyScale(ViewScale);

		FDynamicPrimitiveUniformBuffer& DynamicPrimitiveUniformBuffer = Collector.AllocateOneFrameResource<FDynamicPrimitiveUniformBuffer>();
		{
			bool bHasPrecomputedVolumetricLightmap;
			FMatrix PreviousLocalToWorld;
			int32 SingleCaptureIndex;
			bool bOutputVelocity;
			SceneProxy.GetScene().GetPrimitiveUniformShaderParameters_RenderThread(SceneProxy.GetPrimitiveSceneInfo(), bHasPrecomputedVolumetricLightmap, PreviousLocalToWorld, SingleCaptureIndex, bOutputVelocity);
			DynamicPrimitiveUniformBuffer.Set(Collector.GetRHICommandList(), MyLocalToWorld, PreviousLocalToWorld, SceneProxy.GetBounds(), SceneProxy.GetLocalBounds(), SceneProxy.GetLocalBounds(), true, bHasPrecomputedVolumetricLightmap, bOutputVelocity, SceneProxy.GetCustomPrimitiveData());
		}

		FMeshBatch& MeshBatch = Collector.AllocateMesh();
		MeshBatch.MaterialRenderProxy = Material;
		MeshBatch.VertexFactory = &VertexFactory;
		MeshBatch.ReverseCulling = SceneProxy.IsLocalToWorldDeterminantNegative();
		MeshBatch.Type = PT_TriangleList;
		MeshBatch.DepthPriorityGroup = SDPG_World;//SDPG_Foreground;
		MeshBatch.bCanApplyViewModeOverrides = false;

		FMeshBatchElement& BatchElement = MeshBatch.Elements[0];
		BatchElement.IndexBuffer = &IndexBuffer;
		BatchElement.FirstIndex = 0;
		BatchElement.NumPrimitives = IndexBuffer.Indices.Num() / 3;
		BatchElement.MinVertexIndex = 0;
		BatchElement.MaxVertexIndex = VertexBuffers.PositionVertexBuffer.GetNumVertices() - 1;
		BatchElement.PrimitiveUniformBufferResource = &DynamicPrimitiveUniformBuffer.UniformBuffer;

		return &MeshBatch;
	}
	FMatrix LocalTransform;
	FStaticMeshVertexBuffers VertexBuffers;
	FDynamicMeshIndexBuffer32 IndexBuffer;
	FLocalVertexFactory VertexFactory;
	FMaterialRenderProxy* Material;
};

}

static FPrimitiveSceneProxyDesc MakeRoadSceneProxyDesc(const UPrimitiveComponent* Component)
{
	FPrimitiveSceneProxyDesc Desc(Component);
	// Always editor-visible at the desc level; actual show/hide is decided per-frame in
	// GetViewRelevance from editor-mode state + selection.
	Desc.bIsVisibleEditor = true;
	return Desc;
}

FRoadSplineSceneProxy::FRoadSplineSceneProxy(URoadSplineComponent* Component)
	: FPrimitiveSceneProxy(MakeRoadSceneProxyDesc(Component), NAME_None)
	, RoadSpline(Component)
{
	const UWorld* World = Component->GetWorld();
	// Only the main level-editor world applies the editor-mode / selection visibility restriction;
	// elsewhere (preview scenes, PIE, …) the spline always renders.
	bIsEditableLevelWorld = World && World->WorldType == EWorldType::Editor;

	bWantsSelectionOutline = false;
	
	LanesProxies = MetaRoad::FLaneProxy::MakeLaneProxysFromSpline(Component, GetScene().GetFeatureLevel());

	if (Component->IsClosedLoop() && Component->GetRoadLayout().LoopedRoadZone.IsValid())
	{
		LanesProxies.Add(MetaRoad::FLaneProxy::MakeLoopProxyFromSpline(Component, GetScene().GetFeatureLevel()));
	}

	//float Step = (Component->GetSplineLength() / SPLINE_DRAW_ARROW_STEP < 1.0) ? Component->GetSplineLength() / 2 : SPLINE_DRAW_ARROW_STEP;
	//if(Step < )

	for (auto& It : GetDefault<UMetaRoadSettings>()->RoadZoneTypes)
	{
#if UE_VERSION_NEWER_THAN_OR_EQUAL(5,7,0)
		MaterialRelevance |= It.Value.GetEditorMaterial()->GetRelevance_Concurrent(GetFeatureLevelShaderPlatform(GetScene().GetFeatureLevel()));
#else
		MaterialRelevance |= It.Value.GetEditorMaterial()->GetRelevance_Concurrent(GetScene().GetFeatureLevel());
#endif
	}

#if UE_VERSION_NEWER_THAN_OR_EQUAL(5,7,0)
	MaterialRelevance |= GetDefault<UMetaRoadEditorSettings>()->SplineArrowMatrtial->GetRelevance_Concurrent(GetFeatureLevelShaderPlatform(GetScene().GetFeatureLevel()));
	MaterialRelevance |= GetDefault<UMetaRoadEditorSettings>()->SelectedLaneMatrtial->GetRelevance_Concurrent(GetFeatureLevelShaderPlatform(GetScene().GetFeatureLevel()));
	MaterialRelevance |= GetDefault<UMetaRoadEditorSettings>()->EmptyLaneMatrtial->GetRelevance_Concurrent(GetFeatureLevelShaderPlatform(GetScene().GetFeatureLevel()));
	MaterialRelevance |= GetDefault<UMetaRoadEditorSettings>()->HiddenLaneMatrtial->GetRelevance_Concurrent(GetFeatureLevelShaderPlatform(GetScene().GetFeatureLevel()));
#else
	MaterialRelevance |= GetDefault<UMetaRoadEditorSettings>()->SplineArrowMatrtial->GetRelevance_Concurrent(GetScene().GetFeatureLevel());
	MaterialRelevance |= GetDefault<UMetaRoadEditorSettings>()->SelectedLaneMatrtial->GetRelevance_Concurrent(GetScene().GetFeatureLevel());
	MaterialRelevance |= GetDefault<UMetaRoadEditorSettings>()->EmptyLaneMatrtial->GetRelevance_Concurrent(GetScene().GetFeatureLevel());
	MaterialRelevance |= GetDefault<UMetaRoadEditorSettings>()->HiddenLaneMatrtial->GetRelevance_Concurrent(GetScene().GetFeatureLevel());
#endif

	/*
	static const int NumStep = 6;
	const float Step = Component->GetSplineLength() / NumStep;

	for (int i = 1; i < NumStep; ++i)
	{
		FTransform Transform = Component->GetTransformAtDistanceAlongSpline(i * Step, ESplineCoordinateSpace::Local);
		ArrawLines.Add({ Transform.GetLocation(), (Transform.GetRotation() * FQuat::MakeFromRotator(FRotator(0, +150, 0))).GetForwardVector() });
		ArrawLines.Add({ Transform.GetLocation(), (Transform.GetRotation() * FQuat::MakeFromRotator(FRotator(0, -150, 0))).GetForwardVector() });
	}
	*/

	TriProxy = MakeShared<MetaRoad::FTriProxy>(Component->GetTransformAtDistanceAlongSpline(0.0, ESplineCoordinateSpace::Local), GetScene().GetFeatureLevel());

	// See the header note: captured once so the per-frame selection swaps stay in the same
	// material generation as the verification list.
	HiddenLaneMaterialProxy = GetDefault<UMetaRoadEditorSettings>()->HiddenLaneMatrtial->GetRenderProxy();
	SelectedLaneMaterialProxy = GetDefault<UMetaRoadEditorSettings>()->SelectedLaneMatrtial->GetRenderProxy();
}

FRoadSplineSceneProxy::~FRoadSplineSceneProxy()
{
}

void FRoadSplineSceneProxy::GetDynamicMeshElements(const TArray<const FSceneView*>& Views, const FSceneViewFamily& ViewFamily, uint32 VisibilityMap, FMeshElementCollector& Collector) const
{
	const FMatrix& MyLocalToWorld = GetLocalToWorld();

	for (int32 ViewIndex = 0; ViewIndex < Views.Num(); ViewIndex++)
	{
		if (VisibilityMap & (1 << ViewIndex))
		{
			const FSceneView* View = Views[ViewIndex];
			FPrimitiveDrawInterface* PDI = Collector.GetPDI(ViewIndex);

			// Per-view, because two open viewports can legitimately want different levels in the same frame. Nothing
			// is cached back onto the proxy: this method is const and runs for several views at once.
			const bool bSimplified =
				MetaRoad::ViewLOD::ComputeLevel(View, GetBounds(), bIsEditableLevelWorld) != MetaRoad::ViewLOD::ELevel::Full;

			for (const auto& Lane : LanesProxies)
			{
				// In Preview, only the SELECTED (previewed) actors hide their filled lane polygons —
				// the generated preview mesh replaces them, and the boundary lines below stay. Unselected
				// roads have no preview mesh, so they keep their full schematic (fill + lines).
				const bool bHideLaneFill = FMetaRoadEditorModule::IsPreviewMode() && IsParentSelected();
				if (!bHideLaneFill)
				{
					// One batch per lane normally, several when the lane carries RoadZone spans — so the swap
					// below is a MATERIAL POLICY applied to each batch's own zone material, not a write into a
					// single returned batch. The three overriding cases ignore that material outright; only the
					// unselected-road fade has to wrap it, hence one wrapper per batch.
					Lane->EmitMeshBatches(*this, Collector, ViewIndex, GetDepthPriorityGroup(View),
						[&](const FMaterialRenderProxy* NaturalMaterial) -> const FMaterialRenderProxy*
						{
							check(NaturalMaterial);
							check(NaturalMaterial->GetMaterialInterface());

							// A spline that is not individually selected is dimmed while its actor is selected,
							// regardless of how many road splines the actor owns — so a single-spline AMetaRoad
							// highlights exactly like a multi-spline one.
							// Dim only in a "road editing" selection context: a selected non-spline component
							// (e.g. UMetaTrafficController) keeps the normal schematic readable.
							if (IsParentSelected() && !IsIndividuallySelected() && FMetaRoadEditorModule::IsRoadSelected())
							{
								return HiddenLaneMaterialProxy;
							}
							if (Lane->SectionIndex != INDEX_NONE && RoadSpline->IsLaneSelected(Lane->SectionIndex, Lane->LaneIndex))
							{
								return SelectedLaneMaterialProxy;
							}
							if (Lane->SectionIndex == INDEX_NONE && RoadSpline->IsLoopSelected())
							{
								// The looped fill area (SectionIndex == INDEX_NONE) highlighted when selected.
								return SelectedLaneMaterialProxy;
							}
							if (!IsParentSelected() && FMetaRoadEditorModule::IsAnyRoadSplineSelected())
							{
								auto UnselectedRoadMAterial = new MetaRoad::FOpacityMaterialRenderProxy(NaturalMaterial, 0.3f);
								Collector.RegisterOneFrameMaterialProxy(UnselectedRoadMAterial);
								return UnselectedRoadMAterial;
							}
							return NaturalMaterial;
						});
				}

				// The boundary lines are the expensive half (one DrawLine per polyline segment, ~20 per section per
				// lane edge). At distance they are sub-pixel anyway, so the simplified level keeps the fill only.
				if (!bSimplified)
				{
					Lane->DrawLines(MyLocalToWorld, PDI, IsSelected());
				}
			}



			if (!bSimplified && IsIndividuallySelected() && !FMetaRoadEditorModule::IsPreviewMode())
			{
				Collector.AddMesh(ViewIndex, *TriProxy->GetDynamicMeshElements(*this, View, ViewFamily, PDI, Collector));

				/*
				for (const auto& [Pos, Dir] : ArrawLines)
				{
					const FVector WorldPos1 = MyLocalToWorld.TransformPosition(Pos);
					const float ViewScale = static_cast<float>(View->WorldToScreen(WorldPos1).W * (4.0f / View->UnscaledViewRect.Width() / MetaRoad::ViewCompat::GetViewToClip(View->ViewMatrices).M[0][0]));
					static const double ArrowSize = 7;
					const FVector WorldPos2 = MyLocalToWorld.TransformPosition(Pos + Dir * ArrowSize * ViewScale);
					PDI->DrawLine(WorldPos1, WorldPos2, FLinearColor::White, SDPG_Foreground, 0.0, 0.f, true);
				}
				*/
			}
		}
	}
}

void FRoadSplineSceneProxy::DrawStaticElements(FStaticPrimitiveDrawInterface* PDI)
{
	/*
	PDI->ReserveMemoryForMeshes(LanesProxies.Num());
	for (const auto& Lane : LanesProxies)
	{
		Lane->DrawStaticElements(*this, PDI);
	}
	*/
}

FPrimitiveViewRelevance FRoadSplineSceneProxy::GetViewRelevance(const FSceneView* View) const
{
	FPrimitiveViewRelevance Result;
	// In the main level-editor world, outside the Meta Road editor mode only the selected road
	// splines are shown; inside the mode all of them are shown. In every other world (asset/BP
	// editor preview, PIE, game, thumbnails) the spline always renders.
	// bRoadAlwaysVisible opts out of that decluttering outside the mode; inside it the term is redundant.
	// Folded into bDrawRelevance rather than an early return: MaterialRelevance.SetPrimitiveViewRelevance() below
	// must still run, or the primitive lands in the wrong passes when it comes back into range.
	Result.bDrawRelevance = IsShown(View)
		&& (!bIsEditableLevelWorld || FMetaRoadEditorModule::IsEditorModeActive()
			|| UMetaRoadVisibilitySettings::IsRoadAlwaysVisible() || IsSelected())
		&& !MetaRoad::ViewLOD::IsCulled(View, GetBounds(), bIsEditableLevelWorld);
	Result.bShadowRelevance = false;// IsShadowCast(View);
	Result.bDynamicRelevance = true;
	//Result.bStaticRelevance = true;
	Result.bRenderInMainPass = ShouldRenderInMainPass();
	//Result.bUsesLightingChannels = GetLightingChannelMask() != GetDefaultLightingChannelMask();
	Result.bRenderCustomDepth = ShouldRenderCustomDepth();
	Result.bTranslucentSelfShadow = false;// bCastVolumetricTranslucentShadow;
	Result.bVelocityRelevance = false;// DrawsVelocity() && Result.bOpaque&& Result.bRenderInMainPass;
	//Result.bEditorNoDepthTestPrimitiveRelevance = true;
	Result.bEditorPrimitiveRelevance = UseEditorCompositing(View);
	//Result.bEditorStaticSelectionRelevance = true;
	MaterialRelevance.SetPrimitiveViewRelevance(Result);

	return Result;
}

bool FRoadSplineSceneProxy::CanBeOccluded() const
{
	return !MaterialRelevance.bDisableDepthTest;
}

HHitProxy* FRoadSplineSceneProxy::CreateHitProxies(UPrimitiveComponent* Component, TArray<TRefCountPtr<HHitProxy> >& OutHitProxies)
{
	HHitProxy* DefaultHitProxy = FPrimitiveSceneProxy::CreateHitProxies(Component, OutHitProxies);

	OutHitProxies.Reserve(OutHitProxies.Num() + LanesProxies.Num());

	for (auto & It : LanesProxies)
	{
		if (HRoadSplineVisProxy* HitProxy = It->CreateHitProxy(CastChecked<URoadSplineComponent>(Component)))
		{
			OutHitProxies.Add(HitProxy);
		}
	}

	return DefaultHitProxy;
}