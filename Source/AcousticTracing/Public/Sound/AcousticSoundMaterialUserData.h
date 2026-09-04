#pragma once

#include "CoreMinimal.h"
#include "Engine/AssetUserData.h"
#include "AcousticSoundMaterialUserData.generated.h"

class UAcousticSoundMaterial;

// Attach this to a StaticMesh asset to give every instance the same acoustic
// material without adding a component to each StaticMeshComponent:
//   StaticMesh asset -> Details -> Advanced -> Asset User Data -> "+" ->
//   Acoustic Sound Material.
// The three values below are what the tracer reads. When a SoundMaterial
// preset is picked, its values are copied in automatically (and can still be
// tweaked per mesh afterwards).
UCLASS(EditInlineNew, meta = (DisplayName = "Acoustic Sound Material"))
class ACOUSTICTRACING_API UAcousticSoundMaterialUserData : public UAssetUserData
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category = "Acoustic Tracing")
	TObjectPtr<UAcousticSoundMaterial> SoundMaterial;

	/** Fraction of sound energy reflected (0 = absorb all, 1 = reflect all). */
	UPROPERTY(EditAnywhere, Category = "Acoustic Tracing", meta = (ClampMin = "0", ClampMax = "1"))
	float ReflectionFactor = 0.9f;

	/** How much the reflection is diffused (0 = mirror, 1 = fully diffuse). */
	UPROPERTY(EditAnywhere, Category = "Acoustic Tracing", meta = (ClampMin = "0", ClampMax = "1"))
	float ScatteringFactor = 0.2f;

	/** Sound energy removed at each reflection (0..1, per bounce). */
	UPROPERTY(EditAnywhere, Category = "Acoustic Tracing", meta = (ClampMin = "0", ClampMax = "1"))
	float AbsorptionCoefficient = 0.15f;

#if WITH_EDITOR
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
#endif
};
