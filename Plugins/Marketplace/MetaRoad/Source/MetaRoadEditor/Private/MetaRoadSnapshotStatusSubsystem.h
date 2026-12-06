/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "Subsystems/WorldSubsystem.h"
#include "MetaRoadSnapshotStatusSubsystem.generated.h"

class AMetaRoad;
struct FMetaRoadDirtyEvent;

/**
 * Publishes the level-wide "N road actors are out of date" notice into the editor's
 * UActionableMessageSubsystem (the viewport's top-right message strip), with a Rebuild button that
 * rebuilds exactly the actors it counted.
 *
 * The engine analogue is ULandscapeSubsystem::Tick + GetActionableMessage, and this is a world
 * subsystem of the SAME world for the same reason: the message lives in that world's
 * UActionableMessageSubsystem and dies with it, so a map change needs no explicit teardown.
 *
 * Editor world only, and it works INSIDE the Meta Road mode -- which it did not always: it used to go
 * silent there, and that read as the feature being broken, since the mode is exactly where someone working
 * with roads spends their time.
 *
 * What kept it silent was a real strobe: in the mode an edit raises bStale and the live preview commits it
 * back, so the count toggles once per rebuild. That is fixed at the SOURCE rather than by a timer -- a road
 * whose rebuild is queued or running is not counted (MetaRoad::GatherRoadsWithRebuildPending). A timer could
 * not have done it: a build here runs from milliseconds to a minute, and no window is both shorter than the
 * fast case and longer than the slow one. A 2 s debounce was tried and removed; do not bring it back.
 */
UCLASS()
class UMetaRoadSnapshotStatusSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	virtual TStatId GetStatId() const override;
	virtual bool IsTickableInEditor() const override { return true; }
	virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override
	{
		// Editor only. Unlike the landscape subsystem this has nothing to do during PIE — and the
		// editor world's own instance keeps ticking through PIE anyway, which Tick() guards separately.
		return WorldType == EWorldType::Editor;
	}

	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;
	virtual void Tick(float DeltaSeconds) override;

	/** Re-read the level on the next tick instead of waiting out the scan interval. Called on the paths that
	 *  make the count FALL -- a snapshot commit -- which no delegate the subsystem could subscribe to covers;
	 *  the rising direction already arrives on OnMetaRoadDirtyDelegate. */
	METAROADEDITOR_API void RequestScan() { bScanKicked = true; }

private:
	/** Set the message when Count changes, clear it when Count is 0 or INDEX_NONE. */
	void PushOrClear(int32 Count);

	void OnMetaRoadDirty(const FMetaRoadDirtyEvent& Event);

	FDelegateHandle DirtyDelegateHandle;

	/** Last count handed to the subsystem; INDEX_NONE = nothing pushed. */
	int32 LastPushedCount = INDEX_NONE;

	double LastScanSeconds = 0.0;
	bool bScanKicked = true;
};
