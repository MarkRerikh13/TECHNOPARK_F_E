/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "RHI.h"
#include "DynamicMeshBuilder.h"
#include "StaticMeshResources.h"
#include "Templates/Function.h" // TFunctionRef (the per-batch material policy passed in by the scene proxy)

class URoadSplineComponent;
class FMaterialRenderProxy;
struct FRoadLaneSection;
struct HRoadLaneVisProxy;
struct HRoadSplineVisProxy;

namespace MetaRoad
{

struct FLaneProxy
{
	FLaneProxy(int InSectionIndex, int InLaneIndex, ERHIFeatureLevel::Type InFeatureLevel) 
		: SectionIndex(InSectionIndex)
		, LaneIndex(InLaneIndex)
		, VertexFactory(InFeatureLevel, "RoadMesh")
	{
	}
	//FLaneProxy(const FLaneProxy& Other) = default;
	//FLaneProxy(FLaneProxy&& Other) = default;

	virtual ~FLaneProxy() { ReleaseResources(); }

	/**
	 * One S sub-range of the lane ribbon that renders with its OWN zone material — produced by the RoadZone
	 * lane attribute (MetaRoad::FRoadLaneZoneSpan).
	 *
	 * Sections cover the index buffer ENTIRELY and in order, including the head of the lane before the first
	 * attribute key (a span starts AT its key, so that stretch keeps the lane's own zone). The array is EMPTY
	 * on a lane without the attribute — then a single whole-buffer batch is emitted, exactly as before.
	 *
	 * Material is captured at construction, same contract as FLaneProxy::Material: resolving the settings CDO
	 * per frame would render a material the engine did not capture in GetUsedMaterials (see RoadSceneProxy.h).
	 */
	struct FZoneSection
	{
		uint32 FirstIndex = 0;
		uint32 NumIndices = 0;
		FMaterialRenderProxy* Material = nullptr;
	};

	virtual void InitMesh(TArray<FDynamicMeshVertex>& Vertices, TArray<uint32>& Indices);
	virtual void ReleaseResources();

	/** Emits this lane's filled batches straight through Collector.AddMesh — one per FZoneSection, or a
	 *  single whole-buffer batch when there are none.
	 *
	 *  StyleMaterial maps a batch's NATURAL material to the one actually rendered. The policy lives with the
	 *  caller because only it knows the selection state, and because the dim/selected cases replace the zone
	 *  colour outright while the unselected-road fade has to wrap each zone material individually. */
	virtual void EmitMeshBatches(const class FPrimitiveSceneProxy& SceneProxy, FMeshElementCollector& Collector, int32 ViewIndex, uint8 DepthPriority,
		TFunctionRef<const FMaterialRenderProxy* (const FMaterialRenderProxy*)> StyleMaterial) const;

	virtual void DrawLines(const FMatrix& LocalToWorld, FPrimitiveDrawInterface* PDI, bool bIsSelected) const;

	virtual HRoadSplineVisProxy* CreateHitProxy(const URoadSplineComponent* Component);

	int SectionIndex = -1;
	int LaneIndex = 0;
	TArray<FVector> LanePoints;
	FStaticMeshVertexBuffers VertexBuffers;
	FDynamicMeshIndexBuffer32 IndexBuffer;
	FLocalVertexFactory VertexFactory;
	FMaterialRenderProxy* Material = nullptr;
	TArray<FZoneSection> ZoneSections;
	FLinearColor LineColor{ FColor(255, 255, 255) };

	TRefCountPtr<HRoadSplineVisProxy> HitProxy;

	static TArray<TSharedPtr<FLaneProxy>> MakeLaneProxysFromSpline(URoadSplineComponent* InComponent, ERHIFeatureLevel::Type InFeatureLevel);
	static TSharedPtr<FLaneProxy> MakeLoopProxyFromSpline(URoadSplineComponent* InComponent, ERHIFeatureLevel::Type InFeatureLevel);
};

} // MetaRoad


