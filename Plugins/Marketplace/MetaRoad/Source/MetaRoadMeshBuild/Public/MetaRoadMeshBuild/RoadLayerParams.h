/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "MetaRoadTypes.h" // FRoadZoneType / ERoadZoneTypes
#include "MetaRoadMeshBuild/RoadBuildSettings.h"
#include "MetaRoadMeshBuild/RoadTriangulationData.h" // FRoadTriangulationParams

//~ ERoadSurfaceOverlapMode — the surface-stamp primitive's own enum, carried by FRoadOverlayLayerParams.
//~
//~ THIS INCLUDE IS WHAT TAKES RoadSurfaceStamp.* OUT OF THE PRO-ONLY SET. It used to be deleted from the Free
//~ tree by CopyFree.ps1 because its only consumer was a PCG node; the mesh build is a consumer now, in every
//~ edition, so the three files (RoadSurfaceStamp.h/.cpp + RoadSurfaceStampOverlap.inl) must come OUT of that
//~ script's $proFiles or the Free build stops compiling at this line. The script lives outside this
//~ repository (D:\UnrealProjects\MetaRoadBuild\).
#include "Utils/RoadSurfaceStamp.h"

class UMaterialInterface;

namespace MetaRoad
{

/** The factory keys of the built-in layers — ONE spelling, shared by the registry, the params fill and the
 *  compute wrappers' materials lookup. A literal that drifts from these silently loses its materials map. */
namespace LayerKeys
{
	inline const FName RoadSurface{ TEXT("RoadSurface") };
	inline const FName RoadOverlays{ TEXT("RoadOverlays") };
	inline const FName RoadDecals{ TEXT("RoadDecals") };
	inline const FName RoadSidewalks{ TEXT("RoadSidewalks") };
	inline const FName RoadCurbs{ TEXT("RoadCurbs") };
	inline const FName RoadMarks{ TEXT("RoadMarks") };
	inline const FName RoadLofting{ TEXT("RoadLofting") };
	inline const FName RoadSplineMeshes{ TEXT("RoadSplineMeshes") };
	inline const FName RoadSnapshot{ TEXT("RoadSnapshot") };
}

//~ ---------------------------------------------------------------------------------------------------------
//~ THE PARAMS CUT. One plain bundle carries every value the build consumes, filled by the HOST
//~ (IRoadMeshBuildHost::FillBuildParams) from wherever it authors settings — the editor hosts read the
//~ actor's UMetaRoadBuildSettings property sets, a runtime host fills it from game data. The op factories and
//~ the compute wrappers read ONLY this bundle, never a property set: that is what keeps the build core free
//~ of authoring types.
//~
//~ Freshness: the bundle is not cached. FRoadComputePipeline::GetFreshBuildParams() asks the host on every
//~ call, and the factories call it per operator creation (game thread, MakeNewOperator precedes
//~ StartBackgroundTask) — the same cadence the property sets used to be read at.
//~
//~ Defaults on every struct mirror the corresponding authoring property set's CDO, so a host that fills
//~ nothing builds exactly what an actor with untouched settings builds.
//~ ---------------------------------------------------------------------------------------------------------

struct FRoadSurfaceLayerParams
{
	bool bBuild = true;
	/** Zone type of a junction's filled interior. Must default to the SAME type as
	 *  URoadSurfaceToolProperties::IslandZoneType — see the note on FDriveSurfaceOp::IslandZoneType. */
	FRoadZoneType IslandZoneType = ERoadZoneTypes::Undirected;
	//~ THE TWO VERTEX-COLOUR MASKS. Defaults MIRROR URoadSurfaceToolProperties' CDO exactly, per this header's
	//~ own contract -- a host that fills nothing must build what an untouched actor builds, and the patch mask
	//~ being OFF is what makes that true for a road nobody has opted in. Both sides hold the SAME struct, so
	//~ that parity is now one assignment rather than nineteen fields kept in step by hand.
	FLinearColor BaseVertexColor = FLinearColor::White;

