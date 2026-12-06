/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "Utils/ObjectUtils.h"
#include "Async/Async.h"
#include "Async/Future.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/AssetData.h"
#include "Modules/ModuleManager.h"
#include "Engine/Blueprint.h"
#include "GameFramework/Actor.h"
#include "UObject/UObjectIterator.h"

FString MetaRoad::GenerateValidComponentName(const FString& DesiredName, AActor* ComponentOwner)
{
	check(ComponentOwner);

	FString ComponentTypeName = DesiredName;

	// Strip off 'Component' if the class ends with that.  It just looks better in the UI.
	FString SuffixToStrip(TEXT("Component"));
	if (ComponentTypeName.EndsWith(SuffixToStrip))
	{
		ComponentTypeName.LeftInline(ComponentTypeName.Len() - SuffixToStrip.Len(), EAllowShrinking::No);
	}

	// Strip off 'Actor' if the class ends with that so as not to confuse actors with components
	SuffixToStrip = TEXT("Actor");
	if (ComponentTypeName.EndsWith(SuffixToStrip))
	{
		ComponentTypeName.LeftInline(ComponentTypeName.Len() - SuffixToStrip.Len(), EAllowShrinking::No);
	}

	// Try to create a name without any numerical suffix first. "Available" is a FindObjectFast probe on the
	// owner — the same test FComponentEditorUtils::IsComponentNameAvailable performs, without the editor module.
	int32 Counter = 1;
	FString ComponentInstanceName = ComponentTypeName;
	while (FindObjectFast<UObject>(ComponentOwner, FName(*ComponentInstanceName)) != nullptr)
	{
		// Assign the lowest possible numerical suffix
		ComponentInstanceName = FString::Printf(TEXT("%s%d"), *ComponentTypeName, Counter++);
	}

	return ComponentInstanceName;
}

TSet<UClass*> MetaRoad::GetAllClassesOfSubClass(const UClass* BaseClass)
{
	// The body touches TObjectIterator, the AssetRegistry and loads assets — all of which
	// require the GameThread. When called from a worker thread, marshal the call onto the
	// GameThread (where IsInGameThread() is true, so the body runs) and block until done.
	if (!IsInGameThread())
	{
		const TSharedRef<TPromise<TSet<UClass*>>, ESPMode::ThreadSafe> Promise =
			MakeShared<TPromise<TSet<UClass*>>, ESPMode::ThreadSafe>();

		AsyncTask(ENamedThreads::GameThread, [BaseClass, Promise]()
		{
			Promise->SetValue(GetAllClassesOfSubClass(BaseClass));
		});

		return Promise->GetFuture().Get();
	}

	TSet<UClass*> OutClasses;

	auto NativeClassFilter = [BaseClass] (const UClass* Class) -> bool
	{
		return Class->IsChildOf(BaseClass) && Class->IsNative() &&
			!Class->HasAnyClassFlags(CLASS_Deprecated | CLASS_NewerVersionExists | CLASS_Abstract) &&
			!Class->GetName().StartsWith(TEXT("SKEL_")) && !Class->GetName().StartsWith(TEXT("REINST_"));
	};

	auto BlueprintClassFilter = [BaseClass](const FAssetData & BlueprintClassData)
	{
		const FString NativeParentClassPath = BlueprintClassData.GetTagValueRef<FString>(FBlueprintTags::NativeParentClassPath);
		const FSoftClassPath ClassPath(NativeParentClassPath);

		UClass* NativeParentClass = ClassPath.ResolveClass();

		return NativeParentClass // Class may have been removed, or renamed and not correctly redirected
			&& (NativeParentClass == BaseClass || NativeParentClass->IsChildOf(BaseClass));
	};

	// First search native classes
	for (TObjectIterator<UClass> ClassIt; ClassIt; ++ClassIt)
	{
		UClass* Class = *ClassIt;
		if (NativeClassFilter(Class))
		{
			OutClasses.Add(Class);
		}
	}

	FAssetRegistryModule& AssetRegistryModule = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));
	IAssetRegistry& AssetRegistry = AssetRegistryModule.Get();

	TArray<FAssetData> BlueprintList;
	AssetRegistry.GetAssetsByClass(UBlueprint::StaticClass()->GetClassPathName(), BlueprintList, true);

	for (const FAssetData& AssetData : BlueprintList)
	{
		if (BlueprintClassFilter(AssetData))
		{
			// If there are a lot of assets, this may be slow.
			UBlueprint* BlueprintAsset = Cast<UBlueprint>(AssetData.GetAsset());
			UClass* LoadedClass = BlueprintAsset->GeneratedClass;
			if (ensure(LoadedClass && BlueprintAsset->ParentClass))
			{
				OutClasses.Add(LoadedClass);
			}
		}
	}

	return OutClasses;
}

EObjectFlags MetaRoad::GetArchetypeSubobjectFlags(const UObject* Outer)
{
	// A CDO carries RF_ArchetypeObject as well (UClass::CreateDefaultObject), and so does every subobject this
	// has already been applied to -- which is what makes it reach a subobject of a subobject.
	return (Outer && Outer->HasAnyFlags(RF_ArchetypeObject))
		? (RF_Public | RF_ArchetypeObject)
		: RF_NoFlags;
}

void MetaRoad::ApplyArchetypeSubobjectFlags(UObject* Subobject)
{
	if (Subobject)
	{
		const EObjectFlags Flags = GetArchetypeSubobjectFlags(Subobject->GetOuter());
		if (Flags != RF_NoFlags)
		{
			Subobject->SetFlags(Flags);
		}
	}
}
