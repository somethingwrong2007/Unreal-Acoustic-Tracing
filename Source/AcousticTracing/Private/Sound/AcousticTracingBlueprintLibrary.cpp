#include "Sound/AcousticTracingBlueprintLibrary.h"

#include "Engine/StaticMesh.h"
#include "Sound/AcousticSoundMaterial.h"
#include "Sound/AcousticSoundMaterialUserData.h"

void UAcousticTracingBlueprintLibrary::AssignMeshAcousticMaterial(UStaticMesh* InMesh, UAcousticSoundMaterial* InMaterial)
{
	if (!InMesh || !InMaterial)
	{
		return;
	}

	UAcousticSoundMaterialUserData* UserData = InMesh->GetAssetUserData<UAcousticSoundMaterialUserData>();
	if (!UserData)
	{
		UserData = NewObject<UAcousticSoundMaterialUserData>(InMesh, NAME_None, RF_Transactional);
		InMesh->AddAssetUserData(UserData);
	}

	UserData->SoundMaterial = InMaterial;
	UserData->ReflectionFactor = FMath::Clamp(InMaterial->GetReflectionFactor(), 0.f, 1.f);
	UserData->ScatteringFactor = FMath::Clamp(InMaterial->GetScatteringFactor(), 0.f, 1.f);
	UserData->AbsorptionCoefficient = FMath::Clamp(InMaterial->GetAbsorptionCoefficient(), 0.f, 1.f);

#if WITH_EDITOR
	InMesh->Modify();
	InMesh->MarkPackageDirty();
#endif
}

void UAcousticTracingBlueprintLibrary::ClearMeshAcousticMaterial(UStaticMesh* InMesh)
{
	if (!InMesh)
	{
		return;
	}

	InMesh->RemoveUserDataOfClass(UAcousticSoundMaterialUserData::StaticClass());

#if WITH_EDITOR
	InMesh->Modify();
	InMesh->MarkPackageDirty();
#endif
}
