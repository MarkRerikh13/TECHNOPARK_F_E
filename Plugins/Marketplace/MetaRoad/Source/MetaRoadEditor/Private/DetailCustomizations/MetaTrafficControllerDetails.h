/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "IDetailCustomization.h"
#include "Containers/Ticker.h"
#include "UObject/WeakObjectPtr.h"
#include "Widgets/SWidget.h"

class UMetaTrafficController;
class FMetaTrafficControllerVisualizer;
class IPropertyUtilities;
template<typename ItemType> class SListView;

/**
 * Details customization for UMetaTrafficController: the phase-list mini editor
 * (add / duplicate / rename / duration / delete / select) plus the per-signal state panel
 * of the selected phase. Phase selection is mirrored into FMetaTrafficControllerVisualizer
 * (via GUnrealEd->FindComponentVisualizer), which colors signals/links by that phase's states.
 * A core ticker diffs the visualizer's selection revision so viewport-driven edits
 * (link/unlink/set-state from the context menu) refresh this panel.
 */
class FMetaTrafficControllerDetails : public IDetailCustomization
{
public:
	static TSharedRef<IDetailCustomization> MakeInstance();

	virtual ~FMetaTrafficControllerDetails() override;

	virtual void CustomizeDetails(IDetailLayoutBuilder& DetailBuilder) override;

private:
	struct FPhaseItem
	{
		int32 PhaseIndex = INDEX_NONE;
	};
	using FPhaseItemPtr = TSharedPtr<FPhaseItem>;

	UMetaTrafficController* GetController() const { return Controller.Get(); }
	TSharedPtr<FMetaTrafficControllerVisualizer> GetVisualizer() const;

	TSharedRef<SWidget> BuildPhaseListWidget();
	TSharedRef<SWidget> BuildSignalStatesWidget();

	void OnAddPhase();
	void OnDuplicatePhase();
	void OnDeletePhase(int32 PhaseIndex);
	void OnSelectPhase(int32 PhaseIndex);
	int32 GetActivePhaseIndex() const;

	void RequestRefresh();
	bool TickRefresh(float DeltaTime);

private:
	TWeakObjectPtr<UMetaTrafficController> Controller;
	TWeakPtr<IPropertyUtilities> PropertyUtilities;

	TArray<FPhaseItemPtr> PhaseItems;
	TSharedPtr<SListView<FPhaseItemPtr>> PhaseListView;

	// Refresh-diff state (see TickRefresh)
	FTSTicker::FDelegateHandle TickerHandle;
	int32 LastSignature = 0;
};
