/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "MetaRoadMeshBuild/Ops/Decals/DecalOverlapStats.h" // FDecalOverlapStats -- an OUTPUT of FDecalsOp
#include "MetaRoadMeshBuild/Ops/Decals/DecalCutSelection.h" // FDecalCutReport -- likewise
#include "MetaRoadMeshBuild/Ops/Decals/DecalReport.h" // FDecalMaskReport -- likewise
#include "MetaRoadMeshBuild/RoadLayerParams.h" // FRoadDecalsLayerParams -- the INPUT of FDecalsOp

#include "CoreMinimal.h"
#include "Components/RoadSplineComponent.h"
#include "RoadSnapshot.h"
#include "CompGeom/Delaunay2.h"
#include "ModelingOperators.h"
#include "Curve/GeneralPolygon2.h"

#include "MetaRoadMeshBuild/Utils/OpUtils.h"


#include "MetaRoadMeshBuild/RoadBuildSettings.h" // FRoadBuildSettings + ERoadOverlapStrategy
#include "MetaRoadMeshBuild/RoadTriangulationData.h"
//~ Deliberately NO property-set / pipeline / host / compute-helper includes here: this header declares the
//~ build OPERATORS only, and every op is a function of (data, settings) — the authoring classes must not be
//~ reachable from it. FSplineMeshOp and FLoftingOp live in their own headers (SplineMeshOp.h / LoftingOp.h):
//~ the former names editor attribute descriptors in its fields, the latter's implementation reads them.


class URoadSplineComponent;
class AMetaRoad;

namespace MetaRoad
{
	// SCOPED, not global — the third and last of them (the other two were Public/MetaRoadMeshBuild/Utils/MeshUtils.h and
	// Public/MetaRoadMeshBuild/ProceduralPolygon.h). Private, so it never reached a customer, but it was the
	// accidental crutch holding up TUs that had no directive of their own; those now carry one.
	using namespace UE::Geometry;




//~ FRoadBuildSettings moved to MetaRoadMeshBuild/RoadBuildSettings.h (included above).

/**
 * FRoadTriangulationOp
 */
class FRoadTriangulationOp : public TGenericDataOperator<FRoadTriangulationData>
{
public:
	FRoadTriangulationOp() = default;
	virtual ~FRoadTriangulationOp();

	// Downstream parameters forwarded verbatim into FRoadTriangulationData::Params.
	FRoadTriangulationParams Params;

	// Build-only parameters (used during CalculateResult, not stored in the result).
	FRoadBuildSettings Build;

public:
	/** Collect this scope's generation input from the actor. ComponentFilter is the sub-group's IRoadComponent
	 *  membership and gates BOTH road splines and feature components; empty = no filtering (whole actor). */
	void SetActorWithRoads(const AMetaRoad* Actor,
	                       const TArray<TWeakObjectPtr<UActorComponent>>& ComponentFilter = {});

public:
	virtual void CalculateResult(FProgressCancel* Progress) override;
};

class FDynamicMeshWithMaterialsOperator : public FDynamicMeshOperator
{
public:
	FDynamicMeshWithMaterialsOperator() = default;

	TArray<TPair<FName, TWeakObjectPtr<UMaterialInterface>>> ResultMaterialSlots;

	/** Read-only peek at the finished mesh. Valid between CalculateResult and ExtractResult, which is exactly
	 *  the window OnOpCompleted fires in -- MeshOpPreviewHelpers.cpp broadcasts the op and only THEN extracts
	 *  from it. Null once extracted.
	 *
	 *  Exists so a diagnostic can read the result without inventing another downcast: ResultMesh is protected
	 *  on the engine base, and this class is the one already entitled to it. */
	const FDynamicMesh3* PeekResultMesh() const { return ResultMesh.Get(); }
};

/**
 * FDriveSurfaceOp
 */
class FDriveSurfaceOp : public FDynamicMeshWithMaterialsOperator
{
public:
	FDriveSurfaceOp() = default;

