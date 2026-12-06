/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "MetaRoadMeshBuild/RoadComputeFactoryRegistry.h"
#include "MetaRoadMeshBuild/IRoadMeshBuildHost.h"
#include "MetaRoadMeshBuild/IRoadOpCompute.h"
#include "MetaRoadMeshBuild/MetaRoadBuildSettings.h"
#include "MetaRoadMeshBuild/RoadComputePipeline.h"
#include "MetaRoadMeshBuild/RoadMeshOpHelper.h"
#include "MetaRoadMeshBuild/SplineMeshOpHelpers.h"
#include "MetaRoadMeshBuild/GenericDataBackgroundCompute.h"
#include "MetaRoadMeshBuild/RoadSnapshotBackgroundCompute.h"
#include "MetaRoadMeshBuild/ToolPropertySets.h"
#include "MetaRoadMeshBuild/Ops/RoadLayerOps.h"
#include "MetaRoadMeshBuild/Ops/SplineMeshOp.h"
#include "MetaRoadMeshBuild/Ops/LoftingOp.h"
#include "MetaRoadActor.h" // AMetaRoad — the RoadSnapshot factory reads the landscape fit mode / defaults
#include "GameFramework/Actor.h"

using namespace UE::Geometry;

FRoadComputeFactoryRegistry& FRoadComputeFactoryRegistry::Get()
{
	static FRoadComputeFactoryRegistry Instance;
	return Instance;
}

void FRoadComputeFactoryRegistry::Register(FName FactoryName, FRoadComputeFactory&& Factory)
{
	Factories.Add(FactoryName, MoveTemp(Factory));
}

void FRoadComputeFactoryRegistry::Unregister(FName FactoryName)
{
	Factories.Remove(FactoryName);
}

namespace
{
	/**
	 * THE REBUILD TAGS, spelled once.
	 *
	 * A tag is the string a UPROPERTY carries in meta = (...) and a layer's compute claims in its RebuildTags
	 * set; FRoadComputePipeline::HandlePropertyModified matches the two with Property.HasMetaData(Tag) — no
	 * else, no log. So a tag on a property that no layer claims is a SILENT no-op: the edit compiles, ships,
	 * and never rebuilds anything. That is the failure this table plus the assert at the end of
	 * RegisterBuiltinFactories() exist to make impossible.
	 *
	 * They live here rather than in the registry object because the registry stores only
	 * TMap<FName, FRoadComputeFactory> — no tag field — and a factory's tags materialise only when the lambda
	 * RUNS, which needs a live host. The assert has no host. Naming them once is what stops the assert's copy
	 * from drifting away from the lambdas' copy, which would reintroduce the bug one level up.
	 *
	 * RebuildAll is deliberately absent: it is not a layer tag. The pipeline tests it by name before the layer
	 * loop and short-circuits to a full rebuild (RoadComputePipeline.cpp), so it is claimed by the pipeline
	 * itself and the assert adds it separately.
	 */
	namespace RebuildTag
	{
		static const FName DriveSurface = "RebuildDriveSurface";
		static const FName Overlays     = "RebuildOverlays";
		static const FName Decals       = "RebuildDecals";
		static const FName Sidewalks    = "RebuildSidewalks";
		static const FName Curbs        = "RebuildCurbs";
		static const FName Marks        = "RebuildMarks";
		static const FName Lofting      = "RebuildLofting";
		static const FName SplineMeshes = "RebuildSplineMeshes";
		static const FName Snapshot     = "RebuildSnapshot";
	}

	// Derives from OUR base rather than the engine's, and that is not cosmetic: every op reaching
	// URoadMeshOpPreviewWithBackgroundCompute::ApplyOperatorResult is static_cast there to
	// FDynamicMeshWithMaterialsOperator, and this dummy was the one that arrived as a plain
	// FDynamicMeshOperator -- i.e. a downcast to a type the object was not. It survived only because the
	// dummy reports Cancelled and the cast sits behind a HasResult() gate.
	class FDynamicMeshOperatorDummy : public MetaRoad::FDynamicMeshWithMaterialsOperator
	{
		virtual void CalculateResult(FProgressCancel* Progress) override { SetResultInfo(FGeometryResult::Cancelled()); }
	};

	class FSplineMeshOperatorDummy : public MetaRoad::FSplineMeshOperator
	{
		virtual void CalculateResult(FProgressCancel* Progress) override { SetResultInfo(FGeometryResult::Cancelled()); }
	};

