/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "Delegates/Delegate.h"

class IRoadOpCompute;
class IRoadMeshBuildHost;
class URoadMeshOpPreviewWithBackgroundCompute;
namespace UE::Geometry { class FDynamicMeshOperator; }
namespace MetaRoad { class FRoadComputePipeline; }

/**
 * FRoadComputeFactoryRegistry
 *
 * Registry of the road-mesh-layer compute factories (one per mesh layer: surface, decals, sidewalks, curbs,
 * marks, lofting, spline-meshes, road-graph). Each factory is an FRoadComputeFactory delegate that, given a
 * host + pipeline scope, produces a ready-to-tick IRoadOpCompute.
 *
 * Process-wide singleton (Get()). ALL of the factories are registered by FMetaRoadMeshBuildModule at module
 * startup (RegisterBuiltinFactories) and cleared on its shutdown (Reset) — SplineMesh and Lofting included;
 * they stopped being editor-only when the build core went Runtime at A3, and nothing outside this module
 * calls Register()/Unregister() today. Those two stay public because multi-module registration is a supported
 * EXTENSION POINT for a customer host, not because anything here uses it. The pipeline
 * (FRoadComputePipeline) reads GetFactories() when building its layer stack.
 *
 * A factory also declares which UPROPERTY meta tags dirty its layer. Those live as one table in
 * RoadComputeFactoryRegistry.cpp rather than on this object, and RegisterBuiltinFactories() asserts at
 * startup that no build property carries a Rebuild* tag no layer claims — see the note on that table for why
 * an unclaimed tag is otherwise completely silent.
 */
class METAROADMESHBUILD_API FRoadComputeFactoryRegistry
{
public:
	DECLARE_DELEGATE_RetVal_TwoParams(IRoadOpCompute*, FRoadComputeFactory, IRoadMeshBuildHost*, TWeakPtr<MetaRoad::FRoadComputePipeline>);

	static FRoadComputeFactoryRegistry& Get();

	// Register the built-in layer factories (surface/decals/sidewalks/curbs/marks/[lofting]/spline-meshes/road-graph).
	void RegisterBuiltinFactories();

	void Register(FName FactoryName, FRoadComputeFactory&& Factory);
	void Unregister(FName FactoryName);
	const TMap<FName, FRoadComputeFactory>& GetFactories() const { return Factories; }

	void Reset();

private:
	TMap<FName, FRoadComputeFactory> Factories;
};

namespace MetaRoad
{
	/** Create + Setup a URoadMeshOpPreviewWithBackgroundCompute for one mesh layer: asset name (with the
	 *  scope's SubGroup suffix), LayerFactoryKey, rebuild tags, the MakeOp closure. The one constructor every
	 *  FDynamicMeshOperator-layer factory uses — exported so a factory registered from another module (the
	 *  editor's Lofting) builds its compute exactly like the built-ins. */
	METAROADMESHBUILD_API URoadMeshOpPreviewWithBackgroundCompute* MakeLayerMeshCompute(
		IRoadMeshBuildHost* Host,
		TWeakPtr<FRoadComputePipeline> ScopeWeak,
		FName LayerKey,
		TSet<FName> Tags,
		TFunction<TUniquePtr<UE::Geometry::FDynamicMeshOperator>()> MakeOp);

	/** A no-op operator reporting Cancelled — what a MakeOp closure returns for a layer whose bBuild is off.
	 *  Exported (rather than the dummy type) so out-of-module factories cannot subclass the wrong base: the
	 *  dummy derives from FDynamicMeshWithMaterialsOperator, which ApplyOperatorResult static_casts to. */
	METAROADMESHBUILD_API TUniquePtr<UE::Geometry::FDynamicMeshOperator> MakeCancelledMeshOp();
}
