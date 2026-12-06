/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "RoadComponentDetails.h"
#include "DetailLayoutBuilder.h"
#include "DetailCategoryBuilder.h"
#include "Components/RoadComponent.h"
#include "MetaRoadEditorModule.h"
#include "DetailWidgetRow.h"
#include "GameFramework/Actor.h"
#include "Components/ActorComponent.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SMenuAnchor.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"

#define LOCTEXT_NAMESPACE "RoadComponentDetails"

namespace RoadComponentDetailsLocal
{
	/** Name of the FName property every IRoadComponent implementation must declare — see IRoadComponent. */
	static const TCHAR* SubGroupPropertyName = TEXT("SubGroup");
}

TSharedRef<IDetailCustomization> FRoadComponentDetails::MakeInstance()
{
	return MakeShareable(new FRoadComponentDetails);
}

void FRoadComponentDetails::CustomizeDetails(IDetailLayoutBuilder& DetailBuilder)
{
	TArray<TWeakObjectPtr<UObject>> ObjectsBeingCustomized;
	DetailBuilder.GetObjectsBeingCustomized(ObjectsBeingCustomized);

	// Every selected object must be an editable road component. Templates (CDOs / archetypes) are excluded:
	// a sub-group is a per-instance placement decision, and the sibling scan below needs a real owner actor.
	if (ObjectsBeingCustomized.IsEmpty())
	{
		return;
	}
	for (const TWeakObjectPtr<UObject>& Object : ObjectsBeingCustomized)
	{
		const UActorComponent* Comp = Cast<UActorComponent>(Object.Get());
		if (!Comp || Comp->IsTemplate() || !Cast<IRoadComponent>(Object.Get()))
		{
			return;
		}
	}

	// Resolved by name, not GET_MEMBER_NAME_CHECKED: the declaring class differs per component family.
	// Safe because this customization is only ever registered on the class that DECLARES SubGroup, which is
	// also the class the engine scopes GetProperty to (see SetCurrentCustomizationClass).
	TSharedRef<IPropertyHandle> SubGroupHandle = DetailBuilder.GetProperty(RoadComponentDetailsLocal::SubGroupPropertyName);
	if (!SubGroupHandle->IsValidHandle())
	{
		return;
	}
	SubGroupHandle->MarkHiddenByCustomization();

	IDetailCategoryBuilder& RoadCategory = DetailBuilder.EditCategory("Road");

	// Build the widget before the AddCustomRow chain.
	// [&]() immediately-invoked lambda inside Slate operator[] is parsed by MSVC
	// as a C++ attribute specifier (C3750), so we construct the tree here instead.
	struct FSubGroupState { TSharedPtr<SMenuAnchor> Anchor; };
	TSharedPtr<FSubGroupState> SubGroupState = MakeShared<FSubGroupState>();

	auto GetGroupMenuContent = [ObjectsBeingCustomized, SubGroupHandle]() -> TSharedRef<SWidget>
	{
		// Union over the owners of every selected component (a multi-selection can span actors), and over
		// every generation participant on each: crosswalks and mark/sidewalk splines carry a SubGroup too,
		// so a name defined on one of them must be offered here as well.
		TArray<FName> Groups;
		for (const TWeakObjectPtr<UObject>& Object : ObjectsBeingCustomized)
		{
			const UActorComponent* Comp = Cast<UActorComponent>(Object.Get());
			AActor* Owner = Comp ? Comp->GetOwner() : nullptr;
			if (!Owner)
			{
				continue;
			}
			for (UActorComponent* Sib : Owner->GetComponentsByInterface(URoadComponent::StaticClass()))
			{
				const IRoadComponent* RoadComp = Cast<IRoadComponent>(Sib);
				if (RoadComp && !RoadComp->GetSubGroup().IsNone())
				{
					Groups.AddUnique(RoadComp->GetSubGroup());
				}
			}
		}

		FMenuBuilder MenuBuilder(true, nullptr);
		MenuBuilder.AddMenuEntry(
			LOCTEXT("GroupNone", "(none)"), FText::GetEmpty(), FSlateIcon(),
			FUIAction(FExecuteAction::CreateLambda([SubGroupHandle]()
			{
				SubGroupHandle->SetValue(NAME_None);
			})));
		if (!Groups.IsEmpty())
		{
			MenuBuilder.AddSeparator();
			for (const FName& ID : Groups)
			{
				MenuBuilder.AddMenuEntry(
					FText::FromName(ID), FText::GetEmpty(), FSlateIcon(),
					FUIAction(FExecuteAction::CreateLambda([SubGroupHandle, ID]()
					{
						SubGroupHandle->SetValue(ID);
					})));
			}
		}
		else
		{
			MenuBuilder.AddWidget(
				SNew(SBox).HAlign(HAlign_Center)
				[
					SNew(STextBlock)
					.Text(LOCTEXT("NoGroups", "No sub-groups defined yet"))
					.Font(IDetailLayoutBuilder::GetDetailFont())
				],
				FText::GetEmpty());
		}
		return MenuBuilder.MakeWidget();
	};

	TSharedRef<SMenuAnchor> SubGroupWidget = SNew(SMenuAnchor)
		.Placement(MenuPlacement_ComboBox)
		.OnGetMenuContent_Lambda(GetGroupMenuContent)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1.0f)
			[
				SNew(SEditableTextBox)
				.Font(IDetailLayoutBuilder::GetDetailFont())
				.Text_Lambda([SubGroupHandle]()
				{
					FName Value;
					// Multi-selection with differing values: GetValue reports MultipleValues and leaves
					// Value untouched, so show the standard placeholder instead of one object's name.
					if (SubGroupHandle->GetValue(Value) == FPropertyAccess::MultipleValues)
					{
						return LOCTEXT("MultipleValues", "Multiple Values");
					}
					return Value.IsNone() ? FText::GetEmpty() : FText::FromName(Value);
				})
				.OnTextCommitted_Lambda([SubGroupHandle](const FText& Text, ETextCommit::Type)
				{
					const FString Str = Text.ToString().TrimStartAndEnd();
					// Committing the untouched placeholder must not stamp it onto every selected component.
					if (Str.Equals(LOCTEXT("MultipleValues", "Multiple Values").ToString()))
					{
						return;
					}
					// SetValue writes to EVERY selected object inside one transaction — multi-edit and undo
					// both come from the property handle, so there is nothing to batch by hand here.
					SubGroupHandle->SetValue(Str.IsEmpty() ? NAME_None : FName(*Str));
				})
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Fill).Padding(FMargin(2, 0))
			[
				SNew(SButton)
				.ButtonStyle(FAppStyle::Get(), "SimpleButton")
				.OnClicked_Lambda([SubGroupState]() -> FReply
				{
					if (SubGroupState->Anchor.IsValid())
						SubGroupState->Anchor->SetIsOpen(!SubGroupState->Anchor->IsOpen());
					return FReply::Handled();
				})
				[
					SNew(SImage)
					.Image(FAppStyle::GetBrush("ComboButton.Arrow"))
					.ColorAndOpacity(FSlateColor::UseForeground())
				]
			]
		];
	SubGroupState->Anchor = SubGroupWidget;

	RoadCategory.AddCustomRow(LOCTEXT("SubGroup", "Sub Group"))
	.NameContent()
	[
		SubGroupHandle->CreatePropertyNameWidget()
	]
	.ValueContent()
	.MaxDesiredWidth(TOptional<float>())
	[
		SubGroupWidget
	];
}

#undef LOCTEXT_NAMESPACE
