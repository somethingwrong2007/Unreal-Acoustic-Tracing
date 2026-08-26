#pragma once

#include "CoreMinimal.h"
#include "HAL/CriticalSection.h"
#include "Subsystems/WorldSubsystem.h"
#include "AcousticTraceTypes.h"
#include "AcousticTracingWorldSubsystem.generated.h"

class FAcousticSourceDataOverride;
struct FAcousticAsyncFrame;
struct FTraceDatum;
struct FTraceHandle;

/**
 * Game-thread driver of the CPU audio tracer.
 *
 * Collects active sounds, issues the collision queries through the engine's
 * async trace API (executed on worker threads), and pushes per-sound render
 * data into the audio plugins. Results land one frame after submission; the
 * spatializer already eases tap delays/gains so a frame of latency is inaudible.
 */
UCLASS()
class ACOUSTICTRACING_API UAcousticTracingWorldSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	UAcousticTracingWorldSubsystem();
	~UAcousticTracingWorldSubsystem();
	UAcousticTracingWorldSubsystem(FVTableHelper& Helper);

	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;
	virtual void Tick(float DeltaTime) override;
	virtual TStatId GetStatId() const override;

private:
	void UpdateActiveSounds();
	void RunTracePass(float InDeltaTime);
	bool SubmitAsyncFrame(const FVector& InListenerLocation,
		const TArray<FAcousticSoundProxy>& InSounds,
		const FAcousticTraceContext& InContext,
		const TArray<AActor*>& InIgnoredActors);
	void SubmitAsyncStage2(FAcousticAsyncFrame& InFrame);
	void SubmitFoliagePass(FAcousticAsyncFrame& InFrame);
	void SubmitThirdBounce(FAcousticAsyncFrame& InFrame);
	void SubmitFourthBounce(FAcousticAsyncFrame& InFrame);
	void HandleAsyncTraceResult(const FTraceHandle& InHandle, FTraceDatum& InData);
	void ProcessAsyncFrame(FAcousticAsyncFrame& InFrame, float InDeltaTime);
	void ClearRenderData();
	void DrawDebugVisualization();
	void DrawBounceChains(FAcousticAsyncFrame& InFrame);
	bool GetListenerPosition(FVector& OutLocation, FVector& OutFront, FVector& OutRight) const;
	FAcousticSourceDataOverride* GetSourceDataOverride();

	// Per-sound motion state: position and smoothed velocity between consecutive
	// traces. FActiveSound exposes no velocity, so it is derived from position
	// deltas; the smoothed value drives adaptive trace rate and prediction.
	struct FAcousticSoundMotionState
	{
		FVector Location = FVector::ZeroVector;
		double Time = -1.0;
		FVector Velocity = FVector::ZeroVector;
	};

	mutable FCriticalSection ProxyMutex;
	TArray<FAcousticSoundProxy> ActiveSoundProxies;
	TArray<FAcousticRenderData> LatestRenderData;

	// Cross-frame reverb energy fields, keyed by AudioID. Entries are created by
	// the render pass and pruned here whenever their sound leaves the mix.
	TMap<uint32, FAcousticReverbAccumulator> ReverbAccumulators;

	// Temporally eased enclosure estimate shared by all sounds this frame. The
	// raw per-frame value jumps between states; this eases it so taps and reverb
	// follow a curve instead of a hard cut when crossing indoor/outdoor.
	float SmoothedEnclosureScale = 1.f;

	TUniquePtr<FAcousticAsyncFrame> PendingAsyncFrame;
	bool bWasTracingEnabled = true;

	FAcousticSourceDataOverride* CachedSourceDataOverride = nullptr;
	double LastTraceTime = -1.0;
	FVector LastTraceListenerLocation = FVector::ZeroVector;
	TMap<uint32, FAcousticSoundMotionState> SoundMotionStates;
	// EMA of the measured motion speed, so the adaptive 10-25 Hz decision does
	// not flap when instantaneous motion crosses the threshold.
	float SmoothedMotionSpeed = 0.f;
	double LastActiveSoundUpdateTime = -1.0;
	double LastDebugLogTime = -1.0;
	double LastTapLogTime = -1.0;
};
