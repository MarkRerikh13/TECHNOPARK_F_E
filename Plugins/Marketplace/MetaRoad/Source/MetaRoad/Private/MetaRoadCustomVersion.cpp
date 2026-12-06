/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "MetaRoadCustomVersion.h"
#include "Serialization/CustomVersion.h"

const FGuid FMetaRoadCustomVersion::GUID(0x7B3A2C41, 0x5E094D18, 0xA6F2C0B7, 0x1D8E4A93);

// Registers the version with the engine so packages saved from now on record it.
FCustomVersionRegistration GRegisterMetaRoadCustomVersion(
	FMetaRoadCustomVersion::GUID, FMetaRoadCustomVersion::LatestVersion, TEXT("MetaRoadVer"));
