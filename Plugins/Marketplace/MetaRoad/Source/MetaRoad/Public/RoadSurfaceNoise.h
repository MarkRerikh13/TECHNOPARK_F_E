/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "RoadSurfaceNoise.generated.h"

/**
 * FRoadSurfaceNoiseField
 *
 * THE shape of the world's surface noise -- a fractal (fBm) Perlin field defined over WORLD XY, used to
 * roughen the road surface in Z so an old or unpaved road reads as worn rather than machined flat.
 *
 * IT IS ONE FIELD FOR THE WHOLE WORLD, and that is the entire point rather than a simplification. Two
 * AMetaRoad actors are two independent arrangements and two base meshes; their vertices at a joint are
 * DIFFERENT vertices that merely happen to share a world position. A noise field sampled in any local frame
 * would therefore hand the two sides different displacements and crack the joint open. Sampled from world XY
 * the two sides feed identical doubles into an identical pure function and get identical answers, bit for
 * bit -- continuity by construction, with nothing to synchronise and no tolerance to tune.
 *
 * So the field's home is PROJECT SETTINGS (UMetaRoadSettings::SurfaceNoise), and a road carries only an
 * AMPLITUDE. A per-actor override exists (UTriangulateRoadToolProperties::bOverrideSurfaceNoiseField) for
 * the road that genuinely needs a different character -- but it is the one way to break the guarantee above,
 * and it breaks it silently: the crack appears only where that road meets a neighbour, looks like a mesh
 * defect, and is invisible on the road that carries the override. The build therefore WARNS when two
 * CONNECTED roads resolve different fields. A different amplitude is not warned about: that is an ordinary
 * authoring choice (asphalt meeting a dirt track), and the step it leaves is the one the author asked for.
 *
 * A plain value type on purpose: it is snapshotted into FRoadTriangulationParams on the game thread and read
 * from a worker, exactly like FRoadEdgeProfileParams beside it.
 */
USTRUCT(BlueprintType)
struct METAROAD_API FRoadSurfaceNoiseField
{
	GENERATED_BODY()

	/** Changes the pattern without changing its statistics. Two projects with the same seed get the same
	 *  bumps in the same places; changing it re-rolls every road in the world. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = SurfaceNoise)
	int32 Seed = 0;

	/** Wavelength of the LARGEST (first) octave [cm] -- roughly the distance between one hump and the next.
	 *  600 reads as the long slow undulation of a settled dirt road; 150 as washboard. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = SurfaceNoise, meta = (ClampMin = 10, UIMax = 3000))
	double Scale = 600.0;

	/** How many octaves are summed. Each one is Lacunarity times finer and Persistence times weaker, so 1 is a
	 *  smooth swell and 4+ adds grain that only a dense mesh can show. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = SurfaceNoise, meta = (ClampMin = 1, ClampMax = 8))
	int32 Octaves = 3;

	/** How much finer each octave is than the one before. 2 = each octave halves the wavelength. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = SurfaceNoise, meta = (ClampMin = 1.01, UIMax = 4))
	double Lacunarity = 2.0;

	/** How much weaker each octave is than the one before. 0.5 = each octave contributes half as much. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = SurfaceNoise, meta = (ClampMin = 0, ClampMax = 1))
	double Persistence = 0.5;

	/**
	 * The field at a WORLD XY, in [-1, 1] -- a pure function of (this, WorldXY) and nothing else.
	 *
	 * THE single implementation: the build, the tests and anything that ever previews this must call it, or
	 * two spellings of one field would disagree exactly at the joints this exists to keep closed.
	 *
	 * Deterministic across processes and machines: FMath::PerlinNoise2D is a fixed permutation table with no
	 * global state, the octave offsets come from the seed through FRandomStream, and every input is derived
	 * from the world position by arithmetic. Note PerlinNoise2D narrows its argument to float internally, so
	 * the field's spatial resolution degrades in the far field -- at 10 km out and a 150 cm octave the
	 * sampling position is quantised to about 0.2 cm, which is far below anything the mesh can express.
	 */
	double Eval(const FVector2D& WorldXY) const;

	/** Wavelength of the FINEST octave [cm]. The mesh must be at least a few times finer than this to show
	 *  the field at all -- the build warns when it is not. */
	double FinestWavelength() const;

	bool operator==(const FRoadSurfaceNoiseField& Other) const
	{
		return Seed == Other.Seed && Scale == Other.Scale && Octaves == Other.Octaves
			&& Lacunarity == Other.Lacunarity && Persistence == Other.Persistence;
	}
	bool operator!=(const FRoadSurfaceNoiseField& Other) const { return !(*this == Other); }
};
