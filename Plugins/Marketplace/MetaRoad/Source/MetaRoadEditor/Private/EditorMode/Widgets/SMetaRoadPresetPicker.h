/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "AssetRegistry/AssetData.h"
#include "Widgets/SCompoundWidget.h"

class ITableRow;
class SSearchBox;
class STableViewBase;
template <typename ItemType> class SListView;

/** Apply the preset at this path. */
DECLARE_DELEGATE_OneParam(FOnMetaRoadPresetPicked, FSoftObjectPath);

/** Is the preset at this path the one currently applied? Drives the check mark. */
DECLARE_DELEGATE_RetVal_OneParam(bool, FIsMetaRoadPresetSelected, FSoftObjectPath);

/**
 * SMetaRoadPresetPicker
 *
 * The searchable body of the build-preset combo: a filter box over a list of URoadBuildPreset assets, one
 * click to apply.
 *
 * WHY A WIDGET AND NOT MENU ENTRIES. FMenuBuilder already carries a search field -- every FMenuBuilder does,
 * it is on by default -- but it stays COLLAPSED until the menu holds
 * UEditorStyleSettings::MenuSearchFieldVisibilityThreshold countable entries, ten out of the box. A project
 * with a handful of presets therefore had no visible way to filter, and one with dozens would have had two
 * search boxes if a second were simply added beside it. The multibox search is switched OFF for this menu
 * (see MakePresetPickerMenu) and this widget owns the question instead, so the field is there at one preset
 * and at two hundred.
 *
 * The list is virtualised for the same reason: the entries are every preset asset in the project, and that
 * is a number the plugin does not control.
 */
class SMetaRoadPresetPicker : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SMetaRoadPresetPicker) {}
		/** Every available preset asset, in the order the picker should show them unfiltered. */
		SLATE_ARGUMENT(TArray<FAssetData>, Presets)
		SLATE_EVENT(FOnMetaRoadPresetPicked, OnPresetPicked)
		SLATE_EVENT(FIsMetaRoadPresetSelected, IsPresetSelected)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

private:
	TSharedRef<ITableRow> MakeRow(TSharedPtr<FAssetData> Item, const TSharedRef<STableViewBase>& OwnerTable);
	void OnFilterTextChanged(const FText& NewText);
	void OnFilterTextCommitted(const FText& NewText, ETextCommit::Type CommitType);
	void OnItemClicked(TSharedPtr<FAssetData> Item);

	/** Rebuilds Filtered from All against FilterText and refreshes the list. */
	void ApplyFilter();

	/** What to say when the list is empty — "none exist" and "none match" are different facts. */
	FText GetEmptyMessage() const;
	EVisibility GetEmptyMessageVisibility() const;

	TArray<TSharedPtr<FAssetData>> All;
	TArray<TSharedPtr<FAssetData>> Filtered;
	FText FilterText;

	TSharedPtr<SSearchBox> SearchBox;
	TSharedPtr<SListView<TSharedPtr<FAssetData>>> ListView;

	FOnMetaRoadPresetPicked OnPresetPicked;
	FIsMetaRoadPresetSelected IsPresetSelected;
};