	class FRoadSnapshotOperatorDummy : public UE::Geometry::TGenericDataOperator<FRoadSnapshotScope>
	{
		virtual void CalculateResult(FProgressCancel* Progress) override { SetResult({}); }
	};

	USplineMeshOpPreviewWithBackgroundCompute* MakeSplineMeshCompute(
		IRoadMeshBuildHost* Host,
		TWeakPtr<MetaRoad::FRoadComputePipeline> ScopeWeak,
		UMetaRoadBuildSettingsBase* Props,
		TSet<FName> Tags,
		TFunction<TUniquePtr<MetaRoad::FSplineMeshOperator>()> MakeOp)
	{
		auto* Compute = NewObject<USplineMeshOpPreviewWithBackgroundCompute>(Host->GetHostObject());
		Compute->PropertySet = Props;
		Compute->GetRebuildTags().Append(Tags);
		Compute->Setup(Host, ScopeWeak, MoveTemp(MakeOp));
		return Compute;
	}

	// Resolve the layer property set for a factory from the scope's target actor's build settings holder,
	// obtained via the host (UMetaRoadPreviewManager returns the Preset working copy when editing; every
	// host ensures its actors have a holder on the game thread before the build). Feeds ONLY the
	// spline-mesh compute wrapper's asset tail — build values come from the params bundle. Runs at
	// pipeline-init time on the game thread, so creating the set here is safe.
	template<typename PropsType>
	PropsType* GetActorPropertySet(IRoadMeshBuildHost* Host, const TWeakPtr<MetaRoad::FRoadComputePipeline>& ScopeWeak)
	{
		if (TSharedPtr<MetaRoad::FRoadComputePipeline> Pin = ScopeWeak.Pin())
		{
			if (UMetaRoadBuildSettings* Settings = Host->GetBuildSettingsForActor(Pin->GetTargetActor()))
			{
				return Cast<PropsType>(Settings->FindOrCreatePropertySet(PropsType::StaticClass()));
			}
		}
		// Safety net — holders are normally ensured before build; CDO defaults keep the op non-null.
		return GetMutableDefault<PropsType>();
	}
}

URoadMeshOpPreviewWithBackgroundCompute* MetaRoad::MakeLayerMeshCompute(
	IRoadMeshBuildHost* Host,
	TWeakPtr<MetaRoad::FRoadComputePipeline> ScopeWeak,
	FName LayerKey,
	TSet<FName> Tags,
	TFunction<TUniquePtr<UE::Geometry::FDynamicMeshOperator>()> MakeOp)
{
	auto* Compute = NewObject<URoadMeshOpPreviewWithBackgroundCompute>(Host->GetHostObject());
	FString AssetName = LayerKey.ToString();
	if (auto Pin = ScopeWeak.Pin(); Pin && !Pin->GetSubGroup().IsNone())
		AssetName += TEXT("_") + Pin->GetSubGroup().ToString();
	Compute->BaseAssetName = AssetName;
	Compute->LayerFactoryKey = LayerKey; // materials-map lookup key into FRoadLayerParams::LayerMaterialsMaps
	Compute->RebuildTags = MoveTemp(Tags);
	Compute->Setup(Host, ScopeWeak, MoveTemp(MakeOp));
	return Compute;
}

TUniquePtr<UE::Geometry::FDynamicMeshOperator> MetaRoad::MakeCancelledMeshOp()
{
	return MakeUnique<FDynamicMeshOperatorDummy>();
}

void FRoadComputeFactoryRegistry::Reset()
{
	Factories.Reset();
}

