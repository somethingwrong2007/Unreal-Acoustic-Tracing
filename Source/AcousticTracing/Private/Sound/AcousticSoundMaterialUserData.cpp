#include "Sound/AcousticSoundMaterialUserData.h"

#include "Sound/AcousticSoundMaterial.h"
#include "UObject/UnrealType.h"

#if WITH_EDITOR
void UAcousticSoundMaterialUserData::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	// Picking a preset copies its values into the per-mesh fields, so the
	// tracer only ever reads the plain floats (no asset load at hit time).
	if (PropertyChangedEvent.Property
		&& PropertyChangedEvent.Property->GetFName() == GET_MEMBER_NAME_CHECKED(UAcousticSoundMaterialUserData, SoundMaterial)
		&& SoundMaterial)
	{
		ReflectionFactor = FMath::Clamp(SoundMaterial->GetReflectionFactor(), 0.f, 1.f);
		ScatteringFactor = FMath::Clamp(SoundMaterial->GetScatteringFactor(), 0.f, 1.f);
		AbsorptionCoefficient = FMath::Clamp(SoundMaterial->GetAbsorptionCoefficient(), 0.f, 1.f);
	}
}
#endif
