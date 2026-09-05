#include "AcousticTracingSettings.h"

UAcousticTracingSettings::UAcousticTracingSettings()
{
	bEnabled = true;
	RayCount = 48;
	MaxReflectionDepth = 1;
	MaxTraceTime = 0.15f;
	MinUpdateInterval = 0.04f; // 25 Hz full rate; adaptive drops to ~10 Hz when idle
	MaxActiveSoundSources = 8;
	TraceChannel = ECC_Visibility;
	bTraceComplex = false;
	bTraceOcclusion = false;
	bAutoDetectMaskedTransparency = true;
	bAdaptiveTraceRate = true;
	AdaptiveTraceMaxScale = 2.5f; // 0.04s * 2.5 = 0.1s -> 10 Hz floor
	AdaptiveTraceFastSpeed = 300.f;
	bPredictiveTracing = true;
	PredictiveTraceTime = 0.05f;
	PredictiveTraceBackoffCm = 15.f;

	SoundSpeed = 34300.f;
	HeadWidth = 30.f;
	EarlyReflectionMaxCount = 10;

	DirectSoundGain = 0.f;
	EarlyReflectionGain = 0.f;
	ReverbGain = 0.f;
	ReverbTimeMultiplier = 1.f;

	FallbackReflectionFactor = 0.9f;
	FallbackScatteringFactor = 0.2f;
	FallbackAbsorptionCoefficient = 0.15f;
	MinReflectionDistance = 30.f;
	MinReflectionVolume = 0.01f;
	ReflectionVolumeCap = 1.0f;
	CustomPrimitiveDataStartFloatIndex = 0;

	// Default reverb submixes shipped with the plugin. The paths are soft so
	// projects can swap them; the source-data-override loads each one and reads
	// its DecayTime to drive the short/mid/long send bands.
	ShortReverbSubmixPath = FSoftObjectPath(TEXT("/AcousticTracing/SoundEffects/AudioTracingSubMixShortTail.AudioTracingSubMixShortTail"));
	MediumReverbSubmixPath = FSoftObjectPath(TEXT("/AcousticTracing/SoundEffects/AudioTracingSubMixMidTail.AudioTracingSubMixMidTail"));
	LongReverbSubmixPath = FSoftObjectPath(TEXT("/AcousticTracing/SoundEffects/AudioTracingSubMixLongTail.AudioTracingSubMixLongTail"));
}
