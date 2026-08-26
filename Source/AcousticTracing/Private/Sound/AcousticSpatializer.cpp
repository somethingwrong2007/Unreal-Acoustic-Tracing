#include "Sound/AcousticSpatializer.h"

#include "AudioDevice.h"
#include "DSP/Dsp.h"
#include "AcousticTracing.h"
#include "AcousticTracingLog.h"
#include "AcousticTracingSettings.h"

namespace
{
	FCriticalSection GSpatializerRegistryMutex;
	TArray<TWeakPtr<FAcousticSpatializer, ESPMode::ThreadSafe>> GSpatializerRegistry;
}

TAudioSpatializationPtr FAcousticSpatializerFactory::CreateNewSpatializationPlugin(FAudioDevice* OwningDevice)
{
	TSharedPtr<FAcousticSpatializer, ESPMode::ThreadSafe> NewPlugin = MakeShared<FAcousticSpatializer, ESPMode::ThreadSafe>();
	{
		FScopeLock Lock(&GSpatializerRegistryMutex);
		GSpatializerRegistry.Add(TWeakPtr<FAcousticSpatializer, ESPMode::ThreadSafe>(NewPlugin));
	}
	return NewPlugin;
}

namespace
{
	constexpr int32 MaxTapsPerSource = 10;
	constexpr float MaxDelayLineSeconds = 1.5f;
	constexpr float MinTapDelaySeconds = 0.0003f;
}

struct FTapState
{
	uint32 Id = 0;
	FVector VirtualSourceLocation = FVector::ZeroVector;
	float Volume = 0.f;
	bool bIsDirect = false;
	bool bIsFadingOut = false;
	Audio::FLinearEase GainEase;
	TArray<float> CurrentDelaySec;
	TArray<float> GainRamp;
	TArray<float> FilterState; // one-pole lowpass state per channel (reflections only)
};

class FAcousticTapDelayProcessor
{
public:
	void Init(uint32 InSampleRate, float InHeadWidth, float InSoundSpeed, float InInterpolationTimeSec)
	{
		SampleRate = InSampleRate;
		HeadWidth = FMath::Max(InHeadWidth, 5.f);
		SoundSpeed = FMath::Max(InSoundSpeed, 1000.f);
		InterpolationTimeSec = FMath::Max(InInterpolationTimeSec, 0.01f);
		constexpr float ReflectionLowpassCutoffHz = 8000.f;
		ReflectionLowpassAlpha = 1.f - FMath::Exp(-2.f * UE_PI * ReflectionLowpassCutoffHz / SampleRate);
		MaxDelaySamples = FMath::Max(static_cast<int32>(MaxDelayLineSeconds * SampleRate) + 1, 1);
		DelayBuffer.SetNumZeroed(MaxDelaySamples);
		WriteIndex = 0;
	}

