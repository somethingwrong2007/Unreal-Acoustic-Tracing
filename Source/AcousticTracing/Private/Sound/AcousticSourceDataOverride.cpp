#include "Sound/AcousticSourceDataOverride.h"

#include "ActiveSound.h"
#include "AudioDevice.h"
#include "Engine/Engine.h"
#include "AcousticTracing.h"
#include "AcousticTracingLog.h"
#include "AcousticTracingSettings.h"
#include "Sound/AcousticSpatializer.h"
#include "Sound/SoundSubmix.h"
#include "SubmixEffects/AudioMixerSubmixEffectReverb.h"

TAudioSourceDataOverridePtr FAcousticSourceDataOverrideFactory::CreateNewSourceDataOverridePlugin(FAudioDevice* OwningDevice)
{
	return MakeShared<FAcousticSourceDataOverride, ESPMode::ThreadSafe>();
}

namespace
{
	float DecibelToRatio(float InDecibels)
	{
		return FMath::Pow(10.f, FMath::Clamp(InDecibels, -60.f, 10.f) / 20.f);
	}
}

void FAcousticSourceDataOverride::Initialize(const FAudioPluginInitializationParams InitializationParams)
{
	SampleRate = InitializationParams.SampleRate;
	BufferLength = InitializationParams.BufferLength;
	BlockTimeSec = BufferLength / static_cast<float>(FMath::Max(SampleRate, 1u));

	if (const UAcousticTracingSettings* Settings = GetDefault<UAcousticTracingSettings>())
	{
		ReverbGainRatio = DecibelToRatio(Settings->ReverbGain);
		ReverbTimeMultiplier = Settings->ReverbTimeMultiplier;
	}

	USoundSubmix* ShortReverbSubmix = Cast<USoundSubmix>(GetDefault<UAcousticTracingSettings>()->ShortReverbSubmixPath.TryLoad());
	USoundSubmix* MediumReverbSubmix = Cast<USoundSubmix>(GetDefault<UAcousticTracingSettings>()->MediumReverbSubmixPath.TryLoad());
	USoundSubmix* LongReverbSubmix = Cast<USoundSubmix>(GetDefault<UAcousticTracingSettings>()->LongReverbSubmixPath.TryLoad());

	if (IsValid(ShortReverbSubmix) && ShortReverbSubmix->SubmixEffectChain.Num() > 0)
	{
		if (const USubmixEffectReverbPreset* Reverb = Cast<USubmixEffectReverbPreset>(ShortReverbSubmix->SubmixEffectChain[0]))
		{
			ShortReverbRT60 = Reverb->Settings.DecayTime;
		}
	}
	if (IsValid(MediumReverbSubmix) && MediumReverbSubmix->SubmixEffectChain.Num() > 0)
	{
		if (const USubmixEffectReverbPreset* Reverb = Cast<USubmixEffectReverbPreset>(MediumReverbSubmix->SubmixEffectChain[0]))
		{
			MidReverbRT60 = Reverb->Settings.DecayTime;
		}
	}
	if (IsValid(LongReverbSubmix) && LongReverbSubmix->SubmixEffectChain.Num() > 0)
	{
		if (const USubmixEffectReverbPreset* Reverb = Cast<USubmixEffectReverbPreset>(LongReverbSubmix->SubmixEffectChain[0]))
		{
			LongReverbRT60 = Reverb->Settings.DecayTime;
		}
	}

	ShortSubmixSend.SoundSubmix = ShortReverbSubmix;
	MediumSubmixSend.SoundSubmix = MediumReverbSubmix;
	LongSubmixSend.SoundSubmix = LongReverbSubmix;
	ShortSubmixSend.SendLevelControlMethod = ESendLevelControlMethod::Manual;
	MediumSubmixSend.SendLevelControlMethod = ESendLevelControlMethod::Manual;
	LongSubmixSend.SendLevelControlMethod = ESendLevelControlMethod::Manual;
	ShortSubmixSend.SendStage = ESubmixSendStage::PostDistanceAttenuation;
	MediumSubmixSend.SendStage = ESubmixSendStage::PostDistanceAttenuation;
	LongSubmixSend.SendStage = ESubmixSendStage::PostDistanceAttenuation;

	UE_LOG(LogAcousticTracing, Warning,
		TEXT("Reverb submixes: short=%s (%s, RT60 band %.1fs) mid=%s (%s, %.1fs) long=%s (%s, %.1fs)"),
		*GetDefault<UAcousticTracingSettings>()->ShortReverbSubmixPath.ToString(),
		IsValid(ShortReverbSubmix) ? *ShortReverbSubmix->GetName() : TEXT("NOT LOADED"),
		ShortReverbRT60,
		*GetDefault<UAcousticTracingSettings>()->MediumReverbSubmixPath.ToString(),
		IsValid(MediumReverbSubmix) ? *MediumReverbSubmix->GetName() : TEXT("NOT LOADED"),
		MidReverbRT60,
		*GetDefault<UAcousticTracingSettings>()->LongReverbSubmixPath.ToString(),
		IsValid(LongReverbSubmix) ? *LongReverbSubmix->GetName() : TEXT("NOT LOADED"),
		LongReverbRT60);
}

