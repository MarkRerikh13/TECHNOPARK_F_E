/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h" // EObjectFlags

class AActor;
class UObject;

namespace MetaRoad
{
	/** A component name that is free on ComponentOwner: DesiredName with "Component"/"Actor" suffixes
	 *  stripped and the lowest numeric suffix appended if taken. Runtime mirror of the editor's
	 *  FComponentEditorUtils::IsComponentNameAvailable loop (which is a FindObjectFast probe) — moved out of
	 *  AssetUtils in stage A3 because the Generate attributes create their components at runtime too. */
	METAROAD_API FString GenerateValidComponentName(const FString& DesiredName, AActor* ComponentOwner);

	/** Every concrete class deriving from BaseClass: native classes via TObjectIterator plus Blueprint
	 *  classes via the AssetRegistry (loading them — game-thread only; a worker caller is marshalled onto
	 *  the game thread and blocks). In a cooked build the Blueprint-asset query is empty and only loaded
	 *  native/BP classes are found. */
	METAROAD_API TSet<UClass*> GetAllClassesOfSubClass(const UClass* BaseClass);

	/**
	 * The flags a subobject needs because of WHERE it lives: RF_Public | RF_ArchetypeObject when Outer is an
	 * archetype (a Blueprint component template, a class default object or a subobject of either), none
	 * otherwise. OR them into every NewObject whose outer can be one.
	 *
	 * An archetype's subobjects are archetypes, and archetypes must be public. Placing a Blueprint duplicates
	 * its component templates and instances its CDO's subobjects under the SAME names, UE resolves each copy's
	 * archetype by name inside the template (UObjectArchetype.cpp), and SavePackage imports every export's
	 * archetype. A private one there makes the LEVEL unsaveable -- "Illegal reference to private object" --
	 * with nothing in the level pointing at it. The engine gives the subobjects it creates these flags itself
	 * (RF_PropagateToSubObjects); a NewObject call with default or explicit flags does not.
	 *
	 * Pinned by MetaRoad.Template.PlacedTemplateLetsTheLevelSave.
	 */
	METAROAD_API EObjectFlags GetArchetypeSubobjectFlags(const UObject* Outer);

	/**
	 * Gives an EXISTING subobject the flags above, judged by its direct outer; a no-op when that outer is not an
	 * archetype. For objects saved before they were created with them -- call it where they load.
	 */
	METAROAD_API void ApplyArchetypeSubobjectFlags(UObject* Subobject);
}