	TSharedPtr<const FRoadTriangulationData> BaseData;
	/** Must default to the SAME type as URoadSurfaceToolProperties::IslandZoneType, which is where every real
	 *  build gets it from -- this default only ever reaches a caller that constructs the op directly. */
	FRoadZoneType IslandZoneType = ERoadZoneTypes::Undirected;
	/** The two vertex-colour masks. Each writes ONE component; BaseVertexColor fills the rest. All of these
	 *  must default to the SAME values as URoadSurfaceToolProperties, which is where every real build gets them
	 *  from -- these defaults only ever reach a caller that constructs the op directly. */
	FLinearColor BaseVertexColor = FLinearColor::White;

	FRoadRutMask Rut;
	FRoadVertexMaskChannel Patch = FRoadVertexMaskChannel::PatchDefaults();

	float PlanarFillMaskStrength = 1.0f;

	//~ METAROADMESHBUILD_API only so MetaRoadTests can run the layer and look at what it produced
	//~ (MetaRoad.UV.JunctionIslandsAreMapped). The op stays private; the test reaches in, the rule does not
	//~ move out — same direction as the density tier's PrivateIncludePaths entry.
	METAROADMESHBUILD_API virtual void CalculateResult(FProgressCancel* Progress) override;
};

/**
 * FOverlaysOp — the RoadOverlays layer: every fill whose ERoadSurfaceMode is Overlay, CUT OUT of the finished
 * road surface and lifted just clear of it.
 *
 * Its input is the one thing no other layer has: fills that were deliberately kept OUT of the arrangement
 * (BuildStages::AddSimplePolygons skips them), so they split no lane edge, claim no triangle and own no shared
 * vertex. They reach the op as raw FRoadPolygonData in Data.SurfacePolygons, and MetaRoad::StampRegionsOnRoadSurface
 * clips them against the base mesh per road triangle — so every emitted vertex's height is barycentric in the
 * triangle it lies inside, exact by construction and with no tolerance anywhere.
 *
 * WHY A LAYER OP AND NOT A BUILD STAGE, which is where it would naturally seem to belong: a stage runs inside
 * FRoadTriangulationOp, and the surface is not finished there. FRoadComputePipeline::ApplyGroundSnap runs on
 * the game thread AFTER the triangulation result is set and BEFORE any layer consumes it, so only a layer op
 * sees the gutter, the surface noise, the cotan smoothing and Snap to Ground all applied. An overlay stamped
 * one stage earlier would float the moment a road was snapped to terrain.
 *
 * NOT FDecalsOp, whatever the two names suggest. That layer lifts a COPY of already-claimed surface triangles
 * and is gated on a zone type naming a decal MATERIAL; this one owns an authored polygon and is gated on the
 * fill's own surface mode. They are independent and may both be on.
 */
class FOverlaysOp : public FDynamicMeshWithMaterialsOperator
{
public:
	FOverlaysOp() = default;

	TSharedPtr<const FRoadTriangulationData> BaseData;

	/** Everything the layer was authored with, whole — filled by the factory from FRoadLayerParams::Overlays. */
	FRoadOverlayLayerParams Params;

	//~ OUTPUTS, for the tests and the build log.

	/** How many Overlay fills were offered, and how many actually landed on the road. The difference is the
	 *  number a user needs when a marking is missing: it separates "the fill is not there" from "the fill is
	 *  there and misses the road". */
	int32 ResultNumRegions = 0;
	int32 ResultNumRegionsLanded = 0;

	/** Area asked for and area laid, cm². A large shortfall with nothing else wrong means the fills reach past
	 *  the surface — the same fact `Get Road Features` reports as "they extend past the road". */
	double ResultRequestedAreaCm2 = 0.0;
	double ResultAreaCm2 = 0.0;

