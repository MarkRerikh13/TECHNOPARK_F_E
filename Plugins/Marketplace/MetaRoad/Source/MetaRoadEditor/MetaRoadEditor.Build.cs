/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

using System.IO;
using UnrealBuildTool;

public class MetaRoadEditor : ModuleRules
{
	public MetaRoadEditor(ReadOnlyTargetRules Target) : base(Target)
	{
        IWYUSupport = IWYUSupport.None;

        PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"ComponentVisualizers",
				"MetaRoad",
				"MetaRoadMeshBuild",
				"InteractiveToolsFramework",
				"GeometryCore",
				"GeometryFramework",
				"GeometryAlgorithms",
				"DynamicMesh",
				"MeshConversion",
				"MeshDescription",
				"StaticMeshDescription",
				"ModelingComponents",
				"ModelingOperators",
				"ModelingToolsEditorMode",
				"SceneOutliner",
				"MeshModelingTools",
				"DeveloperSettings",
            }
		);
			
		
		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"CoreUObject",
				"Engine",
				"Slate",
				"SlateCore",
				"UnrealEd",
				"LevelEditor",
				"InputCore",
				"EditorFramework",
				"Kismet",
				"Projects",
				"ApplicationCore",
				"DetailCustomizations",
				"EditorInteractiveToolsFramework",
				"ModelingComponentsEditorOnly",
				"StructUtilsEditor",
				"PropertyEditor",
				"ImageCore",
				"HTTP",
				"RHI",
				"RenderCore",
				"CurveEditor",
                "EditorWidgets",
                "ZoneGraph",
                "ToolMenus",
                "ToolPresetAsset",
                "ToolPresetEditor",
                "ModelingEditorUI",
                "ModelingUI",
                "ModelingComponentsEditorOnly",
                "WidgetRegistration",
                "StatusBar",
                "ToolWidgets",
                "EditorConfig",
                "AssetTools",
                "ContentBrowser",
                "ContentBrowserData",
                "KismetWidgets",
                "Blutility",
                "AssetDefinition",
                "EngineAssetDefinitions",
                "SceneOutliner",
                "Landscape",
                "Foliage",
                "DesktopPlatform",
                "AdvancedPreviewScene",
                "ActionableMessage",
            }
		);

		AddEngineThirdPartyPrivateStaticDependencies(Target, "Nanosvg");

		// FBX export: UnFbx::FFbxExporter lives in a private UnrealEd header, and including it pulls in the
		// FBX SDK headers — add the private include path + the FBX third-party dependency.
		PrivateIncludePaths.Add(Path.Combine(EngineDirectory, "Source", "Editor", "UnrealEd", "Private"));

		// The build core keeps three things PRIVATE that this module reaches for. The whole reach, so it can be
		// checked rather than believed — 3 files, 4 include lines, 3 headers:
		//   ToolPropertySets.h        — RoadLayerAssetWriter (UTriangulateRoadToolProperties + the phys
		//                               interface), MetaRoadSnapshotBuildHost (URoadSnapshotToolProperties).
		//   RoadJointWalk.h           — MetaRoadSnapshotBuildHost, ComputeCrossScopeDigest: the cross-actor
		//                               half of "out of date".
		//   Ops/RoadLandscapeCapture.h — LandscapeRoadSpline, BuildLandscapeInterior.
		// NOT details panels: nothing under Private/DetailCustomizations includes a build-core private header.
		// The reach stays inward-only (this module hosting the build, never the reverse) — the same precedent
		// as MetaRoadTests reaching into Private folders, and UnrealEd's private path right above.
		PrivateIncludePaths.Add(Path.Combine(ModuleDirectory, "..", "MetaRoadMeshBuild", "Private"));
		AddEngineThirdPartyPrivateStaticDependencies(Target, "FBX");
	}
}
