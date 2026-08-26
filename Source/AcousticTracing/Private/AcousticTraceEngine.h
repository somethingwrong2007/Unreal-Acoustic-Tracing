#pragma once

#include "CoreMinimal.h"
#include "AcousticTraceTypes.h"

class AActor;

/**
 * CPU-based audio propagation tracer.
 *
 * The collision queries themselves are issued by the world subsystem through the
 * engine's async trace API (off the game thread); this class only does the math:
 * it resolves acoustic materials from hit primitives and parameterizes traced
 * rays into early-reflection taps plus an RT60 / reverb-gain estimate.
 *
 * The design intentionally mirrors the reference marketplace plugin's data flow
 * (listener-centric rays + next-event shadow checks + energy-time histogram regression)
 * but needs no hardware ray tracing.
 */
class FAcousticTraceEngine
{
public:
	// Returns the cached direction set (world-space fixed, only depends on the
	// ray count); callers that need storage copy it.
	static const TArray<FVector>& MakeUniformDirections(int32 InCount);

	// Sort by listener distance and truncate to MaxActiveSoundSources. The async
	// ray submission and the render pass must use exactly the same ordering.
	static void SortAndLimitSounds(const FVector& InListenerLocation,
		const TArray<FAcousticSoundProxy>& InSounds,
		const FAcousticTraceContext& InContext,
		TArray<FAcousticSoundProxy>& OutSounds);

	// Number of pass-through steps allowed for an acoustically transparent
	// surface: 0 = solid (reflects), 1 = explicitly flagged foliage with a
	// single pass, 2 = Two Sided Foliage shading model or explicitly flagged
	// foliage (two passes). Blend modes are ignored — opaque and translucent
	// materials (including glass) always reflect.
	static int32 GetFoliagePassDepth(const FHitResult& InHit, const FAcousticTraceContext& InContext);

	// Turn already-traced ray hits into per-sound render data.
	// InFirstHits / InSecondHits are indexed by ray; a hit is present when the
	// FHitResult has bBlockingHit set. InSecondHits may be empty when the
	// reflection depth is below 2. InOcclusionHits, when provided, must be aligned
	// with the sorted/limited sound list (one bool per sound; true = blocked).
	// InOutReverbAccumulators holds the cross-frame reverb energy fields, keyed
	// by AudioID; entries are created/pruned by the world subsystem.
	// InOutSmoothedEnclosureScale is the temporally eased enclosure estimate
	// (owned by the world subsystem); it is updated in place with InDeltaTime.
	static void BuildRenderData(
		const FVector& InListenerLocation,
		const TArray<FAcousticSoundProxy>& InSounds,
		const FAcousticTraceContext& InContext,
		const TArray<FVector>& InDirections,
		const TArray<FHitResult>& InFirstHits,
		const TArray<FHitResult>& InSecondHits,
		const TArray<FHitResult>& InThirdHits,
		const TArray<FHitResult>& InFourthHits,
		const TArray<bool>* InOcclusionHits,
		TMap<uint32, FAcousticReverbAccumulator>& InOutReverbAccumulators,
		float& InOutSmoothedEnclosureScale,
		float InDeltaTime,
		TArray<FAcousticRenderData>& OutRenderData);

private:
	static FAcousticMaterial ResolveMaterial(const FHitResult& InHit, const FAcousticTraceContext& InContext);
	static float DefaultDistanceAttenuate(float InDistanceMeters);
	// For masked + two-sided materials: probe through the surface along its
	// normal. A lone thin sheet (fence/grille) has open air behind it and is
	// acoustically transparent; a surface with thickness or another surface
	// behind it (an iron-sheet shed wall) keeps reflecting.
	static bool IsLoneThinSheet(const FHitResult& InHit, const FAcousticTraceContext& InContext);

	static void ParameterizeSound(const FAcousticSoundProxy& InSound,
		const FVector& InListenerLocation,
		const TArray<FVector>& InDirections,
		const FAcousticTraceContext& InContext,
		const TArray<FAcousticTracedPath>& InPaths,
		float InEnclosureScale,
		FAcousticReverbAccumulator& InOutAccumulator,
		FAcousticRenderData& OutData);

	static void EstimateReverb(const TArray<FAcousticTracedPath>& InPaths,
		const FAcousticTraceContext& InContext,
		float InEnclosureScale,
		const FVector& InListenerLocation,
		const FVector& InSoundLocation,
		FAcousticReverbAccumulator& InOutAccumulator,
		float& OutRT60,
		float& OutReverbGainDb);

	struct FReflectionCluster
	{
		int32 DirectionIdx = INDEX_NONE;
		FVector Direction = FVector::ZeroVector;
		float Energy = 0.f;
		float Distance = 0.f;
	};
};