	FRoadRutMask Rut;
	FRoadVertexMaskChannel Patch = FRoadVertexMaskChannel::PatchDefaults();

	float PlanarFillMaskStrength = 1.0f;
};

/**
 * The OVERLAY layer: every fill whose ERoadSurfaceMode is Overlay, stamped onto the finished base mesh.
 *
 * Not the decal layer below it, whatever the two names suggest. That one lifts a copy of already-claimed
 * surface triangles and is gated on a zone type naming a decal MATERIAL; this one cuts an authored polygon
 * out of the surface it lies on, and its input never entered the arrangement at all.
 */
struct FRoadOverlayLayerParams
{
	bool bBuild = true;

	/** Lift above the road [cm], along world Z. Small on purpose: enough to beat z-fighting, and no more --
	 *  a lifted overlay throws H/tan(sun) of hard shadow off its own edge, which is 23 cm at a 5 degree sun
	 *  for a 2 cm lift. Mirrors FRoadSurfaceStampOptions::ZOffsetCm rather than the decal layer's 3 cm. */
	double ZOffset = 0.2;

	/** What happens where two overlays cover the same ground. Cut by default: it is the only mode that keeps
	 *  both identities with nothing coincident.
	 *
	 *  THE PRIMITIVE'S OWN ENUM, not a number and not a local mirror -- a mode hidden in an integer is exactly
	 *  what this project forbids, and a second spelling of three values would have to be kept in step by hand.
	 *  The authoring side does carry a reflected mirror (UHT cannot reflect a namespaced enum class), and
	 *  MetaRoad::FillParamsFromBuildSettings is the single place the two meet. */
	ERoadSurfaceOverlapMode OverlapMode = ERoadSurfaceOverlapMode::Cut;

	/** Zone types an overlay may be laid on. EMPTY = every zone, which is what an arrangement-embedded fill
	 *  effectively had, so it is the default. A CUT rather than a rejection: a fill straddling a kerb keeps
	 *  its carriageway half. */
	TSet<FName> ZoneTypeFilter;

	/** Copied from Surface.IslandZoneType by the fill, for the same reason the decal layer copies it: a
	 *  junction's interior has ONE identity, authored once on the drive surface. Read, never authored here. */
	FRoadZoneType IslandZoneType = ERoadZoneTypes::Undirected;
};

struct FRoadDecalsLayerParams
{
	bool bBuild = true;
	/** Zone types whose decal material is overridden for this road (the KEYS of the authoring override map;
	 *  the materials themselves reach the op through the mesh's material slots). */
	TSet<FRoadZoneType> OverrideMaterialZones;
	double DecalOffset = 3;
	bool bIncludeJunctionInterior = false;
	//~ The overlap budget. Defaults mirror URoadDecalToolProperties' CDO, per this header's contract.
	bool bLimitOverlappingDecals = true;
	int32 MaxOverlappingDecals = 2;
	/** Copied from Surface.IslandZoneType by the fill — the interior has ONE identity, authored once on the
	 *  drive surface, read here so the decal cannot resolve a different material than the asphalt under it. */
	FRoadZoneType IslandZoneType = ERoadZoneTypes::Undirected;
	//~ The overlap mask. Defaults mirror URoadDecalToolProperties' CDO, per this header's contract.
	bool bComputeOverlapVertexColor = true;

	/** The overlap budget's rules, then the mask's -- see the property comments in ToolPropertySets.h, which
	 *  sorts them into Overlap Budget, Rut Identity, Rules and Diagnostics. Defaults mirror the CDO. */
	bool bRestoreShortCuts = true;
	double MinCutLength = 1500.0;
	bool bKeepTailsAtJoints = true;
	double TailLength = 2000.0;
	bool bWholeWidthOnly = true;
	bool bDimOnOverlap = true;
	bool bDimOnKinOverlap = true;
	bool bDimOnStrangerOverlap = true;
	bool bKinshipAtEnds = true;
	bool bDimAtCuts = true;
	bool bDimOnLaneWidth = true;
	bool bAverageAcrossTriangles = true;
	bool bRutCoincidenceByTrackWidth = true;
	double RutTrackWidth = 50.0;
	bool bRutCoincidenceByAngle = true;
	double RutCrossingAngle = 20.0;
	ERoadVertexColorComponent OverlapVertexColorComponent = ERoadVertexColorComponent::Red;
	float OverlapVertexColorDefault = 1.0f;
	float OverlapVertexColorAtSeam = 0.0f;
	double EndKinshipRadius = 300;

