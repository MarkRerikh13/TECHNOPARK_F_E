/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"

class AActor;
class UDynamicMeshComponent;
class UStaticMeshComponent;

namespace MetaRoad
{
	struct FRoadLayerMeshResult;

	/**
	 * The RUNTIME rungs of the output-artifact ladder (see RoadLayerMeshResult.h). A host's WriteLayerMesh
	 * override forwards one ready piece here — or consumes Result.Mesh itself for full control. Both
	 * writers attach the created component to TargetActor's root at Result.PivotOffset, assign the resolved
	 * materials, and stamp MetaRoad::GeneratedAssetComponentTagName so regeneration cleanup can find it.
	 */

	/** The recommended runtime default: a UDynamicMeshComponent holding the mesh directly. No asset at all,
	 *  cheap in-place rebuilds (the runtime road's contract), and collision out of the box — complex-as-simple
	 *  straight from the mesh. */
	METAROADMESHBUILD_API UDynamicMeshComponent* CreateLayerDynamicMeshComponent(FRoadLayerMeshResult&& Result, AActor* TargetActor);

	/** The performance option: a TRANSIENT UStaticMesh (in-memory only, never an asset on disk) rendered by a
	 *  UStaticMeshComponent — the static draw path is cheaper per frame when many roads are generated once
	 *  and never change. Collision is best-effort here (complex-as-simple over a runtime-built mesh relies on
	 *  runtime physics cooking, bAllowCpuAccess is set for it) — a road that needs reliable collision takes
	 *  CreateLayerDynamicMeshComponent instead. */
	METAROADMESHBUILD_API UStaticMeshComponent* CreateLayerTransientStaticMesh(FRoadLayerMeshResult&& Result, AActor* TargetActor);
}
