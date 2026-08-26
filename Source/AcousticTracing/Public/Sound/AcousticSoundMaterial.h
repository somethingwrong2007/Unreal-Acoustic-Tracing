#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "AcousticSoundMaterial.generated.h"

/**
 * Acoustic properties of a surface. Mirrors the reference plugin's sound material
 * concept so the same authoring workflow applies, but the values are read on the
 * CPU from custom primitive data instead of in a GPU shader.
 */
UCLASS(BlueprintType)
class ACOUSTICTRACING_API UAcousticSoundMaterial : public UDataAsset
{
	GENERATED_BODY()

public:
	UAcousticSoundMaterial();

	UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Acoustic Tracing|Sound Material")
	float GetReflectionFactor() const { return ReflectionFactor; }

	UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Acoustic Tracing|Sound Material")
	float GetScatteringFactor() const { return ScatteringFactor; }

	UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Acoustic Tracing|Sound Material")
	float GetAbsorptionCoefficient() const { return AbsorptionCoefficient; }

	/** Fraction of sound energy reflected (0 = absorb all, 1 = reflect all). */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Acoustic Tracing", meta = (ClampMin = "0", ClampMax = "1"))
	float ReflectionFactor;

	/** How much the reflection is diffused (0 = mirror, 1 = fully diffuse). */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Acoustic Tracing", meta = (ClampMin = "0", ClampMax = "1"))
	float ScatteringFactor;

	/** Sound energy removed at each reflection (0 = none, 1 = absorb everything). Applied per bounce, Steam-Audio style. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Acoustic Tracing", meta = (DisplayName = "Absorption Coefficient (per bounce)", ClampMin = "0", ClampMax = "1"))
	float AbsorptionCoefficient;
};
