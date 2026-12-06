/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"

namespace MetaRoad
{

/**
 * The two keys of the decal layer, as types rather than packed integers.
 *
 * A claim is one (triangle, decal) pair; a lane vertex is one (decal, vertex) corner of the colour field. A
 * struct per pair makes writing one where the other belongs a compile error rather than a silent lookup
 * miss. [D16]
 */
struct FDecalClaimKey
{
	int32 TID = INDEX_NONE;
	int32 Slot = INDEX_NONE; // the decal: its index in the layer's polygon list

	FDecalClaimKey() = default;
	FDecalClaimKey(int32 InTID, int32 InSlot) : TID(InTID), Slot(InSlot) {}

	friend bool operator==(const FDecalClaimKey& A, const FDecalClaimKey& B) { return A.TID == B.TID && A.Slot == B.Slot; }
	friend bool operator!=(const FDecalClaimKey& A, const FDecalClaimKey& B) { return !(A == B); }
	friend uint32 GetTypeHash(const FDecalClaimKey& Key) { return HashCombineFast(::GetTypeHash(Key.TID), ::GetTypeHash(Key.Slot)); }
};

struct FDecalLaneVertexKey
{
	int32 Slot = INDEX_NONE; // the decal
	int32 VID = INDEX_NONE;  // a vertex of the base mesh

	FDecalLaneVertexKey() = default;
	FDecalLaneVertexKey(int32 InSlot, int32 InVID) : Slot(InSlot), VID(InVID) {}

	friend bool operator==(const FDecalLaneVertexKey& A, const FDecalLaneVertexKey& B) { return A.Slot == B.Slot && A.VID == B.VID; }
	friend bool operator!=(const FDecalLaneVertexKey& A, const FDecalLaneVertexKey& B) { return !(A == B); }
	friend uint32 GetTypeHash(const FDecalLaneVertexKey& Key) { return HashCombineFast(::GetTypeHash(Key.Slot), ::GetTypeHash(Key.VID)); }
};

} // namespace MetaRoad
