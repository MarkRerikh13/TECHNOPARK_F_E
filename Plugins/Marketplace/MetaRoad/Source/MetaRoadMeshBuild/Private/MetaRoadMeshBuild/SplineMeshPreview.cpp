/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "MetaRoadMeshBuild/SplineMeshPreview.h"
#include "Engine/World.h"
#include "SceneInterface.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(SplineMeshPreview)

using namespace UE::Geometry;

namespace
{
	// Detach + unregister + destroy every owned component of Actor except its root. Shared by Disconnect() and
	// UpdatePreview(), which both clear the previously-built preview components before rebuilding / tearing down.
	void DestroyOwnedComponentsExceptRoot(AActor* Actor)
	{
		TArray<USceneComponent*> SceneComponents;
		Actor->GetComponents(SceneComponents);
		for (auto* Component : SceneComponents)
		{
			if (Component != Actor->GetRootComponent() && IsValid(Component))
			{
				Actor->RemoveOwnedComponent(Component);
				Component->UnregisterComponent();
				Component->DestroyComponent();
			}
		}
	}
}


USplineMeshPreview::USplineMeshPreview()
{
}

USplineMeshPreview::~USplineMeshPreview()
{
	checkf(TemporaryParentActor == nullptr, TEXT("You must explicitly Disconnect() USplineMeshPreview before it is GCd"));
}

void USplineMeshPreview::CreateInWorld(UWorld* World, const FTransform& WithTransform)
{
	FRotator Rotation(0.0f, 0.0f, 0.0f);
	FActorSpawnParameters SpawnInfo;
	// RF_Transient instead of the default RF_Transactional: a preview actor has no business in the undo
	// buffer. Modify() on it becomes a no-op, so destroying it inside a transaction cannot bring a zombie
	// preview back on Ctrl+Z. (It does NOT keep the spawn itself out of the transaction — SpawnActor
	// modifies the LEVEL, which is why TemporaryParentActor must stay a tracked reference.)
	SpawnInfo.ObjectFlags = RF_Transient;
	TemporaryParentActor = World->SpawnActor<APreviewMeshActor>(FVector::ZeroVector, Rotation, SpawnInfo);

	USceneComponent* RootComponent = NewObject<USceneComponent>(TemporaryParentActor);
	RootComponent->SetMobility(EComponentMobility::Static);
	TemporaryParentActor->AddOwnedComponent(RootComponent);
	TemporaryParentActor->SetRootComponent(RootComponent);
	RootComponent->RegisterComponent();

	TemporaryParentActor->SetActorTransform(WithTransform);
}


void USplineMeshPreview::Disconnect()
{
	// IsValid, not != nullptr: an undo can leave the actor orphaned and something else can have marked it
	// garbage in the meantime. Teardown then has nothing left to do — but the pointer must still be cleared,
	// or the destructor's checkf fires.
	if (IsValid(TemporaryParentActor))
	{
		TArray<AActor*> AttachedActors;
		TemporaryParentActor->GetAttachedActors(AttachedActors, true, true);
		for (auto& It : AttachedActors)
		{
			if (IsValid(It))
			{
				It->Destroy();
			}
		}

		DestroyOwnedComponentsExceptRoot(TemporaryParentActor);

		// The root can be gone independently of the actor (undo restoring an actor to a pre-SetRootComponent
		// state, GC nulling a garbage component), and UnregisterComponent() on null reads a member off it.
		if (USceneComponent* Root = TemporaryParentActor->GetRootComponent())
		{
			TemporaryParentActor->RemoveOwnedComponent(Root);
			Root->UnregisterComponent();
			Root->DestroyComponent();
		}

		TemporaryParentActor->Destroy();
	}

	TemporaryParentActor = nullptr;
}

FTransform USplineMeshPreview::GetTransform() const
{
	if (IsValid(TemporaryParentActor))
	{
		return TemporaryParentActor->GetTransform();
	}
	return FTransform();
}

void USplineMeshPreview::SetTransform(const FTransform& UseTransform)
{
	if (IsValid(TemporaryParentActor))
	{
		if (!TemporaryParentActor->GetActorTransform().Equals(UseTransform))
		{
			TemporaryParentActor->SetActorTransform(UseTransform);
			NotifyWorldPathTracedOutputInvalidated();
		}
	}
}

void USplineMeshPreview::SetVisible(bool bVisible)
{
	if (!IsValid(TemporaryParentActor))
	{
		return;
	}

	TemporaryParentActor->ForEachComponent<USceneComponent>(true, [this, bVisible](USceneComponent* Component)
	{
		if (Component->IsVisible() != bVisible && Component != TemporaryParentActor->GetRootComponent())
		{
			Component->SetVisibility(bVisible, true);
			NotifyWorldPathTracedOutputInvalidated();
		}
	});
}

/*
bool USplineMeshPreview::IsVisible() const
{
	if (DynamicMeshComponent != nullptr)
	{
		return DynamicMeshComponent->IsVisible();
	}
	return false;
}
*/

void USplineMeshPreview::ClearPreview() 
{
	UpdatePreview({});
}


void USplineMeshPreview::UpdatePreview(TUniquePtr<MetaRoad::FSplineMeshSegments>&& InMeshSegments)
{
	MeshSegments = MoveTemp(InMeshSegments);
	UpdatePreview();
}

void USplineMeshPreview::NotifyWorldPathTracedOutputInvalidated()
{
	if (IsValid(TemporaryParentActor))
	{
		UWorld* World = TemporaryParentActor->GetWorld();
		if (World && World->Scene && FApp::CanEverRender())
		{
			World->Scene->InvalidatePathTracedOutput();
		}
	}
}

void USplineMeshPreview::UpdatePreview()
{
	// Same reason as Disconnect(): the actor can be gone under us between CreateInWorld and a rebuild.
	if (!IsValid(TemporaryParentActor))
	{
		return;
	}

	DestroyOwnedComponentsExceptRoot(TemporaryParentActor);

	TArray<AActor*> AttachedActors;
	TemporaryParentActor->GetAttachedActors(AttachedActors, true, true);
	for (auto& It : AttachedActors)
	{
		if (IsValid(It))
		{
			It->Destroy();
		}
	}

	// Null after ClearPreview()/ExtractMeshSegments(): the components above are already gone, which IS the
	// cleared preview.
	if (MeshSegments)
	{
		MeshSegments->BuildComponents(TemporaryParentActor, true);
	}
}

