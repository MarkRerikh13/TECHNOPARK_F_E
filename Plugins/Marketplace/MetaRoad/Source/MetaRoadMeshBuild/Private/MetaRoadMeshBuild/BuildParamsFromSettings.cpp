/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "MetaRoadMeshBuild/BuildParamsFromSettings.h"
#include "MetaRoadMeshBuild/RoadLayerParams.h"
#include "MetaRoadMeshBuild/IRoadMeshBuildHost.h"
#include "MetaRoadMeshBuild/MetaRoadBuildSettings.h"
#include "MetaRoadMeshBuild/ToolPropertySets.h"

namespace
{
	// Resolve one layer's authoring set: the actor's instanced set (created on demand, game thread) when a
	// holder exists, else the set's CDO. GetDefault, not GetMutableDefault — see the note at the old factory
	// fallback: a writable pointer to the process-wide CDO is one stray assignment from re-defaulting every
	// actor in the project.
	template<typename T>
	const T* ResolveSet(UMetaRoadBuildSettings* Settings)
	{
		if (Settings)
		{
			if (T* Found = Cast<T>(Settings->FindOrCreatePropertySet(T::StaticClass())))
			{
				return Found;
			}
		}
		return GetDefault<T>();
	}
}

void MetaRoad::FillParamsFromBuildSettings(const IRoadMeshBuildHost& Host, AMetaRoad* Actor, FRoadLayerParams& Out)
{
	UMetaRoadBuildSettings* Settings = Host.GetBuildSettingsForActor(Actor);

	// RESOLVED ONCE, AHEAD OF THE LAYERS. The material overrides are road-wide (Triangulation > Override
	// Materials), so the zone-type -> material table is built here -- twice, once per slot -- instead of once
	// per layer property set, which is what the four duplicate maps and their four GetMaterialsMap overrides
	// used to do. The mesh table and the decal table are separate tables and never substitute for each other.
	const UTriangulateRoadToolProperties* TriProps = ResolveSet<UTriangulateRoadToolProperties>(Settings);
	const TMap<FName, TObjectPtr<UMaterialInterface>> ZoneMeshMaterials =
		MakeZoneMaterialsMap(TriProps->OverrideMaterials);
	const TMap<FName, TObjectPtr<UMaterialInterface>> ZoneDecalMaterials =
		MakeZoneMaterialsMap(TriProps->OverrideMaterials, /*bUseDecal=*/true);

	// ---- Triangulation (base op): FRoadBuildSettings + FRoadTriangulationParams --------------------------
	//~ The FRoadTriangulationParams field names are the OLD ones on purpose: renaming the settings was a
	//~ readability fix for the panel, and dragging it through the build internals would touch a dozen files
	//~ for no gain. This is the one place the two vocabularies meet (moved here from the pipeline's factory).
	{
		const UTriangulateRoadToolProperties* P = TriProps;

		Out.Build.OverlapStrategy = P->OverlapStrategy;
		Out.Build.OverlapRadius = P->OverlapRadius;
		Out.Build.OverlapBlendHeight = P->OverlapBlendHeight;
		Out.Build.SidewalkCapToleranceSq = P->SidewalkCapErrorTolerance * P->SidewalkCapErrorTolerance;
		Out.Build.VertexSnapTol = P->VertexSnapTolerance;
		Out.Build.bSmooth = P->bSmooth;
		Out.Build.SmoothSpeed = P->SmoothSpeed;
		Out.Build.Smoothness = P->Smoothness;
		Out.Build.SeamSmoothing.bEnabled = P->bSmoothSeamsOnly;
		Out.Build.SeamSmoothing.RadiusCm = P->SmoothSeamRadius;
		// Boundaries are rendered live from the result (UMetaRoadPreviewManager::RenderDebugLines),
		// so the op never needs to fill the (now-unused) DebugDraw buffer.
		Out.Build.bDrawBoundaries = false;
		Out.Build.SnapTraceChannel = P->SnapTraceChannel;
		Out.Build.SnapTraceHeightAbove = P->SnapTraceHeightAbove;
		Out.Build.SnapTraceDepthBelow = P->SnapTraceDepthBelow;
		Out.Build.SnapGroundOffset = P->SnapGroundOffset;
		Out.Build.bSnapTraceComplex = P->bSnapTraceComplex;
		Out.Build.bSmoothAfterSnap = P->bSmoothAfterSnap;

		Out.Tri.ChordToleranceSq = P->ErrorTolerance * P->ErrorTolerance;
		Out.Tri.MinSegmentLength = P->MaxSegmentLength;
		//~ THESE FIVE PLUS VertexSnapTolerance ABOVE ARE READ A SECOND TIME, by FRoadSurfaceDensity in
		//~ RoadJointWalk.cpp -- which asks whether a NEIGHBOUR would subdivide the shared end cap the way we
		//~ do. The two readers cannot be merged: the field names diverge here on purpose (see the note at the
		//~ top of this block), so a shared filler would either re-unify the vocabularies or add a struct
		//~ nobody wants. Adding a sixth input to the subdivision therefore means editing BOTH, and forgetting
		//~ the other one fails silently -- the warning simply stops naming a neighbour that tears the row.
		Out.Tri.SurfaceDensityMode = P->SurfaceDensityMode;
		Out.Tri.TargetEdgeLength = P->TriangleSize;
		Out.Tri.bEdgeDensity = P->bEdgeDensity;
		Out.Tri.EdgeTargetEdgeLength = P->EdgeTriangleSize;
		Out.Tri.EdgeDensityFalloff = P->EdgeSizeBlendDistance;
		Out.Tri.bEdgeProfile = P->bEdgeProfile;
		Out.Tri.bOverrideEdgeProfileBlendRadius = P->bOverrideEdgeProfileBlendRadius;
		Out.Tri.EdgeProfileBlendRadius = P->EdgeProfileBlendRadius;
		Out.Tri.bLaneCutsAreEdges = P->bLaneCutsAreEdges;
		Out.Tri.bSurfaceNoise = P->bSurfaceNoise;
		Out.Tri.SurfaceNoiseAmplitude = P->SurfaceNoiseAmplitude;
		// RESOLVED here, on the game thread, because the world field lives on a settings CDO the worker must
		// not touch. Which of the two won is deliberately not carried across -- see FRoadTriangulationParams.
		Out.Tri.SurfaceNoiseField = P->GetEffectiveSurfaceNoiseField();
		Out.Tri.bSplitBySections = P->bSplitBySections;
		Out.Tri.MergeSectionsAreaThreshold = P->MergeSectionsAreaThreshold * 100 * 100;
		Out.Tri.DefaultUVDensity = P->DefaultUVDensity;
		Out.Tri.UV0ScaleFactor = P->UV0Scale;
		Out.Tri.UV1ScaleFactor = P->UV1Scale;
		Out.Tri.UVMaxSize = P->UVWrapPeriod;

		Out.bForceAssignMaterial = P->bForceAssignMaterial;
	}

	// ---- Layers ------------------------------------------------------------------------------------------
	{
		const URoadSurfaceToolProperties* P = ResolveSet<URoadSurfaceToolProperties>(Settings);
		Out.Surface.bBuild = P->bBuild;
		Out.Surface.IslandZoneType = P->IslandZoneType;
		// No unit conversion on any of these: the two radii are already centimetres, and every mask value is
		// already the raw number the material reads.
		Out.Surface.BaseVertexColor = P->BaseVertexColor;
		Out.Surface.Rut = P->Rut;
		Out.Surface.Patch = P->Patch;
		Out.Surface.PlanarFillMaskStrength = P->PlanarFillMaskStrength;
		Out.LayerMaterialsMaps.Add(LayerKeys::RoadSurface, ZoneMeshMaterials);
	}
	{
		const URoadOverlayToolProperties* P = ResolveSet<URoadOverlayToolProperties>(Settings);
		Out.Overlays.bBuild = P->bBuild;
		Out.Overlays.ZOffset = P->ZOffset;

		// THE ONE PLACE the reflected authoring enum and the primitive's own meet. UHT cannot reflect an enum
		// class inside a namespace, so the property set carries a mirror; a switch here is what keeps the two
		// from drifting silently, and the default arm is what makes a value added to one and not the other a
		// visible Cut rather than whatever the cast happened to produce.
		switch (P->OverlapMode)
		{
		case ERoadOverlayOverlapMode::Union: Out.Overlays.OverlapMode = ERoadSurfaceOverlapMode::Union; break;
		case ERoadOverlayOverlapMode::Keep:  Out.Overlays.OverlapMode = ERoadSurfaceOverlapMode::Keep;  break;
		default:                             Out.Overlays.OverlapMode = ERoadSurfaceOverlapMode::Cut;   break;
		}

		Out.Overlays.ZoneTypeFilter.Reset();
		for (const FRoadZoneType& Type : P->ZoneTypeFilter)
		{
			Out.Overlays.ZoneTypeFilter.Add(Type.GetName());
		}

		// Authored ONCE, on the drive surface -- same rule as the decal layer below, and for the same reason:
		// a junction's interior has one identity, and a second setting would let an overlay filter against a
		// different zone than the asphalt it lies on.
		Out.Overlays.IslandZoneType = Out.Surface.IslandZoneType;

		// The MESH table, not the decal one: an overlay wears the material of the zone its fill carries,
		// exactly as that fill did while it was still part of the road surface.
		Out.LayerMaterialsMaps.Add(LayerKeys::RoadOverlays, ZoneMeshMaterials);
	}
	{
		const URoadDecalToolProperties* P = ResolveSet<URoadDecalToolProperties>(Settings);
		Out.Decals.bBuild = P->bBuild;
		// THE KEYS ARE A SWITCH, not merely an override: a zone listed here gets decal geometry even when its
		// zone type names no Decal Material in Project Settings (FDecalsOp::HasDecalMaterial). So it is the
		// zones whose DECAL slot is filled in, not every zone carrying an entry -- overriding a zone's mesh
		// material must not start emitting decals over it, which is exactly what one shared flat map would do.
		Out.Decals.OverrideMaterialZones.Reset();
		for (const TPair<FRoadZoneType, FRoadZoneMaterialOverride>& Override : TriProps->OverrideMaterials)
		{
			if (Override.Value.DecalMaterial)
			{
				Out.Decals.OverrideMaterialZones.Add(Override.Key);
			}
		}
		Out.Decals.DecalOffset = P->DecalOffset;
		Out.Decals.bIncludeJunctionInterior = P->bIncludeJunctionInterior;
		Out.Decals.bLimitOverlappingDecals = P->bLimitOverlappingDecals;
		Out.Decals.MaxOverlappingDecals = P->MaxOverlappingDecals;
		Out.Decals.bRestoreShortCuts = P->bRestoreShortCuts;
		Out.Decals.MinCutLength = P->MinCutLength;
		Out.Decals.bKeepTailsAtJoints = P->bKeepTailsAtJoints;
		Out.Decals.TailLength = P->TailLength;
		Out.Decals.bWholeWidthOnly = P->bWholeWidthOnly;
		// The junction interior's zone type is authored ONCE, on the drive surface, and copied here rather
		// than duplicated: two settings for one surface would let the decal resolve a different material
		// than the asphalt it lies on.
		Out.Decals.IslandZoneType = Out.Surface.IslandZoneType;
		Out.Decals.bComputeOverlapVertexColor = P->bComputeOverlapVertexColor;
		Out.Decals.bDimOnOverlap = P->bDimOnOverlap;
		Out.Decals.bDimOnKinOverlap = P->bDimOnKinOverlap;
		Out.Decals.bDimOnStrangerOverlap = P->bDimOnStrangerOverlap;
		Out.Decals.bKinshipAtEnds = P->bKinshipAtEnds;
		Out.Decals.bDimAtCuts = P->bDimAtCuts;
		Out.Decals.bDimOnLaneWidth = P->bDimOnLaneWidth;
		Out.Decals.bAverageAcrossTriangles = P->bAverageAcrossTriangles;
		Out.Decals.bRutCoincidenceByTrackWidth = P->bRutCoincidenceByTrackWidth;
		Out.Decals.RutTrackWidth = P->RutTrackWidth;
		Out.Decals.bRutCoincidenceByAngle = P->bRutCoincidenceByAngle;
		Out.Decals.RutCrossingAngle = P->RutCrossingAngle;
		Out.Decals.OverlapVertexColorComponent = P->OverlapVertexColorComponent;
		Out.Decals.OverlapVertexColorDefault = P->OverlapVertexColorDefault;
		Out.Decals.OverlapVertexColorAtSeam = P->OverlapVertexColorAtSeam;
		Out.Decals.EndKinshipRadius = P->EndKinshipRadius;
		Out.Decals.CutFadeRadius = P->DecalCutFadeRadius;
		Out.Decals.OverlapLaneWidthMin = P->OverlapLaneWidthMin;
		Out.Decals.OverlapLaneWidthMax = P->OverlapLaneWidthMax;
		Out.Decals.OverlapLaneWidthFalloff = P->OverlapLaneWidthFalloff;
		Out.LayerMaterialsMaps.Add(LayerKeys::RoadDecals, ZoneDecalMaterials);
	}
	{
		const URoadSidewalkToolProperties* P = ResolveSet<URoadSidewalkToolProperties>(Settings);
		Out.Sidewalks.bBuild = P->bBuild;
		Out.LayerMaterialsMaps.Add(LayerKeys::RoadSidewalks, ZoneMeshMaterials);
	}
	{
		const URoadCurbToolProperties* P = ResolveSet<URoadCurbToolProperties>(Settings);
		Out.Curbs.bBuild = P->bBuild;
		Out.Curbs.UV0Scale = P->CurbsUV0Scale;
		Out.Curbs.OverrideMaterial = P->OverrideMaterial;
		//~ Empty on purpose, as it has always been: this layer paints from the single Override Material
		//~ above, not from the zone-type table.
		Out.LayerMaterialsMaps.Add(LayerKeys::RoadCurbs, {});
	}
	{
		const URoadMarkToolProperties* P = ResolveSet<URoadMarkToolProperties>(Settings);
		Out.Marks.bBuild = P->bBuild;
		Out.Marks.MarkOffset = P->MarkOffset;
		Out.Marks.OverrideMaterial = P->OverrideMaterial;
		//~ Empty on purpose, as it has always been: this layer paints from the single Override Material
		//~ above, not from the zone-type table.
		Out.LayerMaterialsMaps.Add(LayerKeys::RoadMarks, {});
	}
#if METAROAD_PRO
	{
		const ULoftingToolProperties* P = ResolveSet<ULoftingToolProperties>(Settings);
		Out.Lofting.bBuild = P->bBuild;
		Out.Lofting.OverrideMaterial = P->OverrideMaterial;
		//~ Empty on purpose, as it has always been: this layer paints from the single Override Material
		//~ above, not from the zone-type table.
		Out.LayerMaterialsMaps.Add(LayerKeys::RoadLofting, {});
	}
#endif
	{
		const URoadAttributesToolProperties* P = ResolveSet<URoadAttributesToolProperties>(Settings);
		Out.SplineMeshes.bBuild = P->bBuild;
		Out.SplineMeshes.bDrawRefSplines = P->bDrawReferenceSplines;
	}
	{
		const URoadSnapshotToolProperties* P = ResolveSet<URoadSnapshotToolProperties>(Settings);
		Out.Snapshot.bBuild = P->bBuild;
		Out.Snapshot.MaxSquareDistanceFromSpline = P->MaxSquareDistanceFromSpline;
		Out.Snapshot.MaxSegmentLength = P->MaxSegmentLength;
		// Same copy, same reason as the decal layer above: the interior's zone is authored once, on the drive
		// surface, and read by everything that paints or records it. A setting of its own here would let the
		// stored snapshot disagree with the mesh a user is looking at.
		Out.Snapshot.IslandZoneType = Out.Surface.IslandZoneType;
	}
}