	/** How far the decal cut by the overlap budget fades out [cm]. Separate from the radius above on purpose --
	 *  see the property comment: sharing them made the cut untunable. */
	double CutFadeRadius = 300;
	double OverlapLaneWidthMin = 300;
	double OverlapLaneWidthMax = 450;
	double OverlapLaneWidthFalloff = 150;
};

struct FRoadSidewalksLayerParams
{
	bool bBuild = true;
};

struct FRoadCurbsLayerParams
{
	bool bBuild = true;
	double UV0Scale = 0.002;
	TObjectPtr<UMaterialInterface> OverrideMaterial = nullptr;
};

struct FRoadMarksLayerParams
{
	bool bBuild = true;
	double MarkOffset = 3;
	TObjectPtr<UMaterialInterface> OverrideMaterial = nullptr;
};

struct FRoadLoftingLayerParams
{
	bool bBuild = true;
	TObjectPtr<UMaterialInterface> OverrideMaterial = nullptr;
};

struct FRoadSplineMeshesLayerParams
{
	bool bBuild = true;
	bool bDrawRefSplines = false;
};

struct FRoadSnapshotLayerParams
{
	bool bBuild = true;
	double MaxSquareDistanceFromSpline = 100;
	double MaxSegmentLength = 300;

	/** Copied from Surface.IslandZoneType by the fill, exactly as the decal layer copies it — the interior of
	 *  a junction has ONE identity, authored once on the drive surface, and this is its THIRD reader. The
	 *  capture used to guess it from the highest-priority driving polygon, which was harmless only while the
	 *  authored default WAS Driving; the moment it became Undirected the stored zone stopped matching the
	 *  mesh, and every consumer of the snapshot read a junction eye as carriageway. */
	FRoadZoneType IslandZoneType = ERoadZoneTypes::Undirected;
};

struct FRoadLayerParams
{
	FRoadBuildSettings Build;
	FRoadTriangulationParams Tri;

	FRoadSurfaceLayerParams Surface;
	FRoadOverlayLayerParams Overlays;
	FRoadDecalsLayerParams Decals;
	FRoadSidewalksLayerParams Sidewalks;
	FRoadCurbsLayerParams Curbs;
	FRoadMarksLayerParams Marks;
	FRoadLoftingLayerParams Lofting;
	FRoadSplineMeshesLayerParams SplineMeshes;
	FRoadSnapshotLayerParams Snapshot;

	/** Always use the layer materials-map entry, ignoring any override set on an individual Road Zone.
	 *  Mirrors UTriangulateRoadToolProperties::bForceAssignMaterial. */
	bool bForceAssignMaterial = false;

	/** Per-layer slot-name -> material maps, keyed by the layer's factory key ("RoadSurface", "RoadDecals",
	 *  ...). Read by URoadMeshOpPreviewWithBackgroundCompute::ApplyOperatorResult to fill result slots the op
	 *  left unresolved.
	 *
	 *  GC: this is a plain struct invisible to the reference collector. The UObject pointers here stay alive
	 *  because the originals sit in the actor's authoring property sets (or project settings), and the bundle
	 *  is consumed on the game thread within one rebuild — the same contract as FRoadPolygonData::RoadZone. */
	TMap<FName, TMap<FName, TObjectPtr<UMaterialInterface>>> LayerMaterialsMaps;
};

} // namespace MetaRoad