void FRoadComputeFactoryRegistry::RegisterBuiltinFactories()
{
	//~ THE PARAMS CUT: every MakeOp closure below reads the pipeline's FRoadLayerParams bundle
	//~ (Scope->GetFreshBuildParams(), filled by the host on every call), never a property set — which is
	//~ what lets this registration live in a runtime module while the property sets stay editor-side.
	Factories.Add(MetaRoad::LayerKeys::RoadSurface, FRoadComputeFactory::CreateLambda(
		[](IRoadMeshBuildHost* Host, TWeakPtr<MetaRoad::FRoadComputePipeline> Scope) -> IRoadOpCompute*
		{
			return MetaRoad::MakeLayerMeshCompute(Host, Scope, MetaRoad::LayerKeys::RoadSurface, { RebuildTag::DriveSurface },
				[Scope]() -> TUniquePtr<UE::Geometry::FDynamicMeshOperator>
				{
					const MetaRoad::FRoadLayerParams LP = Scope.Pin()->GetFreshBuildParams();
					if (!LP.Surface.bBuild) return MakeUnique<FDynamicMeshOperatorDummy>();
					auto Op = MakeUnique<MetaRoad::FDriveSurfaceOp>();
					Op->BaseData = Scope.Pin()->GetTriangulationResult();
					Op->IslandZoneType = LP.Surface.IslandZoneType;
					Op->BaseVertexColor = LP.Surface.BaseVertexColor;
					Op->Rut = LP.Surface.Rut;
					Op->Patch = LP.Surface.Patch;
					Op->PlanarFillMaskStrength = LP.Surface.PlanarFillMaskStrength;
					return Op;
				});
		}
	));
	// AFTER the drive surface and before the decals: an overlay is cut out of the surface the first layer
	// builds, and the decal layer lifts a copy of triangles neither of them changed. The ops do not actually
	// depend on each other (each reads the finished FRoadTriangulationData on its own compute), so the order
	// is the authoring order the Details panel shows -- surface, what is painted on it, what wears on top.
	Factories.Add(MetaRoad::LayerKeys::RoadOverlays, FRoadComputeFactory::CreateLambda(
		[](IRoadMeshBuildHost* Host, TWeakPtr<MetaRoad::FRoadComputePipeline> Scope) -> IRoadOpCompute*
		{
			return MetaRoad::MakeLayerMeshCompute(Host, Scope, MetaRoad::LayerKeys::RoadOverlays, { RebuildTag::Overlays },
				[Scope]() -> TUniquePtr<UE::Geometry::FDynamicMeshOperator>
				{
					const MetaRoad::FRoadLayerParams LP = Scope.Pin()->GetFreshBuildParams();
					if (!LP.Overlays.bBuild) return MakeUnique<FDynamicMeshOperatorDummy>();
					auto Op = MakeUnique<MetaRoad::FOverlaysOp>();
					Op->BaseData = Scope.Pin()->GetTriangulationResult();
					Op->Params = LP.Overlays;
					return Op;
				});
		}
	));
	Factories.Add(MetaRoad::LayerKeys::RoadDecals, FRoadComputeFactory::CreateLambda(
		[](IRoadMeshBuildHost* Host, TWeakPtr<MetaRoad::FRoadComputePipeline> Scope) -> IRoadOpCompute*
		{
			return MetaRoad::MakeLayerMeshCompute(Host, Scope, MetaRoad::LayerKeys::RoadDecals, { RebuildTag::Decals },
				[Scope]() -> TUniquePtr<UE::Geometry::FDynamicMeshOperator>
				{
					const MetaRoad::FRoadLayerParams LP = Scope.Pin()->GetFreshBuildParams();
					if (!LP.Decals.bBuild) return MakeUnique<FDynamicMeshOperatorDummy>();
					auto Op = MakeUnique<MetaRoad::FDecalsOp>();
					Op->BaseData = Scope.Pin()->GetTriangulationResult();
					Op->Params = LP.Decals;
					return Op;
				});
		}
	));
	Factories.Add(MetaRoad::LayerKeys::RoadSidewalks, FRoadComputeFactory::CreateLambda(
		[](IRoadMeshBuildHost* Host, TWeakPtr<MetaRoad::FRoadComputePipeline> Scope) -> IRoadOpCompute*
		{
			return MetaRoad::MakeLayerMeshCompute(Host, Scope, MetaRoad::LayerKeys::RoadSidewalks, { RebuildTag::Sidewalks },
				[Scope]() -> TUniquePtr<UE::Geometry::FDynamicMeshOperator>
				{
					const MetaRoad::FRoadLayerParams LP = Scope.Pin()->GetFreshBuildParams();
					if (!LP.Sidewalks.bBuild) return MakeUnique<FDynamicMeshOperatorDummy>();
					auto Op = MakeUnique<MetaRoad::FSidewalksOp>();
					Op->BaseData = Scope.Pin()->GetTriangulationResult();
					return Op;
				});
		}
	));
	Factories.Add(MetaRoad::LayerKeys::RoadCurbs, FRoadComputeFactory::CreateLambda(
		[](IRoadMeshBuildHost* Host, TWeakPtr<MetaRoad::FRoadComputePipeline> Scope) -> IRoadOpCompute*
		{
			return MetaRoad::MakeLayerMeshCompute(Host, Scope, MetaRoad::LayerKeys::RoadCurbs, { RebuildTag::Curbs },
				[Scope]() -> TUniquePtr<UE::Geometry::FDynamicMeshOperator>
				{
					const MetaRoad::FRoadLayerParams LP = Scope.Pin()->GetFreshBuildParams();
					if (!LP.Curbs.bBuild) return MakeUnique<FDynamicMeshOperatorDummy>();
					auto Op = MakeUnique<MetaRoad::FCurbsOp>(Scope.Pin()->GetTriangulationResult());
					Op->UV0Scale = LP.Curbs.UV0Scale;
					Op->OverrideMaterial = LP.Curbs.OverrideMaterial;
					return Op;
				});
		}
	));
	Factories.Add(MetaRoad::LayerKeys::RoadMarks, FRoadComputeFactory::CreateLambda(
		[](IRoadMeshBuildHost* Host, TWeakPtr<MetaRoad::FRoadComputePipeline> Scope) -> IRoadOpCompute*
		{
			return MetaRoad::MakeLayerMeshCompute(Host, Scope, MetaRoad::LayerKeys::RoadMarks, { RebuildTag::Marks },
				[Scope]() -> TUniquePtr<UE::Geometry::FDynamicMeshOperator>
				{
					const MetaRoad::FRoadLayerParams LP = Scope.Pin()->GetFreshBuildParams();
					if (!LP.Marks.bBuild) return MakeUnique<FDynamicMeshOperatorDummy>();
					auto Op = MakeUnique<MetaRoad::FMarksOp>(Scope.Pin()->GetTriangulationResult());
					Op->MarkOffset = LP.Marks.MarkOffset;
					Op->OverrideMaterial = LP.Marks.OverrideMaterial;
					return Op;
				});
		}
	));
#if METAROAD_PRO
	Factories.Add(MetaRoad::LayerKeys::RoadLofting, FRoadComputeFactory::CreateLambda(
		[](IRoadMeshBuildHost* Host, TWeakPtr<MetaRoad::FRoadComputePipeline> Scope) -> IRoadOpCompute*
		{
			return MetaRoad::MakeLayerMeshCompute(Host, Scope, MetaRoad::LayerKeys::RoadLofting, { RebuildTag::Lofting },
				[Scope]() -> TUniquePtr<UE::Geometry::FDynamicMeshOperator>
				{
					const MetaRoad::FRoadLayerParams LP = Scope.Pin()->GetFreshBuildParams();
					if (!LP.Lofting.bBuild) return MakeUnique<FDynamicMeshOperatorDummy>();
					auto Op = MakeUnique<MetaRoad::FLoftingOp>();
					Op->BaseData = Scope.Pin()->GetTriangulationResult();
					Op->OverrideMaterial = LP.Lofting.OverrideMaterial;
					return Op;
				});
		}
	));
#endif
	Factories.Add(MetaRoad::LayerKeys::RoadSplineMeshes, FRoadComputeFactory::CreateLambda(
		[](IRoadMeshBuildHost* Host, TWeakPtr<MetaRoad::FRoadComputePipeline> Scope) -> IRoadOpCompute*
		{
			auto* Props = GetActorPropertySet<URoadAttributesToolProperties>(Host, Scope);
			return MakeSplineMeshCompute(Host, Scope, Props, { RebuildTag::SplineMeshes },
				[Scope]() -> TUniquePtr<MetaRoad::FSplineMeshOperator>
				{
					const MetaRoad::FRoadLayerParams LP = Scope.Pin()->GetFreshBuildParams();
					if (!LP.SplineMeshes.bBuild) return MakeUnique<FSplineMeshOperatorDummy>();
					auto Op = MakeUnique<MetaRoad::FSplineMeshOp>();
					Op->BaseData = Scope.Pin()->GetTriangulationResult();
					Op->bDrawRefSplines = LP.SplineMeshes.bDrawRefSplines;
					return Op;
				});
		}
	));
	Factories.Add(MetaRoad::LayerKeys::RoadSnapshot, FRoadComputeFactory::CreateLambda(
		[](IRoadMeshBuildHost* Host, TWeakPtr<MetaRoad::FRoadComputePipeline> Scope) -> IRoadOpCompute*
		{
			// The result is NOT materialized here: every finished scope is offered to the SOURCE
			// AMetaRoad by the compute itself (TryCommitToSourceActor), for preview and bake alike.
			auto* RoadCompute = NewObject<URoadSnapshotBackgroundCompute>(Host->GetHostObject());
			auto Factory = MakeUnique<MetaRoad::TLambdaGenericDataFactory<FRoadSnapshotScope>>(
				[Scope]() -> TUniquePtr<UE::Geometry::TGenericDataOperator<FRoadSnapshotScope>>
				{
					const MetaRoad::FRoadLayerParams LP = Scope.Pin()->GetFreshBuildParams();
					if (!LP.Snapshot.bBuild) return MakeUnique<FRoadSnapshotOperatorDummy>();
					auto Op = MakeUnique<MetaRoad::FRoadSnapshotOp>();
					Op->BaseData = Scope.Pin()->GetTriangulationResult();
					Op->MaxSquareDistanceFromSpline = LP.Snapshot.MaxSquareDistanceFromSpline;
					Op->MinSegmentLength = LP.Snapshot.MaxSegmentLength;
					// The junction interior's zone, from the same authored value the drive surface and the
					// decal layer read. Without it the capture had to guess, and guessed wrong from the moment
					// the default stopped being Driving.
					Op->IslandZoneType = LP.Snapshot.IslandZoneType;

					// DERIVED FROM THE ACTOR: the mesh is captured when a declared consumer needs it, and asking
					// where the answer lives stops a build setting from contradicting what the road is for. The
					// landscape branch below is the second term, OR'd in there rather than here because it also
					// needs the fit data.
					//
					// bUseWithZoneGraph IS NOT A TERM HERE, and it was one by mistake. The reasoning that added
					// it — "contours became INDICES into the mesh, so ZoneGraph is a consumer of the mesh" — is
					// half right and lands on the wrong half: the indices address the vertex POOL, and the pool
					// is captured UNCONDITIONALLY (RoadSnapshotOp: CaptureVertexPool runs before the gate,
					// CaptureBaseMesh after it). This flag decides the TRIANGLES only, and ZoneGraph reads none
					// — not one reference to GetTriangle, TriangleZones, IsEmitted or NumTriangles exists in
					// FZoneGraphBuilder. So the term bought a measured ~180 KB per actor of triangles nobody
					// reads, on every road with the defaults, while Use With ZoneGraph's own tooltip promised
					// "There is nothing to save by switching it off". It stays what it says it is: the gate on
					// the EXPORT.
					AMetaRoad* SnapshotActor = Scope.Pin()->GetTargetActor();
					Op->bCaptureBaseMesh = SnapshotActor && SnapshotActor->bUseWithPCG;
#if METAROAD_PRO
					// Landscape-mesh capture, driven by the ACTOR's fit mode. This lambda runs on the GAME
					// thread (MakeNewOperator precedes StartBackgroundTask — the ExternalEdgeProfiles
					// guarantee), so the actor defaults and the per-spline resolved settings are snapshotted
					// here; the worker never touches the live actor/components.
					AMetaRoad* Actor = SnapshotActor;
					// !IsNull() rather than Get(): the capture is decided by what the user ASSIGNED, and the
					// target is an always-loaded actor the editor resolves later — asking for the object
					// here would make the channel depend on load order.
					if (Actor && Actor->LandscapeFitMode == ERoadLandscapeFitMode::GeneratedMesh && !Actor->Landscape.IsNull()
						&& Op->BaseData)
					{
						Op->bCaptureLandscapeMesh = true;

						// The fit is a MASK over the base mesh, so it FORCES the channel on regardless of
						// bUseWithPCG. Not a courtesy: the user asked for GeneratedMesh fitting, and honouring
						// a false there would silently produce no imprint at all. Two consumers, one channel,
						// OR'd — a road used only by the landscape still pays for it.
						Op->bCaptureBaseMesh = true;
						Op->LandscapeDefaults = Actor->GetLandscapeDefaults();
						const auto& Clones = Op->BaseData->Inputs.Splines;
						Op->PerSplineLandscapeSettings.Reserve(Clones.Num());
						for (const auto& Clone : Clones)
						{
							FRoadLandscapeSettings Settings = Op->LandscapeDefaults;
							if (const URoadSplineComponent* Origin = Clone.IsValid() ? Clone->GetOriginSpline() : nullptr)
							{
								Origin->ApplyLandscapeOverrides(Settings);
							}
							Op->PerSplineLandscapeSettings.Add(Settings);
						}
					}
#endif
					return Op;
				});
			RoadCompute->SetupWithOwnedFactory(Host, MoveTemp(Factory), Scope);
			RoadCompute->GetRebuildTags().Add(RebuildTag::Snapshot);
			return RoadCompute;
		}
	));

#if !UE_BUILD_SHIPPING
	// Drift guard: every build property-set registry entry (except triangulation) must have a matching
	// compute factory key here, so the single schema in UMetaRoadBuildSettings stays in sync with the factories.
	for (const FMetaRoadBuildPropertySetInfo& Info : UMetaRoadBuildSettings::GetBuildPropertySetInfos())
	{
		ensureMsgf(Info.Key.IsNone() || Factories.Contains(Info.Key),
			TEXT("MetaRoad build property-set '%s' has no matching RoadComputeFactories entry"), *Info.Key.ToString());
	}
#endif

#if !UE_BUILD_SHIPPING && WITH_METADATA
	// SECOND DRIFT GUARD, and the one that catches a MISSPELLING rather than a missing layer.
	//
	// The tag match is Property.HasMetaData(Tag) with no else and no log, so meta = (RebuildSnapshots) on a new
	// property is not a compile error, not a warning, and not a runtime message -- it is a layer that quietly
	// never rebuilds. Nothing else in the codebase can notice: the one existing test checks a single property.
	// So the schema is walked once at startup and every Rebuild* key it carries is required to be claimed.
	//
	// WHAT IT DOES NOT CATCH, because there is nothing to catch: a case-only difference. Metadata is keyed by
	// FName and FName comparison is case-insensitive, so RebuildSnapShot really does match RebuildSnapshot both
	// here and at HasMetaData. Measured, not assumed -- a case-mutation of ToolPropertySets.h left the whole
	// suite green, and only a genuinely different word (RebuildSnapshots) turned this red. The failure this
	// guards is a wrong WORD, not a wrong shift key.
	//
	// WHAT IT CANNOT SEE, said out loud rather than left as a gap: only classes IN the schema are walked, and
	// GetBuildPropertySetInfos() PRO-gates its Lofting entry while ULoftingToolProperties is not PRO-gated. In
	// a Free build its three RebuildLofting properties are therefore invisible here -- correctly, because the
	// layer, the params fill and the Details section are all PRO-gated too, so those properties are unreachable.
	//
	// WITH_METADATA because UPROPERTY metadata does not exist in a cooked build; there, HandlePropertyModified
	// rebuilds everything unconditionally and the whole tag mechanism is inert.
	{
		TSet<FName> Claimed = {
			RebuildTag::DriveSurface, RebuildTag::Overlays, RebuildTag::Decals, RebuildTag::Sidewalks,
			RebuildTag::Curbs, RebuildTag::Marks, RebuildTag::Lofting, RebuildTag::SplineMeshes,
			RebuildTag::Snapshot,
		};
		// Not a layer: the pipeline claims it itself, ahead of the layer loop.
		Claimed.Add(FName("RebuildAll"));

		for (const FMetaRoadBuildPropertySetInfo& Info : UMetaRoadBuildSettings::GetBuildPropertySetInfos())
		{
			const UClass* Schema = Info.PropsClass.Get();
			if (Schema == nullptr)
			{
				continue;
			}
			for (TFieldIterator<FProperty> It(Schema, EFieldIterationFlags::IncludeSuper); It; ++It)
			{
				const TMap<FName, FString>* MetaMap = It->GetMetaDataMap();
				if (MetaMap == nullptr)
				{
					continue;
				}
				for (const TPair<FName, FString>& Meta : *MetaMap)
				{
					const FString Key = Meta.Key.ToString();
					if (!Key.StartsWith(TEXT("Rebuild"), ESearchCase::CaseSensitive) || Claimed.Contains(Meta.Key))
					{
						continue;
					}
					ensureMsgf(false,
						TEXT("MetaRoad: %s::%s carries meta tag '%s', which no layer claims -- editing it will ")
						TEXT("rebuild nothing, silently. Spell it as one of the tags in RebuildTag, or register a ")
						TEXT("layer that claims it."),
						*Schema->GetName(), *It->GetName(), *Key);
				}
			}
		}
	}
#endif
}
