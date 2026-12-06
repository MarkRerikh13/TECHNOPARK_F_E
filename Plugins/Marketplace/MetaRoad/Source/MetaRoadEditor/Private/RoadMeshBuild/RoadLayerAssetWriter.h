/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"

class IRoadMeshBuildHost;
class AActor;

namespace MetaRoad
{
	struct FRoadLayerMeshResult;

	/** The CONTENT-ASSET rung of the output ladder — the shared editor implementation behind the
	 *  asset-writing hosts' IRoadMeshBuildHost::WriteLayerMesh overrides: create the UStaticMesh/DynamicMesh
	 *  asset and component for one piece (AssetUtils::CreateMeshObject; transient package when the host
	 *  WantsTransientMeshOutput). Host is needed to resolve the authored settings (output mesh type,
	 *  collision profile) against Result.SourceActor. */
	bool WriteLayerMeshToActor(IRoadMeshBuildHost& Host, FRoadLayerMeshResult&& Result, AActor* TargetActor);
}
