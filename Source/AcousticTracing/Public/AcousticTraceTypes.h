#pragma once

#include "CoreMinimal.h"
#include "Engine/EngineTypes.h"
#include "Sound/SoundAttenuation.h"

class UWorld;

// Active sound as seen by the CPU tracer.
struct FAcousticSoundProxy
{
	FVector Location = FVector::ZeroVector;
	uint32 AudioID = 0;
	TSharedPtr<const FSoundAttenuationSettings, ESPMode::ThreadSafe> AttenuationSettings;

	FAcousticSoundProxy()
	{
	}
};

// A traced propagation path (direct or reflected) for one sound.
struct FAcousticTracedPath
{
	uint32 AudioID = 0;
	int32 DirectionIdx = -1;
	FVector Direction = FVector::ZeroVector;
	float Distance = 0.f;
	float FirstHitDistance = 0.f;
	float ReflectionFactor = 1.f;
	float Energy = 1.f;
	int32 ReflectionCount = 0;
	FVector VirtualSourceLocation = FVector::ZeroVector;
};

// A tap that will be rendered through the per-source delay line.
struct FAcousticSynthTap
{
	uint32 AudioID = 0;
	FVector VirtualSourceLocation = FVector::ZeroVector;
	float Volume = 0.f;
	float Distance = 0.f;
	int32 DirectionIdx = -1;
	int32 ReflectionCount = 0;
	bool bIsDirect = false;
};

// Final per-sound data handed to the audio plugins.
struct FAcousticRenderData
{
	uint32 AudioID = 0;
	FVector SoundLocation = FVector::ZeroVector;
	FVector ListenerLocation = FVector::ZeroVector;
	FVector ListenerForward = FVector::ZeroVector;
	TArray<FAcousticSynthTap> Taps;
	float DirectDistance = 0.f;
	float RT60 = 0.f;
	float ReverbGain = -60.f;
	float EnclosureScale = 1.f;
	// Enclosure metrics, exposed for the [Taps] debug log.
	float EnclosureFraction = 0.f;
	float CeilingEvidence = 0.f;
	float CoverageScore = 0.f;
	float EnclosureConfidence = 0.f;
};

// Cross-frame accumulator for the reverb energy histogram (Steam Audio style).
// A sliding average of the per-frame energy field stabilizes the RT60 / gain
// estimates against stochastic ray noise, and restarts whenever the listener
// or the sound moves enough that the old field no longer applies.
struct FAcousticReverbAccumulator
{
	TArray<float> Histogram;
	int32 NumFrames = 0;
	FVector LastListenerLocation = FVector::ZeroVector;
	FVector LastSoundLocation = FVector::ZeroVector;
	bool bValid = false;

	void Reset(int32 InNumBins)
	{
		Histogram.Reset();
		Histogram.SetNumZeroed(FMath::Max(InNumBins, 0));
		NumFrames = 0;
		bValid = false;
	}

	void Restart(const TArray<float>& InHistogram, const FVector& InListenerLocation, const FVector& InSoundLocation)
	{
		Histogram = InHistogram;
		NumFrames = 1;
		LastListenerLocation = InListenerLocation;
		LastSoundLocation = InSoundLocation;
		bValid = true;
	}

	// Steam Audio's running average: accum = (current + N*accum) / (N + 1),
	// with the window capped so slowly drifting rooms stay responsive.
	void Accumulate(const TArray<float>& InHistogram, const FVector& InListenerLocation, const FVector& InSoundLocation)
	{
		constexpr int32 MaxFrames = 8;
		if (InHistogram.Num() != Histogram.Num())
		{
			Restart(InHistogram, InListenerLocation, InSoundLocation);
			return;
		}

		const int32 N = FMath::Min(NumFrames, MaxFrames);
		const float InvTotal = 1.f / static_cast<float>(N + 1);
		for (int32 i = 0; i < Histogram.Num(); ++i)
		{
			Histogram[i] = (InHistogram[i] + static_cast<float>(N) * Histogram[i]) * InvTotal;
		}
		NumFrames = FMath::Min(NumFrames + 1, MaxFrames);
		LastListenerLocation = InListenerLocation;
		LastSoundLocation = InSoundLocation;
		bValid = true;
	}

	bool ShouldRestart(const FVector& InListenerLocation, const FVector& InSoundLocation, float InMoveThreshold) const
	{
		return !bValid
			|| FVector::DistSquared(LastListenerLocation, InListenerLocation) > FMath::Square(InMoveThreshold)
			|| FVector::DistSquared(LastSoundLocation, InSoundLocation) > FMath::Square(InMoveThreshold);
	}
};

// Acoustic material of a surface, resolved from custom primitive data or fallbacks.
struct FAcousticMaterial
{
	float ReflectionFactor = 0.9f;
	float ScatteringFactor = 0.2f;
	float AbsorptionCoefficient = 0.15f; // per bounce (0..1), Steam-Audio style surface absorption
};

// All tunables for one trace pass.
struct FAcousticTraceContext
{
	float SoundSpeed = 34300.f;
	float MaxTraceTime = 0.15f;
	int32 RayCount = 48;
	int32 MaxReflectionDepth = 1;
	int32 EarlyReflectionMaxCount = 10;
	int32 MaxActiveSoundSources = 8;
	ECollisionChannel TraceChannel = ECC_Visibility;
	bool bTraceComplex = true;
	bool bTraceOcclusion = false;
	bool bAutoDetectMaskedTransparency = true;
	class UWorld* World = nullptr;
	// Previous frame's eased enclosure estimate. Used by the masked-material
	// transparency rule: in a closed space masked surfaces are room walls
	// (iron shed) and always reflect; only in open space do we probe whether a
	// masked surface is a lone thin sheet (fence).
	float PreviousEnclosureScale = 1.f;
	float FallbackReflectionFactor = 0.9f;
	float FallbackScatteringFactor = 0.2f;
	float FallbackAbsorptionCoefficient = 0.15f;
	float MinReflectionDistance = 30.f;
	float MinReflectionVolume = 0.01f;
	float ReflectionVolumeCap = 1.0f;
	int32 CustomPrimitiveDataStartFloatIndex = 0;

	float GetMaxTraceDistance() const
	{
		return SoundSpeed * FMath::Max(MaxTraceTime, 0.05f);
	}
};
