/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "RoadFeature.h"
#include "Assets/RoadMarkProfile.h"  // URoadMarkProfile::LaneMarkProfiles for FRoadMarkData::GetProfile()

// FRoadMarkData profile resolution, mirrored 1:1 from FRoadLaneMark::GetProfile() (Attributes/RoadLaneAttributeMark.cpp):
// load the preset asset synchronously on the game thread, only .Get() off-thread (the build worker must not
// LoadSynchronous; the asset is made resident beforehand by the op's PreloadProfiles). Falls back to a static empty
// profile when nothing resolves.

const TInstancedStruct<FRoadLaneMarkProfile>& FRoadMarkData::GetProfile() const
{
	static TInstancedStruct<FRoadLaneMarkProfile> Dummy;
	if (ProfileSource != ERoadLaneMarkProfile::UsePreset)
	{
		return CustomProfile;
	}
	const URoadMarkProfile* ResolvedProfile = IsInGameThread() ? Profile.LoadSynchronous() : Profile.Get();
	return ResolvedProfile ? ResolvedProfile->LaneMarkProfiles : Dummy;
}

TInstancedStruct<FRoadLaneMarkProfile>& FRoadMarkData::GetProfile()
{
	static TInstancedStruct<FRoadLaneMarkProfile> Dummy;
	if (ProfileSource != ERoadLaneMarkProfile::UsePreset)
	{
		return CustomProfile;
	}
	URoadMarkProfile* ResolvedProfile = IsInGameThread() ? Profile.LoadSynchronous() : Profile.Get();
	return ResolvedProfile ? ResolvedProfile->LaneMarkProfiles : Dummy;
}
