/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "MetaRoadMeshBuild/Ops/RoadLayerOps.h" // FDynamicMeshWithMaterialsOperator (build-core Private, reached via PrivateIncludePaths)

namespace MetaRoad
{

/**
 * FLoftingOp — cross-section extrusion along a lane (bridges, tunnels, walls).
 *
 * Declared apart from the other ops (RoadLayerOps.h) so the shared op header stays free of authoring
 * types: this op's IMPLEMENTATION reads the Lofting attribute (RoadLaneAttributeLofting.h), which is a PRO
 * feature — CopyFree.ps1 deletes LoftingOp.cpp along with it. THIS HEADER SURVIVES INTO FREE and must keep
 * doing so: the factory registry includes it unconditionally and only the registration is PRO-gated, so a
 * declaration with no definition is exactly right there.
 */
class FLoftingOp : public FDynamicMeshWithMaterialsOperator
{
public:
	FLoftingOp() = default;

	TSharedPtr<const FRoadTriangulationData> BaseData;
	TObjectPtr<UMaterialInterface> OverrideMaterial = nullptr;

	virtual void CalculateResult(FProgressCancel* Progress) override;
};

} // namespace MetaRoad
