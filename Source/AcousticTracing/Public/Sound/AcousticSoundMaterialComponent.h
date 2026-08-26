#pragma once

#include "CoreMinimal.h"
#include "Components/SceneComponent.h"
#include "AcousticSoundMaterialComponent.generated.h"

class UAcousticSoundMaterial;
class UPrimitiveComponent;

/**
 * Attach to a static/skeletal mesh to give it acoustic material properties.
 * The values are written into the parent primitive's custom primitive data where
 * the CPU tracer reads them per hit.
 */
UCLASS(ClassGroup = (Audio), meta = (BlueprintSpawnableComponent, DisplayName = "Acoustic Sound Material"))
class ACOUSTICTRACING_API UAcousticSoundMaterialComponent : public USceneComponent
{
	GENERATED_BODY()

public:
	UAcousticSoundMaterialComponent();

	virtual void OnRegister() override;
	virtual void OnUnregister() override;
	virtual void OnAttachmentChanged() override;
	virtual void BeginPlay() override;

	UFUNCTION(BlueprintCallable, Category = "Acoustic Tracing")
	void ApplySoundMaterial();

	UFUNCTION(BlueprintCallable, Category = "Acoustic Tracing")
	void ClearSoundMaterial();

	/** Optional reusable material asset. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Acoustic Tracing")
	TObjectPtr<UAcousticSoundMaterial> SoundMaterial;

	/** Use the manual values below instead of the asset. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Acoustic Tracing")
	bool bUseCustomValues;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Acoustic Tracing", meta = (EditCondition = "bUseCustomValues", ClampMin = "0", ClampMax = "1"))
	float CustomReflectionFactor;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Acoustic Tracing", meta = (EditCondition = "bUseCustomValues", ClampMin = "0", ClampMax = "1"))
	float CustomScatteringFactor;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Acoustic Tracing", meta = (EditCondition = "bUseCustomValues", ClampMin = "0"))
	float CustomAbsorptionCoefficient;

private:
	UPrimitiveComponent* GetParentPrimitive() const;
	void ApplyToPrimitive(UPrimitiveComponent* InPrimitive);
	void ResolveValues(float& OutReflection, float& OutScattering, float& OutAbsorption) const;
};
