/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

/**
 * The road build's cancellation check, in the two shapes it actually needs.
 *
 * It used to be copy-pasted per translation unit: seven identical defines across the layer ops plus one more
 * in the stages, spelled CHECK_CANCLE in five of them -- and simply absent from FCurbsOp and the snapshot op, which
 * is how those two ended up unable to be cancelled at all while still taking a FProgressCancel*.
 *
 * These stay MACROS rather than becoming a helper function or an RAII guard, for one reason: the construct
 * has to RETURN from the enclosing function, with a value that differs between the two contexts. Nothing
 * that is not a macro can do that.
 *
 * Deliberately include-free -- a macro needs nothing at definition time. Both are written with fully
 * qualified type names so they work whether or not the using-directive for UE::Geometry is in scope.
 */

/** For a layer operator's CalculateResult(FProgressCancel* Progress): returns void, uses the op's own
 *  ResultInfo member. */
#define ROADOP_BAIL_IF_CANCELLED() \
	if (Progress && Progress->Cancelled()) \
	{ \
		ResultInfo.Result = UE::Geometry::EGeometryResultType::Cancelled; \
		return; \
	}

/** For a build stage taking (FRoadTriangulationData& Data, ..., FProgressCancel* Progress): returns false,
 *  which the stage sequence in FRoadTriangulationOp::CalculateResult reads as "stop here" -- Data.ResultInfo
 *  already carries whether that was a cancel or a failure, so there is nothing else to plumb. */
#define ROADBUILD_BAIL_IF_CANCELLED() \
	if (Progress && Progress->Cancelled()) \
	{ \
		Data.ResultInfo.Result = UE::Geometry::EGeometryResultType::Cancelled; \
		return false; \
	}