void FAcousticSourceDataOverride::OnInitSource(const uint32 SourceId, const FName& AudioComponentUserId, USourceDataOverridePluginSourceSettingsBase* InSettings)
{
}

void FAcousticSourceDataOverride::OnReleaseSource(const uint32 SourceId)
{
	if (const uint32* FoundPlayOrder = SourceIdToPlayOrderMap.Find(SourceId))
	{
		RenderDataMap.Remove(*FoundPlayOrder);
		ReverbSendStates.Remove(*FoundPlayOrder);
		SourceIdToPlayOrderMap.Remove(SourceId);
	}
}

void FAcousticSourceDataOverride::UpdateRenderData(const FAcousticRenderData& InRenderData)
{
	RenderDataQueue.Enqueue(InRenderData);
}

bool FAcousticSourceDataOverride::TryCacheSpatializer()
{
	if (CachedSpatializer != nullptr)
	{
		return true;
	}

	if (const FAudioDeviceHandle AudioDeviceHandle = GEngine->GetActiveAudioDevice())
	{
		if (FAudioDevice* AudioDevice = AudioDeviceHandle.GetAudioDevice())
		{
			if (IAudioSpatialization* SpatializationPlugin = AudioDevice->GetSpatializationPluginInterface().Get())
			{
				FAcousticSpatializer* Candidate = static_cast<FAcousticSpatializer*>(SpatializationPlugin);
				if (FAcousticSpatializer::IsRegistered(Candidate))
				{
					CachedSpatializer = Candidate;
				}
			}
		}
	}

	return CachedSpatializer != nullptr;
}

void FAcousticSourceDataOverride::GetSourceDataOverrides(const uint32 SourceId, const FTransform& InListenerTransform, FWaveInstance* InOutWaveInstance)
{
	if (!InOutWaveInstance || !InOutWaveInstance->ActiveSound)
	{
		return;
	}

	const uint32 PlayOrder = InOutWaveInstance->ActiveSound->GetPlayOrder();
	SourceIdToPlayOrderMap.Add(SourceId, PlayOrder);

	// Drain game-thread updates.
	FAcousticRenderData Temp;
	while (RenderDataQueue.Dequeue(Temp))
	{
		RenderDataMap.Add(Temp.AudioID, MoveTemp(Temp));
	}

	if (const FAcousticRenderData* Found = RenderDataMap.Find(PlayOrder))
	{
		if (TryCacheSpatializer())
		{
			CachedSpatializer->SetRenderData(SourceId, *Found);
		}
		UpdateSendReverb(InOutWaveInstance, *Found, PlayOrder);
	}
	else
	{
		// No traced data yet (or the sound exceeded the source budget): direct-only fallback.
		SetFallbackSends(InOutWaveInstance, InListenerTransform, SourceId, PlayOrder);
	}
}

