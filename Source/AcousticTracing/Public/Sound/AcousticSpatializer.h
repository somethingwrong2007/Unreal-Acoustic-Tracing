#pragma once

#include "CoreMinimal.h"
#include "Containers/Queue.h"
#include "HAL/CriticalSection.h"
#include "IAudioExtensionPlugin.h"
#include "AcousticTraceTypes.h"

class FAudioDevice;
class FAcousticTapDelayProcessor;

class FAcousticSpatializerFactory : public IAudioSpatializationFactory
{
public:
	virtual FString GetDisplayName() override
	{
		return TEXT("Acoustic Tracing Spatializer");
	}

	virtual bool SupportsPlatform(const FString& PlatformName) override
	{
		return PlatformName == TEXT("Windows");
	}

	virtual int32 GetMaxSupportedChannels() override
	{
		return 2;
	}

	virtual TAudioSpatializationPtr CreateNewSpatializationPlugin(FAudioDevice* OwningDevice) override;
};

/**
 * Per-source tap-delay spatializer.
 *
 * Each source runs its own delay line. The direct sound plus up to N reflection taps
 * are read out with per-ear ITD/ILD delays computed from world-anchored virtual source
 * positions, so reflections move smoothly and physically with the drone instead of
 * lagging behind it. Update cadence is fast (~20ms) and interpolation is short (~30ms),
 * which removes the "sound chasing the drone" artifact of the reference implementation.
 */
class FAcousticSpatializer : public IAudioSpatialization
{
public:
	virtual void Initialize(const FAudioPluginInitializationParams InitializationParams) override;
	virtual bool IsSpatializationEffectInitialized() const override;
	virtual void OnInitSource(const uint32 SourceId, const FName& AudioComponentUserId, USpatializationPluginSourceSettingsBase* InSettings) override;
	virtual void OnReleaseSource(const uint32 SourceId) override;
	virtual void ProcessAudio(const FAudioPluginSourceInputData& InputData, FAudioPluginSourceOutputData& OutputData) override;

	// Called from the audio thread by FAcousticSourceDataOverride.
	void SetRenderData(uint32 InSourceId, const FAcousticRenderData& InRenderData);

	// Verifies that a plugin pointer obtained from the engine is one of our instances.
	static bool IsRegistered(FAcousticSpatializer* InSpatializer);

private:
	uint32 SampleRate = 0;
	uint32 BufferLength = 0;
	uint32 MaxNumSources = 0;
	float HeadWidth = 30.f;
	float SoundSpeed = 34300.f;
	float DirectSoundGainRatio = 1.f;
	float EarlyReflectionGainRatio = 1.f;
	float TapInterpolationTime = 0.03f;
	bool bIsInitialized = false;

	mutable FCriticalSection StateMutex;
	TQueue<TPair<uint32, FAcousticRenderData>, EQueueMode::Spsc> RenderDataQueue;
	TQueue<uint32, EQueueMode::Spsc> InitSourceQueue;
	TQueue<uint32, EQueueMode::Spsc> ReleaseSourceQueue;
	TMap<uint32, TSharedPtr<FAcousticTapDelayProcessor>> Processors;

	void DrainQueues();
};