	void ApplyRenderData(const FAcousticRenderData& InData, float InDirectGainRatio, float InEarlyGainRatio)
	{
		struct FCandidate
		{
			FVector Location = FVector::ZeroVector;
			float Volume = 0.f;
			bool bIsDirect = false;
		};

		TArray<FCandidate> Candidates;
		for (const FAcousticSynthTap& Tap : InData.Taps)
		{
			FCandidate Candidate;
			Candidate.Location = Tap.VirtualSourceLocation;
			Candidate.Volume = Tap.bIsDirect ? Tap.Volume * InDirectGainRatio : Tap.Volume * InEarlyGainRatio;
			Candidate.bIsDirect = Tap.bIsDirect;
			if (Candidate.Volume > 1e-4f)
			{
				Candidates.Add(Candidate);
			}
		}
		if (Candidates.Num() > MaxTapsPerSource)
		{
			Candidates.Sort([](const FCandidate& A, const FCandidate& B) { return A.Volume > B.Volume; });
			Candidates.SetNum(MaxTapsPerSource);
		}

		TSet<uint32> UpdatedTapIds;
		TSet<uint32> UsedTapIds; // each candidate must map to a distinct tap
		for (const FCandidate& Candidate : Candidates)
		{
			uint32 BestTapId = 0;
			float BestDot = 0.90f;
			if (Candidate.bIsDirect)
			{
				// The direct tap can sit exactly on the listener (drone-attached sounds),
				// where its direction vector is near zero and dot-product matching fails.
				// Match direct taps by flag so they are updated in place instead of
				// being recreated every frame.
				for (auto& Pair : Taps)
				{
					FTapState& Tap = Pair.Value;
					if (Tap.bIsDirect && !Tap.bIsFadingOut && !UsedTapIds.Contains(Tap.Id))
					{
						BestTapId = Tap.Id;
						break;
					}
				}
			}
			else
			{
				// Match by LISTENER-RELATIVE direction. Matching against world-origin
				// directions collapses all taps into one in large world coordinates
				// (directions from the origin are nearly identical), which makes the
				// tap delay target jump between reflections every update — the
				// audible "stutter/tremolo" artifact.
				const FVector CandidateDirection = (Candidate.Location - InData.ListenerLocation).GetSafeNormal();
				for (auto& Pair : Taps)
				{
					FTapState& Tap = Pair.Value;
					if (Tap.bIsDirect || Tap.bIsFadingOut || UsedTapIds.Contains(Tap.Id))
					{
						continue;
					}

					const FVector TapDirection = (Tap.VirtualSourceLocation - InData.ListenerLocation).GetSafeNormal();
					const float Dot = FVector::DotProduct(TapDirection, CandidateDirection);
					if (Dot > BestDot)
					{
						BestDot = Dot;
						BestTapId = Tap.Id;
					}
				}
			}

			if (BestTapId != 0)
			{
				FTapState& Tap = Taps[BestTapId];
				// Blend instead of snapping: kills the 20ms "twitch" from trace jitter
				// while still tracking genuine room changes within ~40-60ms.
				Tap.VirtualSourceLocation = FMath::Lerp(Tap.VirtualSourceLocation, Candidate.Location, 0.5f);
				Tap.Volume = FMath::Lerp(Tap.Volume, Candidate.Volume, 0.5f);
				Tap.GainEase.SetValue(Tap.Volume, InterpolationTimeSec);
				Tap.bIsFadingOut = false;
				UpdatedTapIds.Add(BestTapId);
				UsedTapIds.Add(BestTapId);
			}
			else
			{
				FTapState NewTap;
				NewTap.Id = NextTapId++;
				NewTap.VirtualSourceLocation = Candidate.Location;
				NewTap.Volume = Candidate.Volume;
				NewTap.bIsDirect = Candidate.bIsDirect;
				NewTap.GainEase.Init(SampleRate);
				NewTap.GainEase.SetValue(0.f);
				NewTap.GainEase.SetValue(Candidate.Volume, InterpolationTimeSec);
				NewTap.CurrentDelaySec.SetNum(2);
				NewTap.CurrentDelaySec[0] = -1.f; // "not yet set" sentinel
				NewTap.CurrentDelaySec[1] = -1.f;
				NewTap.FilterState.SetNumZeroed(2);
				Taps.Add(NewTap.Id, NewTap);
				UpdatedTapIds.Add(NewTap.Id);
				UsedTapIds.Add(NewTap.Id);
			}
		}

		// Fade out taps that were not updated this pass.
		for (auto& Pair : Taps)
		{
			FTapState& Tap = Pair.Value;
			if (!UpdatedTapIds.Contains(Tap.Id) && !Tap.bIsFadingOut)
			{
				Tap.bIsFadingOut = true;
				Tap.GainEase.SetValue(0.f, InterpolationTimeSec * 5.f);
			}
		}
	}

