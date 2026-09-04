#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "AcousticTracingBlueprintLibrary.generated.h"

class UStaticMesh;
class UAcousticSoundMaterial;

// Programmatic helpers to attach the asset-level acoustic material to a static
// mesh (same effect as Details -> Advanced -> Asset User Data -> +, but callable
// from Blueprints / editor utilities).
UCLASS()
class ACOUSTICTRACING_API UAcousticTracingBlueprintLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	/** Attaches (or updates) a sound material to a static mesh asset; every instance of the mesh uses it. */
	UFUNCTION(BlueprintCallable, Category = "Acoustic Tracing")
	static void AssignMeshAcousticMaterial(UStaticMesh* InMesh, UAcousticSoundMaterial* InMaterial);

	/** Removes the acoustic material from a static mesh asset. */
	UFUNCTION(BlueprintCallable, Category = "Acoustic Tracing")
	static void ClearMeshAcousticMaterial(UStaticMesh* InMesh);
};
