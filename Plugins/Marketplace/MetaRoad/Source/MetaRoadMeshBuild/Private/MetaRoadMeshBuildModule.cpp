/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "Modules/ModuleManager.h"
#include "MetaRoadMeshBuild/RoadComputeFactoryRegistry.h"
#include "MetaRoadMeshBuild/RoadJointWalk.h" // GatherSeamDependents -- the cross-actor invalidation rule
#include "MetaRoadTypes.h"      // FMetaRoadDelegates
#if METAROAD_PRO
// The Curb Cut attribute is a PRO feature: CopyFree.ps1 DELETES its files, this lane-host TU included, so
// the include itself has to be guarded — not just the call.
#include "MetaRoadMeshBuild/RoadLaneAttributeCurbCutLaneHost.h"
#endif

/**
 * Registers ALL the layer factories (the build core is one whole module — stage A3) and binds the Curb Cut
 * attribute's lane-host hooks, whose bodies live here because a dllexported struct's virtuals cannot be
 * defined outside its own module (MetaRoad), while the bodies need this module's complete build-core types.
 */
class FMetaRoadMeshBuildModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
#if METAROAD_PRO
		MetaRoad::BindCurbCutLaneHostHooks();
#endif
		FRoadComputeFactoryRegistry::Get().RegisterBuiltinFactories();

		// The cross-actor invalidation rule. Bound rather than called directly because the dependency runs
		// MetaRoadMeshBuild -> MetaRoad and cannot be inverted: UMetaRoadSubsystem lives in MetaRoad and the
		// decision needs UTriangulateRoadToolProperties, which is private to this module. Unbound is a
		// legitimate state (a packaged game has no cascade, and needs none).
		FMetaRoadDelegates::GatherSeamDependentsDelegate.BindStatic(&MetaRoad::GatherSeamDependents);
	}

	virtual void ShutdownModule() override
	{
		FMetaRoadDelegates::GatherSeamDependentsDelegate.Unbind();
		FRoadComputeFactoryRegistry::Get().Reset();
#if METAROAD_PRO
		MetaRoad::UnbindCurbCutLaneHostHooks();
#endif
	}
};

IMPLEMENT_MODULE(FMetaRoadMeshBuildModule, MetaRoadMeshBuild)