	void ProcessAudio(const FAudioPluginSourceInputData& InInputData, FAudioPluginSourceOutputData& InOutputData)
	{
		const int32 NumInputChannels = FMath::Max(InInputData.NumChannels, 1);
		const int32 NumFrames = InInputData.AudioBuffer ? InInputData.AudioBuffer->Num() / NumInputChannels : 0;
		if (NumFrames <= 0)
		{
			return;
		}

		// Downmix to mono and write to the delay line.
		MonoBuffer.SetNumUninitialized(NumFrames);
		for (int32 FrameIndex = 0; FrameIndex < NumFrames; ++FrameIndex)
		{
			float Sum = 0.f;
			for (int32 ChannelIndex = 0; ChannelIndex < NumInputChannels; ++ChannelIndex)
			{
				Sum += (*InInputData.AudioBuffer)[NumInputChannels * FrameIndex + ChannelIndex];
			}
			MonoBuffer[FrameIndex] = Sum / NumInputChannels;
			DelayBuffer[WriteIndex] = MonoBuffer[FrameIndex];
			WriteIndex = (WriteIndex + 1) % MaxDelaySamples;
		}

		// Bypass path: direct mono-to-stereo mix (used before the first render data arrives).
		if (Taps.IsEmpty())
		{
			for (int32 FrameIndex = 0; FrameIndex < NumFrames; ++FrameIndex)
			{
				InOutputData.AudioBuffer[2 * FrameIndex] += MonoBuffer[FrameIndex];
				InOutputData.AudioBuffer[2 * FrameIndex + 1] += MonoBuffer[FrameIndex];
			}
			return;
		}

		const FSpatializationParams* Params = InInputData.SpatializationParams;
		if (!Params)
		{
			return;
		}

		// Precompute each tap's gain ramp once per block so both ears use identical
		// gains (advancing the ease per channel would double its speed and desync
		// the left/right fade, which sounds like wobble/noise).
		for (auto& Pair : Taps)
		{
			FTapState& Tap = Pair.Value;
			Tap.GainRamp.SetNumUninitialized(NumFrames);
			for (int32 FrameIndex = 0; FrameIndex < NumFrames; ++FrameIndex)
			{
				Tap.GainRamp[FrameIndex] = Tap.GainEase.GetNextValue(1);
			}
		}

		const FVector ListenerPosition = Params->ListenerPosition;
		const FQuat ListenerOrientation = Params->ListenerOrientation;
		const FVector ChannelDirections[2] = { FVector::LeftVector, FVector::RightVector };

		TArray<uint32> TapsToRemove;

		for (int32 ChannelIndex = 0; ChannelIndex < 2; ++ChannelIndex)
		{
			const FVector EarPosition = ListenerPosition
				+ ListenerOrientation.RotateVector(ChannelDirections[ChannelIndex]) * (HeadWidth * 0.5f);
			const FVector EarDirection = (EarPosition - ListenerPosition).GetSafeNormal();

			TArray<float> ChannelBuffer;
			ChannelBuffer.SetNumZeroed(NumFrames);

			for (auto& Pair : Taps)
			{
				FTapState& Tap = Pair.Value;
				const FVector TapVirtualLocation = Tap.bIsDirect
					? Params->EmitterWorldPosition
					: Tap.VirtualSourceLocation;

				const FVector EmitterRelative = TapVirtualLocation - ListenerPosition;
				const float EmitterDistance = EmitterRelative.Size();
				const FVector EmitterDirection = (EmitterDistance > 0.1f)
					? EmitterRelative / EmitterDistance
					: FVector::ForwardVector;

				const float PanGain = (FVector::DotProduct(EarDirection, EmitterDirection) * 0.5f + 1.f) * 0.5f;
				if (!FMath::IsFinite(PanGain))
				{
					continue;
				}

				if (Tap.bIsDirect)
				{
					// Direct sound: pure pass-through with gain/pan, no delay line.
					// This makes the drone's own audio immune to any movement-induced
					// delay artifacts (the old trace-time anchor lagged behind a fast
					// drone and time-stretched the direct sound every block — the
					// "buzzing + stutter" that got worse with speed).
					for (int32 FrameIndex = 0; FrameIndex < NumFrames; ++FrameIndex)
					{
						const float Gain = Tap.GainRamp[FrameIndex];
						if (!FMath::IsFinite(Gain))
						{
							continue;
						}
						ChannelBuffer[FrameIndex] += MonoBuffer[FrameIndex] * Gain * PanGain;
					}
					continue;
				}

				// Reflections: world-anchored image sources read from the delay line.
				const float TargetDelaySec = FMath::Max(
					FMath::Clamp(
					FVector::Dist(TapVirtualLocation, EarPosition) / SoundSpeed,
					0.f,
					MaxDelayLineSeconds),
					MinTapDelaySeconds);
				if (!FMath::IsFinite(TargetDelaySec))
				{
					continue;
				}
				float StartDelaySec = Tap.CurrentDelaySec[ChannelIndex];
				if (StartDelaySec < 0.f)
				{
					StartDelaySec = TargetDelaySec;
				}
				Tap.CurrentDelaySec[ChannelIndex] = TargetDelaySec;

				for (int32 FrameIndex = 0; FrameIndex < NumFrames; ++FrameIndex)
				{
					const float Frac = static_cast<float>(FrameIndex) / static_cast<float>(NumFrames);
					// Read a sliding window from the delay line: output frame i must
					// correspond to the input written (delay + (NumFrames-i)/sr)
					// seconds ago. Without the sliding offset every output frame would
					// read the SAME delayed sample, producing a block-rate step
					// waveform — the harsh static/"electric buzzing" artifact.
					const float DelaySec = FMath::Lerp(StartDelaySec, TargetDelaySec, Frac)
						+ (static_cast<float>(NumFrames - FrameIndex) / SampleRate);
					float Sample = ReadAt(DelaySec);
					// Simple one-pole lowpass simulates surface/air absorption and
					// removes the metallic high-frequency comb of loud reflections.
					float& FilterState = Tap.FilterState[ChannelIndex];
					FilterState += ReflectionLowpassAlpha * (Sample - FilterState);
					Sample = FilterState;

					const float Gain = Tap.GainRamp[FrameIndex];
					if (!FMath::IsFinite(Gain))
					{
						continue;
					}
					ChannelBuffer[FrameIndex] += Sample * Gain * PanGain;
				}

				if (Tap.bIsFadingOut && Tap.GainEase.IsDone())
				{
					TapsToRemove.AddUnique(Tap.Id);
				}
			}

			for (int32 FrameIndex = 0; FrameIndex < NumFrames; ++FrameIndex)
			{
				InOutputData.AudioBuffer[2 * FrameIndex + ChannelIndex] += ChannelBuffer[FrameIndex];
			}
		}

		for (const uint32 TapId : TapsToRemove)
		{
			Taps.Remove(TapId);
		}
	}

private:
	float ReadAt(float InDelaySec) const
	{
		const float DelaySamples = FMath::Clamp(InDelaySec * SampleRate, 1.f, static_cast<float>(MaxDelaySamples - 1));
		float ReadPosition = static_cast<float>(WriteIndex) - DelaySamples;
		if (ReadPosition < 0.f)
		{
			ReadPosition += MaxDelaySamples;
		}

		const int32 Index0 = FMath::FloorToInt32(ReadPosition) % MaxDelaySamples;
		const int32 Index1 = (Index0 + 1) % MaxDelaySamples;
		const float Fraction = ReadPosition - FMath::Floor(ReadPosition);
		return FMath::Lerp(DelayBuffer[Index0], DelayBuffer[Index1], Fraction);
	}

