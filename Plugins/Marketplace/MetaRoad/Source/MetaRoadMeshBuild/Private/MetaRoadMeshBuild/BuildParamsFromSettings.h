/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"

class IRoadMeshBuildHost;
class AMetaRoad;

namespace MetaRoad
{
struct FRoadLayerParams;

/**
 * Fill the build-params bundle from the actor's authoring property sets (UMetaRoadBuildSettings), resolved
 * through the host so redirected holders (the Preset sub-mode's working copies) are honoured.
 *
 * The EDITOR side of the params cut: the one place property sets are translated into build values — every
 * unit conversion the old factory closures did (squared tolerances, m^2 -> cm^2, renamed fields) lives here.
 * Falls back to each set's CDO when the actor has no settings holder, which is what the closures did too.
 * Game thread only (may create missing property sets on the holder).
 */
void FillParamsFromBuildSettings(const IRoadMeshBuildHost& Host, AMetaRoad* Actor, FRoadLayerParams& Out);

} // namespace MetaRoad
