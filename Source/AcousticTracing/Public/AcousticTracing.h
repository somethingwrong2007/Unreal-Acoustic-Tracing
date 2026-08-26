#pragma once

#include "CoreMinimal.h"
#include "Modules/ModuleManager.h"
#include "Sound/AcousticSpatializer.h"
#include "Sound/AcousticSourceDataOverride.h"

namespace AcousticTracing
{
	ACOUSTICTRACING_API bool IsTracingEnabled();
	ACOUSTICTRACING_API float GetSoundSpeed();
	ACOUSTICTRACING_API float GetHeadWidth();
	ACOUSTICTRACING_API float GetMinUpdateInterval();
	ACOUSTICTRACING_API float GetMaxTraceTime();
	ACOUSTICTRACING_API int32 GetRayCount();
	ACOUSTICTRACING_API int32 GetMaxReflectionDepth();
	ACOUSTICTRACING_API int32 GetMaxActiveSoundSources();
	ACOUSTICTRACING_API bool IsDebugVisualizationEnabled();
	ACOUSTICTRACING_API bool IsTapLoggingEnabled();
}

class FAcousticTracingModule : public IModuleInterface
{
public:
	virtual void StartupModule() override;
	virtual void ShutdownModule() override;

	FAcousticSpatializerFactory SpatializerFactory;
	FAcousticSourceDataOverrideFactory SourceDataOverrideFactory;
};