void FAcousticSourceDataOverride::UpdateSendReverb(FWaveInstance* InOutWaveInstance, const FAcousticRenderData& InRenderData, uint32 InPlayOrder)
{
	if (!ShortSubmixSend.SoundSubmix && !MediumSubmixSend.SoundSubmix && !LongSubmixSend.SoundSubmix)
	{
		return; // No reverb submixes configured.
	}

	FAcousticReverbSendState& State = ReverbSendStates.FindOrAdd(InPlayOrder);

	const float RT60 = FMath::Max(InRenderData.RT60 * ReverbTimeMultiplier, 0.f);
	const float ReverbLevel = FMath::Clamp(DecibelToRatio(InRenderData.ReverbGain) * ReverbGainRatio, 0.f, 1.f);

	float TargetShort = 0.f;
	float TargetMedium = 0.f;
	float TargetLong = 0.f;

	if (RT60 <= 0.01f || ReverbLevel <= 1e-4f)
	{
		// Nothing to send.
	}
	else if (RT60 <= ShortReverbRT60)
	{
		// Scale by how short the tail is (like the reference), but keep a floor so
		// small rooms/corridors still get an audible reverb presence instead of
		// nearly zero send when RT60 is much shorter than the preset decay. The
		// floor is raised for enclosed spaces: short RT60 + full send reads as a
		// tight, present room tail instead of a barely-there shimmer.
		const float ShortRatio = FMath::Max(RT60 / ShortReverbRT60, 0.82f);
		TargetShort = ReverbLevel * ShortRatio;
	}
	else if (RT60 < MidReverbRT60)
	{
		const float Alpha = (RT60 - ShortReverbRT60) / FMath::Max(MidReverbRT60 - ShortReverbRT60, 1e-3f);
		TargetShort = ReverbLevel * (1.f - Alpha);
		TargetMedium = ReverbLevel * Alpha;
	}
	else if (RT60 < LongReverbRT60)
	{
		const float Alpha = (RT60 - MidReverbRT60) / FMath::Max(LongReverbRT60 - MidReverbRT60, 1e-3f);
		TargetMedium = ReverbLevel * (1.f - Alpha);
		TargetLong = ReverbLevel * Alpha;
	}
	else
	{
		TargetLong = ReverbLevel;
	}

	// Smooth send levels to avoid clicks, but speed up large changes (leaving or
	// entering a room) so the reverb follows the room estimate instead of
	// lingering behind it. Small drifts keep the gentle 10/s rate.
	auto SmoothSend = [](float InCurrent, float InTarget, float InBlockTimeSec)
	{
		const float Delta = FMath::Abs(InTarget - InCurrent);
		const float Rate = FMath::Lerp(10.f, 40.f, FMath::Clamp(Delta * 4.f, 0.f, 1.f));
		return FMath::FInterpTo(InCurrent, InTarget, InBlockTimeSec, Rate);
	};
	if (!State.bInitialized)
	{
		// First frame of this play order: apply the target directly. The reverb
		// submix is still empty at this point, so there is nothing to click, and
		// transient sounds (the first gunshot in a room) keep their full tail.
		State.bInitialized = true;
		State.Short = TargetShort;
		State.Medium = TargetMedium;
		State.Long = TargetLong;
	}
	else
	{
		State.Short = SmoothSend(State.Short, TargetShort, BlockTimeSec);
		State.Medium = SmoothSend(State.Medium, TargetMedium, BlockTimeSec);
		State.Long = SmoothSend(State.Long, TargetLong, BlockTimeSec);
	}

	if (AcousticTracing::IsTapLoggingEnabled())
	{
		UE_LOG(LogAcousticTracing, Warning, TEXT("[Reverb] Sound %u RT60=%.2fs ReverbGain=%.1fdB sends S=%.2f M=%.2f L=%.2f"),
			InPlayOrder, RT60, InRenderData.ReverbGain, State.Short, State.Medium, State.Long);
	}

	ShortSubmixSend.SendLevel = State.Short;
	MediumSubmixSend.SendLevel = State.Medium;
	LongSubmixSend.SendLevel = State.Long;

	// Replace any sends we previously added to avoid duplicates accumulating.
	InOutWaveInstance->SoundSubmixSends.RemoveAll([this](const FSoundSubmixSendInfo& Send)
	{
		return (ShortSubmixSend.SoundSubmix && Send.SoundSubmix == ShortSubmixSend.SoundSubmix)
			|| (MediumSubmixSend.SoundSubmix && Send.SoundSubmix == MediumSubmixSend.SoundSubmix)
			|| (LongSubmixSend.SoundSubmix && Send.SoundSubmix == LongSubmixSend.SoundSubmix);
	});
	if (ShortSubmixSend.SoundSubmix)
	{
		InOutWaveInstance->SoundSubmixSends.Add(ShortSubmixSend);
	}
	if (MediumSubmixSend.SoundSubmix)
	{
		InOutWaveInstance->SoundSubmixSends.Add(MediumSubmixSend);
	}
	if (LongSubmixSend.SoundSubmix)
	{
		InOutWaveInstance->SoundSubmixSends.Add(LongSubmixSend);
	}
}