	METAROADMESHBUILD_API virtual void CalculateResult(FProgressCancel* Progress) override;
};

/**
 * FDecalsOp -- the RoadDecals layer: one submesh per decal-carrying polygon, lifted DecalOffset above the surface,
 * plus the junction interior when asked. The overlap budget decides which claims are emitted (DecalCutSelection.h),
 * the colour field paints the overlap mask into the vertex colours (DecalColorField.h), and the build log's lines
 * come from DecalReport.h. Reads its settings from one bundle and reports through three structs.
 */
class FDecalsOp : public FDynamicMeshWithMaterialsOperator
{
public:
	FDecalsOp() = default;

	TSharedPtr<const FRoadTriangulationData> BaseData;

	/** Everything the layer was authored with, whole -- filled by the factory from FRoadLayerParams::Decals, so
	 *  a setting cannot be added there and forgotten here. Each field is documented beside its property in
	 *  ToolPropertySets.h; the defaults are the bundle's own, which mirror the property set's CDO. */
	FRoadDecalsLayerParams Params;

	//~ OUTPUTS, for the tests. The build log prints the same numbers through DescribeDecalCut and ProbeDecalMask.

	/** The road's own overlap distribution, measured before the budget runs: it describes the road, not the
	 *  setting, and is the number a cap is chosen from. With the exceptions off, ClaimsOverCap(Params.MaxOverlappingDecals)
	 *  is a lower bound on the cut's DroppedClaims -- the placement keeps at most N per triangle, tails and restored
	 *  cuts give claims back -- reached by different code over the same data (MetaRoad.Decal.OverlapBudget). [D11] */
	FDecalOverlapStats ResultOverlapStats;
	/** What the budget did -- see FDecalCutReport. Default-valued with the budget off. */
	FDecalCutReport ResultCut;
	/** What the mask probes measured -- see FDecalMaskReport. Zero without the colour field, rather than
	 *  reporting a broken mask on a mesh painted white. */
	FDecalMaskReport ResultMask;

	METAROADMESHBUILD_API virtual void CalculateResult(FProgressCancel* Progress) override;
};

/**
 * FSidewalksOp
 */
class FSidewalksOp : public FDynamicMeshWithMaterialsOperator
{
public:
	FSidewalksOp() = default;

	TSharedPtr<const FRoadTriangulationData> BaseData;

	//~ METAROADMESHBUILD_API only so MetaRoadTests can run the layer and look at what it produced
	//~ (MetaRoad.Seam.ProbeAcrossActorsAndSubGroups). This is the layer that shows the scope seam as
	//~ GEOMETRY rather than shading -- the sidewalk surface is lifted along the vertex normal, so the shared
	//~ seam frame moves the kerb top as well as its shading, and nothing else can measure that. The op stays
	//~ private; the test reaches in, the rule does not move out -- same direction and same reason as
	//~ FDriveSurfaceOp above.
	METAROADMESHBUILD_API virtual void CalculateResult(FProgressCancel* Progress) override;
};

/**
 * FCurbsOp
 */
class FCurbsOp : public FDynamicMeshWithMaterialsOperator
{
public:

	TSharedPtr<const FRoadTriangulationData> BaseData;
	double UV0Scale = 0.001;
	TObjectPtr<UMaterialInterface> OverrideMaterial = nullptr;

	/**
	 * BaseData is a CONSTRUCTOR argument, and that is the point: the ctor resolves every sidewalk soft
	 * CurbProfile, so there is no FCurbsOp whose profiles have not been loaded. It used to be a second call the
	 * factory had to remember (PreloadProfiles), enforced by a comment; forgetting it produced no error, just a
	 * silently null Profile.Get() on the worker and a curb that simply did not appear.
	 *
	 * Safe here because operator construction happens on the GAME THREAD -- StartNewCompute builds the operator
	 * before it starts the background task -- and TSoftObjectPtr::LoadSynchronous is game-thread only. */
	explicit FCurbsOp(TSharedPtr<const FRoadTriangulationData> InBaseData);

