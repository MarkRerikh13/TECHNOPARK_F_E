/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "EditorMode/Widgets/SMetaRoadPresetPicker.h"

#include "Framework/Application/SlateApplication.h"
#include "Styling/AppStyle.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/SListView.h"
#include "Widgets/Views/STableRow.h"

#define LOCTEXT_NAMESPACE "SMetaRoadPresetPicker"

namespace
{
	/** Wide enough that a preset name is readable, short enough that the combo does not become a panel. */
	constexpr float PickerWidth = 260.f;
	/** About eight rows; past that the list scrolls rather than growing off the screen. */
	constexpr float PickerMaxListHeight = 220.f;
}

void SMetaRoadPresetPicker::Construct(const FArguments& InArgs)
{
	OnPresetPicked = InArgs._OnPresetPicked;
	IsPresetSelected = InArgs._IsPresetSelected;

	All.Reserve(InArgs._Presets.Num());
	for (const FAssetData& AssetData : InArgs._Presets)
	{
		All.Add(MakeShared<FAssetData>(AssetData));
	}
	Filtered = All;

	ChildSlot
	[
		SNew(SBox)
		.WidthOverride(PickerWidth)
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight().Padding(FMargin(2.f, 2.f, 2.f, 4.f))
			[
				SAssignNew(SearchBox, SSearchBox)
				.HintText(LOCTEXT("SearchHint", "Search presets"))
				.OnTextChanged(this, &SMetaRoadPresetPicker::OnFilterTextChanged)
				.OnTextCommitted(this, &SMetaRoadPresetPicker::OnFilterTextCommitted)
			]
			+ SVerticalBox::Slot().AutoHeight()
			[
				SNew(SBox)
				.MaxDesiredHeight(PickerMaxListHeight)
				[
					SAssignNew(ListView, SListView<TSharedPtr<FAssetData>>)
					.ListItemsSource(&Filtered)
					.SelectionMode(ESelectionMode::Single)
					.OnGenerateRow(this, &SMetaRoadPresetPicker::MakeRow)
					// Click, not select-then-confirm: this is a menu, and one click is what a menu entry cost
					// before this widget replaced them.
					.OnMouseButtonClick(this, &SMetaRoadPresetPicker::OnItemClicked)
				]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(FMargin(8.f, 6.f))
			[
				SNew(STextBlock)
				.Text(this, &SMetaRoadPresetPicker::GetEmptyMessage)
				.Visibility(this, &SMetaRoadPresetPicker::GetEmptyMessageVisibility)
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			]
		]
	];

	// The menu opens with the caret already in the search box, so filtering costs no click. Deferred by one
	// frame on purpose: the widget is built while the menu window is still being assembled, and Slate refuses
	// focus to a widget whose window is not yet shown.
	RegisterActiveTimer(0.f, FWidgetActiveTimerDelegate::CreateLambda(
		[WeakSearch = TWeakPtr<SSearchBox>(SearchBox)](double, float)
		{
			if (TSharedPtr<SSearchBox> Box = WeakSearch.Pin())
			{
				FSlateApplication::Get().SetKeyboardFocus(Box, EFocusCause::SetDirectly);
			}
			return EActiveTimerReturnType::Stop;
		}));
}

TSharedRef<ITableRow> SMetaRoadPresetPicker::MakeRow(TSharedPtr<FAssetData> Item, const TSharedRef<STableViewBase>& OwnerTable)
{
	const FSoftObjectPath Path = Item.IsValid() ? Item->ToSoftObjectPath() : FSoftObjectPath();
	const bool bSelected = IsPresetSelected.IsBound() && IsPresetSelected.Execute(Path);

	return SNew(STableRow<TSharedPtr<FAssetData>>, OwnerTable)
		.Style(&FAppStyle::Get().GetWidgetStyle<FTableRowStyle>("TableView.Row"))
		.ToolTipText(FText::FromString(Path.ToString()))
		[
			SNew(SHorizontalBox)
			// The check occupies its column whether or not it is drawn, so names line up down the list
			// instead of shifting by an icon width when the applied preset scrolls past.
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(FMargin(4.f, 2.f, 6.f, 2.f))
			[
				SNew(SImage)
				.Image(FAppStyle::Get().GetBrush("Icons.Check"))
				.ColorAndOpacity(FSlateColor::UseForeground())
				.Visibility(bSelected ? EVisibility::Visible : EVisibility::Hidden)
			]
			+ SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center).Padding(FMargin(0.f, 2.f, 4.f, 2.f))
			[
				SNew(STextBlock)
				.Text(Item.IsValid() ? FText::FromName(Item->AssetName) : FText::GetEmpty())
			]
		];
}

void SMetaRoadPresetPicker::OnFilterTextChanged(const FText& NewText)
{
	FilterText = NewText;
	ApplyFilter();
}

void SMetaRoadPresetPicker::OnFilterTextCommitted(const FText& NewText, ETextCommit::Type CommitType)
{
	// Enter applies the ONE remaining match. With several still showing there is no answer to commit to, and
	// picking the first would depend on asset-registry order, which is not something a user can see.
	if (CommitType == ETextCommit::OnEnter && Filtered.Num() == 1)
	{
		OnItemClicked(Filtered[0]);
	}
}

void SMetaRoadPresetPicker::OnItemClicked(TSharedPtr<FAssetData> Item)
{
	if (!Item.IsValid())
	{
		return;
	}

	// EVERYTHING THIS NEEDS IS COPIED TO THE STACK FIRST, and that is not tidiness: DismissAllMenus tears the
	// menu window down and this widget with it, so reading OnPresetPicked -- a MEMBER -- afterwards would be a
	// use-after-free that happens to survive most of the time, which is the worst kind.
	const FSoftObjectPath Path = Item->ToSoftObjectPath();
	const FOnMetaRoadPresetPicked Callback = OnPresetPicked;

	// Dismiss BEFORE applying, matching what a plain menu entry does (FMenuEntryBlock closes, then executes):
	// applying rebuilds the live preview, and a menu still standing over a rebuilding viewport reads as a hang.
	FSlateApplication::Get().DismissAllMenus();
	Callback.ExecuteIfBound(Path);
}

void SMetaRoadPresetPicker::ApplyFilter()
{
	const FString Needle = FilterText.ToString().TrimStartAndEnd();

	Filtered.Reset();
	for (const TSharedPtr<FAssetData>& Item : All)
	{
		if (!Item.IsValid())
		{
			continue;
		}
		// Substring, case-insensitive, on the asset NAME only. Not the package path: a project keeps its
		// presets in one folder, so matching the path makes every preset match the folder's own name.
		if (Needle.IsEmpty() || Item->AssetName.ToString().Contains(Needle))
		{
			Filtered.Add(Item);
		}
	}

	if (ListView.IsValid())
	{
		ListView->RequestListRefresh();
	}
}

FText SMetaRoadPresetPicker::GetEmptyMessage() const
{
	// Two different facts, and a user acts on them differently: create one, or clear the filter.
	if (All.IsEmpty())
	{
		return LOCTEXT("NoPresetsAtAll", "No build presets");
	}
	return FText::Format(LOCTEXT("NoPresetsMatch", "No preset matches '{0}'"), FilterText);
}

EVisibility SMetaRoadPresetPicker::GetEmptyMessageVisibility() const
{
	return Filtered.IsEmpty() ? EVisibility::Visible : EVisibility::Collapsed;
}

#undef LOCTEXT_NAMESPACE
