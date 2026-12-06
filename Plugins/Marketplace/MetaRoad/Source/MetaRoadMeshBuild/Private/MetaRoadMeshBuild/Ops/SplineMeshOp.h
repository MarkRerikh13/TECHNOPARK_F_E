/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "MetaRoadMeshBuild/SplineMeshOpHelpers.h" // FSplineMeshOperator
#include "MetaRoadMeshBuild/RoadTriangulationData.h"

class URoadLaneAttributeGenerateDescriptor;

namespace MetaRoad
{

/**
 * FSplineMeshOp — the spline-mesh attribute layer (guardrails, barriers, component/actor templates).
 *
 * Declared apart from the other ops (RoadLayerOps.h) because its FIELDS name an editor attribute
 * descriptor: this op is an editor-side layer and the shared op header must stay free of authoring types.
 */
class FSplineMeshOp : public FSplineMeshOperator
{
public:
	FSplineMeshOp();

	TSharedPtr<const FRoadTriangulationData> BaseData;
	bool bDrawRefSplines = false;

	// Save links to the profile in the game thread
	TSet<const URoadLaneAttributeGenerateDescriptor*> Profiles;

	/** Start / End cap arc lengths per descriptor, X = start, Y = end. Resolved in the ctor for the same reason
	 *  Profiles is: the ctor runs on the GAME thread (StartNewCompute builds the operator before it starts the
	 *  background task), and GetStart/EndCapLength() dereferences the descriptor's UStaticMesh. Same rule the
	 *  FCurbsOp ctor follows for its soft CurbProfiles. */
	TMap<const URoadLaneAttributeGenerateDescriptor*, FVector2D> CapLengths;

	virtual void CalculateResult(FProgressCancel* Progress) override;
};

} // namespace MetaRoad
