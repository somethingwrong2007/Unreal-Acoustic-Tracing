#include "Sound/AcousticSoundMaterialComponent.h"

#include "Components/PrimitiveComponent.h"
#include "AcousticTracingSettings.h"
#include "Sound/AcousticSoundMaterial.h"

UAcousticSoundMaterialComponent::UAcousticSoundMaterialComponent()
	: bUseCustomValues(false)
	, CustomReflectionFactor(0.9f)
	, CustomScatteringFactor(0.2f)
	, CustomAbsorptionCoefficient(0.15f)
{
}

void UAcousticSoundMaterialComponent::OnRegister()
{
	Super::OnRegister();
	ApplySoundMaterial();
}

void UAcousticSoundMaterialComponent::OnUnregister()
{
	ClearSoundMaterial();
	Super::OnUnregister();
}

void UAcousticSoundMaterialComponent::OnAttachmentChanged()
{
	Super::OnAttachmentChanged();
	ApplySoundMaterial();
}

void UAcousticSoundMaterialComponent::BeginPlay()
{
	Super::BeginPlay();
	ApplySoundMaterial();
}

void UAcousticSoundMaterialComponent::ResolveValues(float& OutReflection, float& OutScattering, float& OutAbsorption) const
{
	if (SoundMaterial != nullptr)
	{
		OutReflection = SoundMaterial->GetReflectionFactor();
		OutScattering = SoundMaterial->GetScatteringFactor();
		OutAbsorption = SoundMaterial->GetAbsorptionCoefficient();
		return;
	}

	if (bUseCustomValues)
	{
		OutReflection = CustomReflectionFactor;
		OutScattering = CustomScatteringFactor;
		OutAbsorption = CustomAbsorptionCoefficient;
		return;
	}

	const UAcousticTracingSettings* Settings = GetDefault<UAcousticTracingSettings>();
	OutReflection = Settings ? Settings->FallbackReflectionFactor : 0.9f;
	OutScattering = Settings ? Settings->FallbackScatteringFactor : 0.2f;
	OutAbsorption = Settings ? Settings->FallbackAbsorptionCoefficient : 0.15f;
}

UPrimitiveComponent* UAcousticSoundMaterialComponent::GetParentPrimitive() const
{
	if (UPrimitiveComponent* AttachedPrimitive = Cast<UPrimitiveComponent>(GetAttachParent()))
	{
		return AttachedPrimitive;
	}
	return nullptr;
}

void UAcousticSoundMaterialComponent::ApplyToPrimitive(UPrimitiveComponent* InPrimitive)
{
	if (!InPrimitive)
	{
		return;
	}

	float Reflection = 0.9f;
	float Scattering = 0.2f;
	float Absorption = 0.15f;
	ResolveValues(Reflection, Scattering, Absorption);

	const UAcousticTracingSettings* Settings = GetDefault<UAcousticTracingSettings>();
	const int32 StartIndex = Settings
		? FMath::Clamp(Settings->CustomPrimitiveDataStartFloatIndex, 0, FCustomPrimitiveData::NumCustomPrimitiveDataFloats - 3)
		: 0;

	// Packing: [1+scattering, reflection, absorption] so the tracer can tell an
	// explicitly set material from an unset one. Matches the reference plugin.
	InPrimitive->SetCustomPrimitiveDataFloat(StartIndex, 1.f + FMath::Clamp(Scattering, 0.f, 1.f));
	InPrimitive->SetCustomPrimitiveDataFloat(StartIndex + 1, FMath::Clamp(Reflection, 0.f, 1.f));
	InPrimitive->SetCustomPrimitiveDataFloat(StartIndex + 2, FMath::Clamp(Absorption, 0.f, 1.f));
}

void UAcousticSoundMaterialComponent::ApplySoundMaterial()
{
	ApplyToPrimitive(GetParentPrimitive());
}

void UAcousticSoundMaterialComponent::ClearSoundMaterial()
{
	UPrimitiveComponent* Primitive = GetParentPrimitive();
	if (!Primitive)
	{
		return;
	}

	const UAcousticTracingSettings* Settings = GetDefault<UAcousticTracingSettings>();
	const int32 StartIndex = Settings
		? FMath::Clamp(Settings->CustomPrimitiveDataStartFloatIndex, 0, FCustomPrimitiveData::NumCustomPrimitiveDataFloats - 3)
		: 0;

	Primitive->SetCustomPrimitiveDataFloat(StartIndex, 0.f);
	Primitive->SetCustomPrimitiveDataFloat(StartIndex + 1, 0.f);
	Primitive->SetCustomPrimitiveDataFloat(StartIndex + 2, 0.f);
}