	virtual void CalculateResult(FProgressCancel* Progress) override;
};


/**
 * FMarksOp
 */
class FMarksOp : public FDynamicMeshWithMaterialsOperator
{
public:

	TSharedPtr<const FRoadTriangulationData> BaseData;
	double MarkOffset = 3;
	TObjectPtr<UMaterialInterface> OverrideMaterial = nullptr;

	/**
	 * BaseData is a CONSTRUCTOR argument: the ctor resolves every soft mark Profile, so there is no FMarksOp
	 * whose profiles have not been loaded. See FCurbsOp for why this is safe on the game thread and what the old
	 * two-call protocol used to fail like. */
	explicit FMarksOp(TSharedPtr<const FRoadTriangulationData> InBaseData);

	virtual void CalculateResult(FProgressCancel* Progress) override;
};


/**
 * FRoadSnapshotOp — builds one FRoadSnapshotScope (lane polylines + outer contours + optional
 * landscape mesh) off the finished triangulation. SubGroup is stamped by the commit, not here (the op
 * does not know its pipeline).
 */
class FRoadSnapshotOp : public UE::Geometry::TGenericDataOperator<FRoadSnapshotScope>
{
public:
	FRoadSnapshotOp() = default;

	//~ The GeneratedMesh landscape fit is captured by a DIRECT call to MetaRoad::CaptureLandscapeMesh
	//~ (Ops/RoadLandscapeCapture.cpp, same module, PRO-gated) — the editor-bound hook this used to go
	//~ through died when the whole build core became one module (stage A3c). In Free the file is deleted
	//~ by CopyFree.ps1, so the call site is under #if METAROAD_PRO like every other reference.

	TSharedPtr<const FRoadTriangulationData> BaseData;

	// NO ZOffset. It used to lift the stored lane lines "so the debug drawing is visible" -- but it landed in
	// the SNAPSHOT, i.e. in the very numbers PCG, ZoneGraph and the projector read, so a non-zero value
	// silently raised every scattered prop and every navigation lane. It was also inconsistent: the centre
	// line moved along WORLD up and the two borders along ROAD up, so the three chains of one lane came apart
	// on a banked road. Debug drawing belongs in the drawing, not in the data.
	/** LANE POLYLINES ONLY -- all three chains of every lane. The contours are walked off the finished mesh
	 *  and the base mesh IS the mesh, so neither is affected by these. */
	double MaxSquareDistanceFromSpline = 100;

	/** Upper bound despite the name, inherited from ConvertSplineToPolyline's parameter. It is also the
	 *  resolution limit along a lane: a feature narrower than this falls BETWEEN stations and is absent. */
	double MinSegmentLength = 300;

	/** Store the whole base triangulation in the scope (FRoadSnapshotBaseMesh). Off by default: it is a copy
	 *  of the mesh in the level, and its size grows with the SQUARE of 1/TargetEdgeLength. */
	bool bCaptureBaseMesh = false;

	/** The zone the filled interior of a junction is recorded with — THE SAME value FDriveSurfaceOp paints it
	 *  with, so the stored zone and the rendered one cannot disagree. */
	FRoadZoneType IslandZoneType = ERoadZoneTypes::Undirected;

	/** Landscape-mesh capture (actor fit mode == GeneratedMesh) — all three snapshotted on the GAME
	 *  thread by the op factory (MakeNewOperator runs before the background task starts): the enable
	 *  flag, the actor's Landscape defaults, and the per-spline resolved settings (defaults + that
	 *  component's enabled overrides), indexed like BaseData->Inputs.Splines. The worker must never
	 *  touch the live actor/components. */
	bool bCaptureLandscapeMesh = false;
	FRoadLandscapeSettings LandscapeDefaults;
	TArray<FRoadLandscapeSettings> PerSplineLandscapeSettings;

	virtual void CalculateResult(FProgressCancel* Progress) override;
};


} // MetaRoad