	uint32 SampleRate = 0;
	float HeadWidth = 30.f;
	float SoundSpeed = 34300.f;
	float InterpolationTimeSec = 0.03f;
	float ReflectionLowpassAlpha = 0.f;
	int32 MaxDelaySamples = 1;
	int32 WriteIndex = 0;
	uint32 NextTapId = 1;
	TArray<float> DelayBuffer;
	TArray<float> MonoBuffer;
	TMap<uint32, FTapState> Taps;
};

void FAcousticSpatializer::Initialize(const FAudioPluginInitializationParams InitializationParams)
{
	SampleRate = InitializationParams.SampleRate;
	BufferLength = InitializationParams.BufferLength;
	MaxNumSources = InitializationParams.NumSources;

	if (const UAcousticTracingSettings* Settings = GetDefault<UAcousticTracingSettings>())
	{
		HeadWidth = AcousticTracing::GetHeadWidth();
		SoundSpeed = AcousticTracing::GetSoundSpeed();
		DirectSoundGainRatio = FMath::Pow(10.f, Settings->DirectSoundGain / 20.f);
		EarlyReflectionGainRatio = FMath::Pow(10.f, Settings->EarlyReflectionGain / 20.f);
	}

	bIsInitialized = true;
}

bool FAcousticSpatializer::IsSpatializationEffectInitialized() const
{
	return bIsInitialized;
}

