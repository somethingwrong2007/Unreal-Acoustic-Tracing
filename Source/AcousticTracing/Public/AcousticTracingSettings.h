#pragma once

#include "CoreMinimal.h"
#include "Engine/DeveloperSettings.h"
#include "Engine/EngineTypes.h"
#include "UObject/SoftObjectPath.h"
#include "AcousticTracingSettings.generated.h"

UCLASS(config = Game, defaultconfig, meta = (DisplayName = "Acoustic Tracing"))
class ACOUSTICTRACING_API UAcousticTracingSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	UAcousticTracingSettings();

	virtual FName GetContainerName() const override
	{
		return TEXT("Project");
	}

	virtual FName GetCategoryName() const override
	{
		return TEXT("Plugins");
	}

	virtual FName GetSectionName() const override
	{
		return TEXT("Acoustic Tracing");
	}

	UPROPERTY(config, EditAnywhere, Category = "Tracing", meta = (DisplayName = "Enabled"))
	bool bEnabled;

	UPROPERTY(config, EditAnywhere, Category = "Tracing", meta = (ClampMin = "4", ClampMax = "128", UIMin = "8", UIMax = "64"))
	int32 RayCount;

	UPROPERTY(config, EditAnywhere, Category = "Tracing", meta = (ClampMin = "0", ClampMax = "4"))
	int32 MaxReflectionDepth;

	UPROPERTY(config, EditAnywhere, Category = "Tracing", meta = (ClampMin = "0.05", ClampMax = "2.0"))
	float MaxTraceTime;

	UPROPERTY(config, EditAnywhere, Category = "Tracing", meta = (ClampMin = "0.016", ClampMax = "0.25"))
	float MinUpdateInterval;

	UPROPERTY(config, EditAnywhere, Category = "Tracing", meta = (ClampMin = "1", ClampMax = "32"))
	int32 MaxActiveSoundSources;

	UPROPERTY(config, EditAnywhere, Category = "Tracing", meta = (DisplayName = "Trace Channel"))
	TEnumAsByte<ECollisionChannel> TraceChannel;

	UPROPERTY(config, EditAnywhere, Category = "Tracing")
	bool bTraceComplex;

	UPROPERTY(config, EditAnywhere, Category = "Tracing", meta = (DisplayName = "Trace Direct Occlusion"))
	bool bTraceOcclusion;

	UPROPERTY(config, EditAnywhere, Category = "Tracing", meta = (DisplayName = "Auto-Detect Masked Transparency", ToolTip = "Treat masked + two-sided materials (fences, grilles, wire mesh) as acoustically transparent. Disable if your walls use masked two-sided materials and rays pass through them."))
	bool bAutoDetectMaskedTransparency;

	UPROPERTY(config, EditAnywhere, Category = "Performance", meta = (DisplayName = "Adaptive Trace Rate", ToolTip = "Slow the trace rate down when the listener and sounds barely move, and run at full rate during fast motion."))
	bool bAdaptiveTraceRate;

	UPROPERTY(config, EditAnywhere, Category = "Performance", meta = (DisplayName = "Adaptive Rate Max Slowdown", ClampMin = "1", ClampMax = "10"))
	float AdaptiveTraceMaxScale;

	UPROPERTY(config, EditAnywhere, Category = "Performance", meta = (DisplayName = "Adaptive Rate Fast Speed (cm/s)", ClampMin = "50", ClampMax = "2000", ToolTip = "Motion above this speed runs the trace at the full (minimum) interval."))
	float AdaptiveTraceFastSpeed;

	UPROPERTY(config, EditAnywhere, Category = "Performance", meta = (DisplayName = "Predictive Position Tracing", ToolTip = "Extrapolate moving sounds one prediction-time ahead from their velocity before tracing paths, with a safety trace that stops at walls."))
	bool bPredictiveTracing;

	UPROPERTY(config, EditAnywhere, Category = "Performance", meta = (DisplayName = "Prediction Time (s)", ClampMin = "0.01", ClampMax = "0.2"))
	float PredictiveTraceTime;

	UPROPERTY(config, EditAnywhere, Category = "Performance", meta = (DisplayName = "Prediction Wall Backoff (cm)", ClampMin = "0", ClampMax = "100", ToolTip = "How far to pull the predicted position back from a wall hit."))
	float PredictiveTraceBackoffCm;

	UPROPERTY(config, EditAnywhere, Category = "Acoustics", meta = (DisplayName = "Speed of Sound (cm/s)"))
	float SoundSpeed;

	UPROPERTY(config, EditAnywhere, Category = "Acoustics", meta = (DisplayName = "Listener Head Width (cm)"))
	float HeadWidth;

	UPROPERTY(config, EditAnywhere, Category = "Acoustics", meta = (ClampMin = "0", ClampMax = "12"))
	int32 EarlyReflectionMaxCount;

	UPROPERTY(config, EditAnywhere, Category = "Acoustics", meta = (ClampMin = "-60", ClampMax = "10"))
	float DirectSoundGain;

	UPROPERTY(config, EditAnywhere, Category = "Acoustics", meta = (ClampMin = "-60", ClampMax = "10"))
	float EarlyReflectionGain;

	UPROPERTY(config, EditAnywhere, Category = "Acoustics", meta = (ClampMin = "-60", ClampMax = "10"))
	float ReverbGain;

	UPROPERTY(config, EditAnywhere, Category = "Acoustics", meta = (ClampMin = "0.25", ClampMax = "4"))
	float ReverbTimeMultiplier;

	UPROPERTY(config, EditAnywhere, Category = "Acoustics", meta = (ClampMin = "0", ClampMax = "1"))
	float FallbackReflectionFactor;

	UPROPERTY(config, EditAnywhere, Category = "Acoustics", meta = (ClampMin = "0", ClampMax = "1"))
	float FallbackScatteringFactor;

	UPROPERTY(config, EditAnywhere, Category = "Acoustics", meta = (DisplayName = "Fallback Absorption (per bounce)", ClampMin = "0", ClampMax = "1"))
	float FallbackAbsorptionCoefficient;

	UPROPERTY(config, EditAnywhere, Category = "Acoustics", meta = (DisplayName = "Minimum Reflection Distance (cm)", ClampMin = "30", ClampMax = "2000"))
	float MinReflectionDistance;

	UPROPERTY(config, EditAnywhere, Category = "Acoustics", meta = (DisplayName = "Minimum Reflection Volume", ClampMin = "0", ClampMax = "0.5"))
	float MinReflectionVolume;

	UPROPERTY(config, EditAnywhere, Category = "Acoustics", meta = (DisplayName = "Reflection Volume Cap (0.25 = -12dB, 1.0 = direct level)", ClampMin = "0.1", ClampMax = "2"))
	float ReflectionVolumeCap;

	UPROPERTY(config, EditAnywhere, Category = "Acoustics", meta = (ClampMin = "0", ClampMax = "36"))
	int32 CustomPrimitiveDataStartFloatIndex;

	UPROPERTY(config, EditAnywhere, Category = "Reverb Submixes", meta = (AllowedClasses = "/Script/Engine.SoundSubmix"))
	FSoftObjectPath ShortReverbSubmixPath;

	UPROPERTY(config, EditAnywhere, Category = "Reverb Submixes", meta = (AllowedClasses = "/Script/Engine.SoundSubmix"))
	FSoftObjectPath MediumReverbSubmixPath;

	UPROPERTY(config, EditAnywhere, Category = "Reverb Submixes", meta = (AllowedClasses = "/Script/Engine.SoundSubmix"))
	FSoftObjectPath LongReverbSubmixPath;
};
