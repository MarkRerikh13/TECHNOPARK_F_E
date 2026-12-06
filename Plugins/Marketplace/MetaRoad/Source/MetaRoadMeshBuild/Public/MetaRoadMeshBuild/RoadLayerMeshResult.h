/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "UObject/WeakObjectPtr.h" // FWeakObjectPtr — TWeakObjectPtr<AMetaRoad> below must be instantiable
#include "DynamicMesh/DynamicMesh3.h"

class AMetaRoad;
class UMaterialInterface;

namespace MetaRoad
{
	/**
	 * ONE finished, fully unpacked mesh layer (or one group-split piece of it) — what a host's
	 * WriteLayerMesh receives. This is the bottom rung of the output-artifact ladder: a host that wants
	 * full control overrides WriteLayerMesh and consumes the FDynamicMesh3 directly; everyone else forwards
	 * to a ready-made writer (MetaRoad::CreateLayerDynamicMeshComponent / CreateLayerTransientStaticMesh in
	 * RoadLayerMeshWriters.h, or the editor's MetaRoad::WriteLayerMeshToActor for content assets).
	 *
	 * The unpacking — compute shutdown, transform into TargetActor space, split by triangle group, material
	 * remapping — is done ONCE by the build core (ShutdownAndGenerateAssets) before any host sees it, so no
	 * writer re-derives it and a custom host never touches the compute wrapper.
	 */
	struct FRoadLayerMeshResult
	{
		/** The layer's factory key ("RoadSurface", "RoadDecals", ...) — the lookup key into the property-set
		 *  schema and FRoadLayerParams::LayerMaterialsMaps. NOT suffixed by SubGroup. */
		FName LayerKey;

		/** Display base for asset/component names: the layer key plus the scope's "_SubGroup" suffix. */
		FString BaseAssetName;

		/** Which group-split piece this is (bSplitBySections). 0-based; name pieces "<Base>_<PieceIndex>". */
		int32 PieceIndex = 0;
		int32 NumPieces = 1;

		/** The geometry, ALREADY in TargetActor's local space with this piece's pivot subtracted — place the
		 *  receiving component at PivotOffset (relative) and the triangles land where they were built. */
		UE::Geometry::FDynamicMesh3 Mesh;
		FVector3d PivotOffset = FVector3d::ZeroVector;

		/** Materials by MaterialID, already resolved (op result → bundle materials map → overrides), and the
		 *  matching slot names. GC contract: plain TObjectPtr in a plain struct — the objects stay alive
		 *  through the actor's settings / zone tables that authored them, the same contract as
		 *  FRoadLayerParams::LayerMaterialsMaps. A writer that stores them puts them behind a UPROPERTY. */
		TArray<TObjectPtr<UMaterialInterface>> Materials;
		TArray<FName> MaterialSlotNames;

		/** The road this layer was built FROM (the pipeline's source actor) — what an asset-writing host
		 *  resolves build settings against. May differ from the TargetActor the mesh is written TO. */
		TWeakObjectPtr<AMetaRoad> SourceActor;
	};
}
