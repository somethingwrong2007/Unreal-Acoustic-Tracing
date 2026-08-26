#include "AcousticTracing.h"

#include "ISettingsModule.h"
#include "AcousticTracingLog.h"
#include "AcousticTracingSettings.h"
#include "Features/IModularFeatures.h"
#include "IAudioExtensionPlugin.h"

#define LOCTEXT_NAMESPACE "FAcousticTracingModule"

void FAcousticTracingModule::StartupModule()
{
	IModularFeatures::Get().RegisterModularFeature(
		FAcousticSpatializerFactory::GetModularFeatureName(), &SpatializerFactory);
	IModularFeatures::Get().RegisterModularFeature(
		FAcousticSourceDataOverrideFactory::GetModularFeatureName(), &SourceDataOverrideFactory);

#if WITH_EDITOR
	// Explicitly register the settings page. Relying on UDeveloperSettings
	// auto-discovery is not reliable in every editor setup.
	if (ISettingsModule* SettingsModule = FModuleManager::GetModulePtr<ISettingsModule>("Settings"))
	{
		SettingsModule->RegisterSettings(
			"Project",
			"Plugins",
			"Acoustic Tracing",
			LOCTEXT("AcousticTracingSettingsName", "Acoustic Tracing"),
			LOCTEXT("AcousticTracingSettingsDescription", "CPU-based audio tracing: early reflections and reverb without hardware ray tracing."),
			GetMutableDefault<UAcousticTracingSettings>());
	}
#endif

	UE_LOG(LogAcousticTracing, Log, TEXT("Acoustic Tracing module started (CPU tracing, no hardware ray tracing required)."));
}

void FAcousticTracingModule::ShutdownModule()
{
#if WITH_EDITOR
	if (ISettingsModule* SettingsModule = FModuleManager::GetModulePtr<ISettingsModule>("Settings"))
	{
		SettingsModule->UnregisterSettings("Project", "Plugins", "Acoustic Tracing");
	}
#endif

	IModularFeatures::Get().UnregisterModularFeature(
		FAcousticSourceDataOverrideFactory::GetModularFeatureName(), &SourceDataOverrideFactory);
	IModularFeatures::Get().UnregisterModularFeature(
		FAcousticSpatializerFactory::GetModularFeatureName(), &SpatializerFactory);
}

static TAutoConsoleVariable<int32> CVarAcousticTracingShowDebug(
	TEXT("AcousticTracing.ShowDebug"),
	0,
	TEXT("Visualize traced reflection taps.\n0: Disable (default)\n1: Enable."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarAcousticTracingLogTaps(
	TEXT("AcousticTracing.LogTaps"),
	0,
	TEXT("Log the traced tap list once per second (direction, distance, volume).\n0: Disable (default)\n1: Enable."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarAcousticTracingEnabled(
	TEXT("AcousticTracing.Enabled"),
	-1,
	TEXT("Master tracing switch, overrides the project setting at runtime.\n-1: Use project setting (default)\n0: Force tracing off\n1: Force tracing on."),
	ECVF_Default);

bool AcousticTracing::IsTracingEnabled()
{
	// Console override wins; -1 falls back to the project setting so the two
	// stay in sync without the command writing to the config file.
	const int32 Override = CVarAcousticTracingEnabled.GetValueOnAnyThread();
	if (Override >= 0)
	{
		return Override > 0;
	}

	const UAcousticTracingSettings* Settings = GetDefault<UAcousticTracingSettings>();
	return Settings && Settings->bEnabled;
}

float AcousticTracing::GetSoundSpeed()
{
	const UAcousticTracingSettings* Settings = GetDefault<UAcousticTracingSettings>();
	return Settings ? Settings->SoundSpeed : 34300.f;
}

float AcousticTracing::GetHeadWidth()
{
	const UAcousticTracingSettings* Settings = GetDefault<UAcousticTracingSettings>();
	return Settings ? Settings->HeadWidth : 30.f;
}

float AcousticTracing::GetMinUpdateInterval()
{
	const UAcousticTracingSettings* Settings = GetDefault<UAcousticTracingSettings>();
	return Settings ? Settings->MinUpdateInterval : 0.02f;
}

float AcousticTracing::GetMaxTraceTime()
{
	const UAcousticTracingSettings* Settings = GetDefault<UAcousticTracingSettings>();
	return Settings ? Settings->MaxTraceTime : 0.3f;
}

int32 AcousticTracing::GetRayCount()
{
	const UAcousticTracingSettings* Settings = GetDefault<UAcousticTracingSettings>();
	return Settings ? Settings->RayCount : 24;
}

int32 AcousticTracing::GetMaxReflectionDepth()
{
	const UAcousticTracingSettings* Settings = GetDefault<UAcousticTracingSettings>();
	return Settings ? Settings->MaxReflectionDepth : 1;
}

int32 AcousticTracing::GetMaxActiveSoundSources()
{
	const UAcousticTracingSettings* Settings = GetDefault<UAcousticTracingSettings>();
	return Settings ? Settings->MaxActiveSoundSources : 8;
}

bool AcousticTracing::IsDebugVisualizationEnabled()
{
	return CVarAcousticTracingShowDebug.GetValueOnAnyThread() > 0;
}

bool AcousticTracing::IsTapLoggingEnabled()
{
	return CVarAcousticTracingLogTaps.GetValueOnAnyThread() > 0;
}

#undef LOCTEXT_NAMESPACE

IMPLEMENT_MODULE(FAcousticTracingModule, AcousticTracing)