void FAcousticSpatializer::OnInitSource(const uint32 SourceId, const FName& AudioComponentUserId, USpatializationPluginSourceSettingsBase* InSettings)
{
	InitSourceQueue.Enqueue(SourceId);
}

void FAcousticSpatializer::OnReleaseSource(const uint32 SourceId)
{
	ReleaseSourceQueue.Enqueue(SourceId);
}

void FAcousticSpatializer::SetRenderData(uint32 InSourceId, const FAcousticRenderData& InRenderData)
{
	RenderDataQueue.Enqueue(TPair<uint32, FAcousticRenderData>(InSourceId, InRenderData));
}

bool FAcousticSpatializer::IsRegistered(FAcousticSpatializer* InSpatializer)
{
	FScopeLock Lock(&GSpatializerRegistryMutex);
	for (const TWeakPtr<FAcousticSpatializer, ESPMode::ThreadSafe>& WeakSpatializer : GSpatializerRegistry)
	{
		if (WeakSpatializer.Pin().Get() == InSpatializer)
		{
			return true;
		}
	}
	return false;
}

void FAcousticSpatializer::DrainQueues()
{
	FScopeLock Lock(&StateMutex);

	uint32 SourceId = 0;
	while (InitSourceQueue.Dequeue(SourceId))
	{
		if (!Processors.Contains(SourceId))
		{
			TSharedPtr<FAcousticTapDelayProcessor> Processor = MakeShared<FAcousticTapDelayProcessor>();
			Processor->Init(SampleRate, HeadWidth, SoundSpeed, TapInterpolationTime);
			Processors.Add(SourceId, Processor);
		}
	}

	while (ReleaseSourceQueue.Dequeue(SourceId))
	{
		Processors.Remove(SourceId);
	}

	TPair<uint32, FAcousticRenderData> RenderDataPair;
	while (RenderDataQueue.Dequeue(RenderDataPair))
	{
		if (TSharedPtr<FAcousticTapDelayProcessor>* Found = Processors.Find(RenderDataPair.Key))
		{
			(*Found)->ApplyRenderData(RenderDataPair.Value, DirectSoundGainRatio, EarlyReflectionGainRatio);
		}
	}
}

void FAcousticSpatializer::ProcessAudio(const FAudioPluginSourceInputData& InputData, FAudioPluginSourceOutputData& OutputData)
{
	DrainQueues();

	if (TSharedPtr<FAcousticTapDelayProcessor>* Found = Processors.Find(static_cast<uint32>(InputData.SourceId)))
	{
		(*Found)->ProcessAudio(InputData, OutputData);
	}
	else
	{
		// Unknown source: fall back to a plain mono-to-stereo pass-through.
		const int32 NumInputChannels = FMath::Max(InputData.NumChannels, 1);
		const int32 NumFrames = InputData.AudioBuffer ? InputData.AudioBuffer->Num() / NumInputChannels : 0;
		for (int32 FrameIndex = 0; FrameIndex < NumFrames; ++FrameIndex)
		{
			float Sum = 0.f;
			for (int32 ChannelIndex = 0; ChannelIndex < NumInputChannels; ++ChannelIndex)
			{
				Sum += (*InputData.AudioBuffer)[NumInputChannels * FrameIndex + ChannelIndex];
			}
			const float Sample = Sum / NumInputChannels;
			OutputData.AudioBuffer[2 * FrameIndex] += Sample;
			OutputData.AudioBuffer[2 * FrameIndex + 1] += Sample;
		}
	}
}