void FAcousticSourceDataOverride::SetFallbackSends(FWaveInstance* InOutWaveInstance, const FTransform& InListenerTransform, uint32 InSourceId, uint32 InPlayOrder)
{
	FAcousticRenderData Fallback;
	Fallback.AudioID = InPlayOrder;
	Fallback.ListenerLocation = InListenerTransform.GetLocation();
	Fallback.SoundLocation = InOutWaveInstance->ActiveSound->Transform.GetLocation();
	Fallback.DirectDistance = FMath::Max(FVector::Dist(Fallback.SoundLocation, Fallback.ListenerLocation), 1.f);
	Fallback.RT60 = 0.f;
	Fallback.ReverbGain = -60.f;

	FAcousticSynthTap DirectTap;
	DirectTap.AudioID = InPlayOrder;
	DirectTap.VirtualSourceLocation = Fallback.SoundLocation;
	DirectTap.Volume = 1.f;
	DirectTap.Distance = Fallback.DirectDistance;
	DirectTap.bIsDirect = true;
	Fallback.Taps.Add(DirectTap);

	if (TryCacheSpatializer())
	{
		CachedSpatializer->SetRenderData(InSourceId, Fallback);
	}

	if (!ShortSubmixSend.SoundSubmix && !MediumSubmixSend.SoundSubmix && !LongSubmixSend.SoundSubmix)
	{
		return; // No reverb submixes configured.
	}

	FAcousticReverbSendState& State = ReverbSendStates.FindOrAdd(InPlayOrder);
	State.Short = FMath::FInterpTo(State.Short, 0.f, BlockTimeSec, 10.f);
	State.Medium = FMath::FInterpTo(State.Medium, 0.f, BlockTimeSec, 10.f);
	State.Long = FMath::FInterpTo(State.Long, 0.f, BlockTimeSec, 10.f);

	ShortSubmixSend.SendLevel = State.Short;
	MediumSubmixSend.SendLevel = State.Medium;
	LongSubmixSend.SendLevel = State.Long;

	InOutWaveInstance->SoundSubmixSends.RemoveAll([this](const FSoundSubmixSendInfo& Send)
	{
		return (ShortSubmixSend.SoundSubmix && Send.SoundSubmix == ShortSubmixSend.SoundSubmix)
			|| (MediumSubmixSend.SoundSubmix && Send.SoundSubmix == MediumSubmixSend.SoundSubmix)
			|| (LongSubmixSend.SoundSubmix && Send.SoundSubmix == LongSubmixSend.SoundSubmix);
	});
	if (ShortSubmixSend.SoundSubmix)
	{
		InOutWaveInstance->SoundSubmixSends.Add(ShortSubmixSend);
	}
	if (MediumSubmixSend.SoundSubmix)
	{
		InOutWaveInstance->SoundSubmixSends.Add(MediumSubmixSend);
	}
	if (LongSubmixSend.SoundSubmix)
	{
		InOutWaveInstance->SoundSubmixSends.Add(LongSubmixSend);
	}
}

void FAcousticSourceDataOverride::OnAllSourcesProcessed()
{
}
