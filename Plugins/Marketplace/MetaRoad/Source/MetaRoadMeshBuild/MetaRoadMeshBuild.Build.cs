/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

using UnrealBuildTool;

/**
 * THE WHOLE mesh build of MetaRoad as one RUNTIME module: the arrangement/triangulation data model, the
 * build stages, all eight layer ops (surface, decals, sidewalks, curbs, marks, spline-meshes, lofting,
 * snapshot), density/refinement, the compute pipeline + factory registry, the host interface, the authoring
 * property sets + UMetaRoadBuildSettings, and the PRO landscape capture.
 *
 * Runtime rather than Editor because nothing in the pipeline needs the editor (proven by a mechanized
 * audit: the modeling stack it stands on — ModelingOperators, ModelingComponents, ITF — is Runtime-type),
 * and both roadmaps need it loadable in a game: runtime road building, and PCG nodes wrapping the ops.
 *
 * What stays in MetaRoadEditor is HOSTING, not building: the hosts/mode/UI, and the asset-writing tail
 * (AssetUtils::CreateMeshObject) reached through the host virtual IRoadMeshBuildHost::WriteLayerMesh —
 * where a finished mesh goes is host policy, and content assets are an editor answer.
 */
public class MetaRoadMeshBuild : ModuleRules
{
	public MetaRoadMeshBuild(ReadOnlyTargetRules Target) : base(Target)
	{
		IWYUSupport = IWYUSupport.None;

		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"MetaRoad",
				"InteractiveToolsFramework",
				"GeometryCore",
				"GeometryFramework",
				"GeometryAlgorithms",
				"DynamicMesh",
				"ModelingComponents",
				"ModelingOperators",
			}
		);

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"CoreUObject",
				"Engine",

				// CreateLayerTransientStaticMesh (RoadLayerMeshWriters.cpp): FDynamicMesh3 -> FMeshDescription
				// -> UStaticMesh::BuildFromMeshDescriptions, all runtime-legal.
				"MeshDescription",
				"StaticMeshDescription",
				"MeshConversion",
			}
		);
	}
}
