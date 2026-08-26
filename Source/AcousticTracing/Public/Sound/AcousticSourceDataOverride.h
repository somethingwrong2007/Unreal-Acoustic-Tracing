#pragma once

#include "CoreMinimal.h"
#include "Containers/Queue.h"
#include "IAudioExtensionPlugin.h"
#include "AcousticTraceTypes.h"
#include "Sound/SoundSubmixSend.h"

class FAudioDevice;
class FAcousticSpatializer;

class FAcousticSourceDataOverrideFactory : public IAudioSourceDataOverrideFactory
{
public:
	virtual FString GetDisplayName() override
	{
		return TEXT("Acoustic Tracing Source Data Override");
	}

	virtual bool SupportsPlatform(const FString& PlatformName) override
	{
		return PlatformName == TEXT("Windows");
	}

	virtual TAudioSourceDataOverridePtr CreateNewSourceDataOverridePlugin(FAudioDevice* OwningDevice) override;
};

/**
 * Bridges traced render data into the engine's wave instance pipeline:
 * - hands taps to the spatializer,
 * - drives short/mid/long reverb submix sends from the estimated RT60,
 * - mirrors the reference plugin's attenuation normalization so reflections
 *   follow the sound's own Unreal attenuation curve.
 */
class FAcousticSourceDataOverride : public IAudioSourceDataOverride
{
public:
	virtual void Initialize(const FAudioPluginInitializationParams InitializationParams) override;
	virtual void OnInitSource(const uint32 SourceId, const FName& AudioComponentUserId, USourceDataOverridePluginSourceSettingsBase* InSettings) override;
	virtual void OnReleaseSource(const uint32 SourceId) override;
	virtual void GetSourceDataOverrides(const uint32 SourceId, const FTransform& InListenerTransform, FWaveInstance* InOutWaveInstance) override;
	virtual void OnAllSourcesProcessed() override;

	// Game thread.
	void UpdateRenderData(const FAcousticRenderData& InRenderData);

private:
	struct FAcousticReverbSendState
	{
		float Short = 0.f;
		float Medium = 0.f;
		float Long = 0.f;
		// First update for this play order: snap the sends to the targets
		// instead of ramping from zero, so transient sounds (gunshots, impacts)
		// get their reverb tail immediately on the first shot instead of a
		// ~100ms fade-in that attenuates it.
		bool bInitialized = false;
	};

	void UpdateSendReverb(FWaveInstance* InOutWaveInstance, const FAcousticRenderData& InRenderData, uint32 InPlayOrder);
	void SetFallbackSends(FWaveInstance* InOutWaveInstance, const FTransform& InListenerTransform, uint32 InSourceId, uint32 InPlayOrder);
	bool TryCacheSpatializer();

	uint32 SampleRate = 0;
	uint32 BufferLength = 0;
	float BlockTimeSec = 0.f;

	float ReverbGainRatio = 1.f;
	float ReverbTimeMultiplier = 1.f;
	float ShortReverbRT60 = 3.f;
	float MidReverbRT60 = 7.f;
	float LongReverbRT60 = 15.f;

	FSoundSubmixSendInfo ShortSubmixSend;
	FSoundSubmixSendInfo MediumSubmixSend;
	FSoundSubmixSendInfo LongSubmixSend;

	FAcousticSpatializer* CachedSpatializer = nullptr;

	TQueue<FAcousticRenderData, EQueueMode::Spsc> RenderDataQueue;

	// Audio-thread state.
	TMap<uint32, FAcousticRenderData> RenderDataMap;
	TMap<uint32, FAcousticReverbSendState> ReverbSendStates;
	TMap<uint32, uint32> SourceIdToPlayOrderMap;
};
