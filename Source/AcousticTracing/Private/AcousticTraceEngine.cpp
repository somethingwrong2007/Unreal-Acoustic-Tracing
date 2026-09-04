#include "AcousticTraceEngine.h"

#include "Algo/Sort.h"
#include "Async/ParallelFor.h"
#include "CollisionQueryParams.h"
#include "Components/PrimitiveComponent.h"
#include "Components/StaticMeshComponent.h"
#include "GameFramework/Actor.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/Pawn.h"
#include "Materials/MaterialInterface.h"
#include "Engine/World.h"
#include "Engine/StaticMesh.h"
#include "Sound/AcousticSoundMaterialUserData.h"

namespace AcousticTraceEngineLocal
{
	// Reverb energy histogram: 10 ms bins over a 2 s tail (same grid Steam Audio
	// uses for its energy field).
	constexpr float ReverbHistogramTimeBin = 0.01f;
	constexpr float ReverbHistogramTailTime = 2.f;

	// Calibration of the absolute-energy reverb gain: the traced 1-2 bounces
	// cannot capture the full late tail, so a reference room (all rays hitting
	// reflective surfaces a few meters away) is boosted well above its raw
	// measured energy. The boost is applied in full only when the space is
	// enclosed (see EnclosureBoostDb below), so open fields and scattered
	// foliage do not pick it up.
	constexpr float ReverbGainCalibrationDb = 7.f;

	// Restart the cross-frame energy-field accumulation when the listener or the
	// sound moves more than this (cm): the old field no longer describes the
	// room, so Steam Audio starts a fresh field instead of blending stale data.
	constexpr float ReverbAccumulatorRestartDistanceCm = 150.f;
}

const TArray<FVector>& FAcousticTraceEngine::MakeUniformDirections(int32 InCount)
{
	// The directions are world-space fixed and only depend on the ray count, so
	// they never change between frames. Cache the generated set per count.
	static TArray<FVector> CachedDirections;
	static int32 CachedCount = -1;
	if (CachedCount == InCount && CachedDirections.Num() == InCount)
	{
		return CachedDirections;
	}

	CachedDirections.Reset();
	CachedDirections.Reserve(FMath::Max(InCount, 0));
	if (InCount > 0)
	{
		const float GoldenAngle = 2.39996323f; // 2*PI / golden ratio
		for (int32 i = 0; i < InCount; ++i)
		{
			const float T = static_cast<float>(i) / static_cast<float>(InCount);
			const float Inclination = FMath::Acos(1.f - 2.f * T);
			const float Azimuth = GoldenAngle * i;
			CachedDirections.Emplace(FVector(
				FMath::Sin(Inclination) * FMath::Cos(Azimuth),
				FMath::Sin(Inclination) * FMath::Sin(Azimuth),
				FMath::Cos(Inclination)).GetSafeNormal());
		}
	}
	CachedCount = InCount;
	return CachedDirections;
}

FAcousticMaterial FAcousticTraceEngine::ResolveMaterial(const FHitResult& InHit, const FAcousticTraceContext& InContext)
{
	FAcousticMaterial Material;
	Material.ReflectionFactor = InContext.FallbackReflectionFactor;
	Material.ScatteringFactor = InContext.FallbackScatteringFactor;
	Material.AbsorptionCoefficient = InContext.FallbackAbsorptionCoefficient;

	bool bCustomDataApplied = false;
	if (UPrimitiveComponent* Primitive = InHit.GetComponent())
	{
		const FCustomPrimitiveData& CustomData = Primitive->GetCustomPrimitiveData();
		const int32 StartIndex = FMath::Clamp(InContext.CustomPrimitiveDataStartFloatIndex, 0, FCustomPrimitiveData::NumCustomPrimitiveDataFloats - 3);

		// Packing matches the reference plugin: [1+scattering, reflection, absorption, unused]
		if (CustomData.Data.Num() >= StartIndex + 3)
		{
			const float PackedScattering = CustomData.Data[StartIndex];
			if (PackedScattering > 0.f)
			{
				Material.ScatteringFactor = FMath::Clamp(PackedScattering - 1.f, 0.f, 1.f);
				Material.ReflectionFactor = FMath::Clamp(CustomData.Data[StartIndex + 1], 0.f, 1.f);
				Material.AbsorptionCoefficient = FMath::Clamp(CustomData.Data[StartIndex + 2], 0.f, 1.f);
				bCustomDataApplied = true;
			}
		}
	}

	// Asset-level override: UAcousticSoundMaterialUserData attached to the
	// static mesh asset (Details -> Advanced -> Asset User Data). Every instance
	// of the mesh shares it without a per-component setup. Per-instance custom
	// data above takes priority; the asset-level values win over the fallbacks.
	if (!bCustomDataApplied)
	{
		if (UStaticMeshComponent* StaticMeshComp = Cast<UStaticMeshComponent>(InHit.GetComponent()))
		{
			if (UStaticMesh* Mesh = StaticMeshComp->GetStaticMesh())
			{
				if (const UAcousticSoundMaterialUserData* UserData = Mesh->GetAssetUserData<UAcousticSoundMaterialUserData>())
				{
					Material.ReflectionFactor = FMath::Clamp(UserData->ReflectionFactor, 0.f, 1.f);
					Material.ScatteringFactor = FMath::Clamp(UserData->ScatteringFactor, 0.f, 1.f);
					Material.AbsorptionCoefficient = FMath::Clamp(UserData->AbsorptionCoefficient, 0.f, 1.f);
				}
			}
		}
	}

	return Material;
}

int32 FAcousticTraceEngine::GetFoliagePassDepth(const FHitResult& InHit, const FAcousticTraceContext& InContext)
{
	const UPrimitiveComponent* Primitive = InHit.GetComponent();
	if (!Primitive)
	{
		return 0;
	}

	// Explicit authoring flag: the fourth float of the acoustic custom-data pack
	// [1+scattering, reflection, absorption, foliage-flag]. This works for any
	// mesh regardless of its material setup. 0.5-1.9 = single pass-through,
	// >= 2 = double pass-through.
	const FCustomPrimitiveData& CustomData = Primitive->GetCustomPrimitiveData();
	const int32 StartIndex = FMath::Clamp(InContext.CustomPrimitiveDataStartFloatIndex, 0,
		FCustomPrimitiveData::NumCustomPrimitiveDataFloats - 4);
	if (CustomData.Data.IsValidIndex(StartIndex + 3))
	{
		const float FoliageFlag = CustomData.Data[StartIndex + 3];
		if (FoliageFlag >= 2.f)
		{
			return 2;
		}
		if (FoliageFlag > 0.5f)
		{
			return 1;
		}
	}

	// Automatic detection. Two rules, both cheap and conservative:
	//   - "Two Sided Foliage" shading model: canopy/leaves, up to 2 layers.
	//   - Masked + two-sided: only LONE THIN SHEETS (fences, grilles, wire mesh)
	//     are acoustically transparent through their gaps — a probe through the
	//     surface decides whether anything solid is behind it. Thin solid walls
	//     (an iron-sheet shed) have thickness or another surface behind and keep
	//     reflecting. One-sided masked walls and translucent materials (glass)
	//     stay untouched.
	auto GetMaterialPassDepth = [&InContext, &InHit](const UMaterialInterface* Material) -> int32
	{
		if (!Material)
		{
			return 0;
		}
		if (Material->GetShadingModels().HasShadingModel(MSM_TwoSidedFoliage))
		{
			return 2;
		}
		if (InContext.bAutoDetectMaskedTransparency
			&& Material->GetBlendMode() == BLEND_Masked && Material->IsTwoSided())
		{
			// In a closed space a masked surface is a room wall (an iron-sheet
			// shed) and must keep reflecting — the enclosure estimate already
			// tells us that, no probing needed. Only in open space do we check
			// whether the masked surface is a lone thin sheet (a fence).
			if (InContext.PreviousEnclosureScale >= 0.5f)
			{
				return 0;
			}
			return IsLoneThinSheet(InHit, InContext) ? 1 : 0;
		}
		return 0;
	};

	// Face-accurate first: static meshes map the collision face index to the
	// render section, so a fence with solid metal posts only lets rays through
	// the mesh sections while the posts keep reflecting. If the face resolves to
	// a solid material it is authoritative (never mark it transparent just
	// because another slot is); when it cannot be resolved (simple collision on
	// non-static components, landscapes), fall back to slots.
	if (InHit.FaceIndex != INDEX_NONE)
	{
		if (const UStaticMeshComponent* StaticMesh = Cast<UStaticMeshComponent>(Primitive))
		{
			int32 SectionIndex = INDEX_NONE;
			if (const UMaterialInterface* FaceMaterial =
				StaticMesh->GetMaterialFromCollisionFaceIndex(InHit.FaceIndex, SectionIndex))
			{
				const int32 FaceDepth = GetMaterialPassDepth(FaceMaterial);
				return FaceDepth;
			}
		}
	}

	// Fallback: scan the primitive's material slots.
	constexpr int32 MaxMaterialSlotsToCheck = 8;
	const int32 MaterialCount = FMath::Min(Primitive->GetNumMaterials(), MaxMaterialSlotsToCheck);
	for (int32 MaterialIndex = 0; MaterialIndex < MaterialCount; ++MaterialIndex)
	{
		if (const UMaterialInterface* Material = Primitive->GetMaterial(MaterialIndex))
		{
			const int32 SlotDepth = GetMaterialPassDepth(Material);
			if (SlotDepth > 0)
			{
				return SlotDepth;
			}
		}
	}
	return 0;
}

bool FAcousticTraceEngine::IsLoneThinSheet(const FHitResult& InHit, const FAcousticTraceContext& InContext)
{
	UWorld* World = InContext.World;
	if (!World)
	{
		// No world to probe: keep the previous behavior (treat as transparent).
		return true;
	}

	const FVector SheetNormal = InHit.ImpactNormal.GetSafeNormal();
	if (SheetNormal.IsNearlyZero())
	{
		return true;
	}

	// The listener's own pawn must not count as "geometry": the drone is often
	// right next to the fence it is flying along.
	FCollisionQueryParams ProbeParams(NAME_None, InContext.bTraceComplex);
	if (APlayerController* PlayerController = World->GetFirstPlayerController())
	{
		if (const APawn* Pawn = PlayerController->GetPawn())
		{
			ProbeParams.AddIgnoredActor(Pawn);
		}
	}

	// Far-side thickness probe, through the sheet away from the listener
	// (ImpactNormal points back toward the ray origin, so the far side is along
	// -Normal). Start a couple of centimeters past the hit so a single-plane
	// fence never re-hits itself, while a box wall still has its far face
	// ahead. Deliberately do NOT ignore the hit actor: for a box wall the far
	// face belongs to the same mesh and is exactly the thickness we want to
	// measure. This only runs in open space (the enclosure estimate gates the
	// closed-space case above).
	constexpr float FarProbeDistanceCm = 60.f;
	constexpr float ProbeStartOffsetCm = 2.f;
	const FVector FarStart = InHit.ImpactPoint - SheetNormal * ProbeStartOffsetCm;
	const FVector FarEnd = FarStart - SheetNormal * FarProbeDistanceCm;
	FHitResult ProbeHit;
	if (World->LineTraceSingleByChannel(
		ProbeHit, FarStart, FarEnd,
		InContext.TraceChannel, ProbeParams))
	{
		return false; // has real thickness -> wall, keep reflecting
	}

	// No far face within the probe distance: a lone thin sheet (fence/grille),
	// pass through.
	return true;
}

float FAcousticTraceEngine::DefaultDistanceAttenuate(float InDistanceMeters)
{
	// Same logarithmic/inverse model as the reference plugin:
	// ~1.0 at short range, gentle log decay out to ~50m, then 1/d.
	constexpr float IntersectionX = 50.435253f;
	if (InDistanceMeters < 1.f)
	{
		return 1.f;
	}
	if (InDistanceMeters < IntersectionX)
	{
		return -0.25f * FMath::Loge(InDistanceMeters) + 1.f;
	}
	return 1.f / InDistanceMeters;
}

void FAcousticTraceEngine::SortAndLimitSounds(const FVector& InListenerLocation,
	const TArray<FAcousticSoundProxy>& InSounds,
	const FAcousticTraceContext& InContext,
	TArray<FAcousticSoundProxy>& OutSounds)
{
	OutSounds.Reset();
	OutSounds.Reserve(InSounds.Num());
	for (const FAcousticSoundProxy& Sound : InSounds)
	{
		OutSounds.Add(Sound);
	}
	Algo::Sort(OutSounds, [&InListenerLocation](const FAcousticSoundProxy& A, const FAcousticSoundProxy& B)
	{
		return FVector::DistSquared(A.Location, InListenerLocation) < FVector::DistSquared(B.Location, InListenerLocation);
	});
	const int32 MaxSources = FMath::Max(InContext.MaxActiveSoundSources, 0);
	if (OutSounds.Num() > MaxSources)
	{
		OutSounds.SetNum(MaxSources);
	}
}

void FAcousticTraceEngine::BuildRenderData(
	const FVector& InListenerLocation,
	const TArray<FAcousticSoundProxy>& InSounds,
	const FAcousticTraceContext& InContext,
	const TArray<FVector>& InDirections,
	const TArray<FHitResult>& InFirstHits,
	const TArray<FHitResult>& InSecondHits,
	const TArray<FHitResult>& InThirdHits,
	const TArray<FHitResult>& InFourthHits,
	const TArray<bool>* InOcclusionHits,
	TMap<uint32, FAcousticReverbAccumulator>& InOutReverbAccumulators,
	float& InOutSmoothedEnclosureScale,
	float InDeltaTime,
	TArray<FAcousticRenderData>& OutRenderData)
{
	OutRenderData.Reset();
	if (InSounds.IsEmpty())
	{
		return;
	}

	const float MaxTraceDistance = InContext.GetMaxTraceDistance();

	struct FAcousticRayHit
	{
		int32 DirectionIdx = -1;
		FVector Direction = FVector::ZeroVector;
		float Distance = 0.f;
		FVector HitPoint = FVector::ZeroVector;
		FVector HitNormal = FVector::ZeroVector;
		FAcousticMaterial Material;
		float SurfaceCoherence = 1.f;
		bool bHit = false;
		bool bSkipForReflections = false;

		bool bSecondHit = false;
		float SecondDistance = 0.f;
		FVector SecondHitPoint = FVector::ZeroVector;
		FVector SecondNormal = FVector::ZeroVector;
		FAcousticMaterial SecondMaterial;
		// Pairing rule for the second bounce: the second surface must be a real
		// front face for the incoming reflected ray (normal opposes the second
		// ray direction), and must not be acoustically transparent foliage.
		bool bSecondFacesRay = true;
		bool bSecondFoliage = false;

		bool bThirdHit = false;
		float ThirdDistance = 0.f;
		FVector ThirdHitPoint = FVector::ZeroVector;
		FVector ThirdNormal = FVector::ZeroVector;
		FAcousticMaterial ThirdMaterial;
		bool bThirdFacesRay = true;
		bool bThirdFoliage = false;

		bool bFourthHit = false;
		float FourthDistance = 0.f;
		FVector FourthHitPoint = FVector::ZeroVector;
		FVector FourthNormal = FVector::ZeroVector;
		FAcousticMaterial FourthMaterial;
		bool bFourthFacesRay = true;
		bool bFourthFoliage = false;
	};

	// Convert the pre-traced async results into shared ray records. The hits
	// depend only on the listener position and the ray directions, not on the
	// sounds, so they are evaluated once and shared by every active sound.
	const int32 RayCount = FMath::Min(InDirections.Num(), InFirstHits.Num());
	TArray<FAcousticRayHit> RayHits;
	RayHits.Reserve(RayCount);
	for (int32 RayIndex = 0; RayIndex < RayCount; ++RayIndex)
	{
		const FHitResult& FirstHit = InFirstHits[RayIndex];
		if (!FirstHit.bBlockingHit)
		{
			continue;
		}

		FAcousticRayHit RayHit;
		RayHit.DirectionIdx = RayIndex;
		RayHit.Direction = InDirections[RayIndex];
		RayHit.bHit = true;
		RayHit.Distance = FMath::Max(FirstHit.Distance, 1.f);
		RayHit.HitPoint = FirstHit.ImpactPoint;
		RayHit.HitNormal = FirstHit.ImpactNormal.GetSafeNormal();
		RayHit.Material = ResolveMaterial(FirstHit, InContext);

		// Ultra-near hits (own body/camera) -> sub-millisecond comb, skip.
		if (RayHit.Distance < 30.f)
		{
			RayHit.bSkipForReflections = true;
		}
		// Fast-moving close geometry (other drones, vehicles): skip their
		// reflections. Stationary movable architecture (doors, modular stairwell
		// kits) must still reflect — in a small enclosed compartment every surface
		// is within 2m, and skipping all of them would cull the room's echo.
		const AActor* HitActor = FirstHit.GetActor();
		if (HitActor && RayHit.Distance < 200.f)
		{
			const bool bFastMoving = HitActor->IsA<APawn>()
				|| HitActor->GetVelocity().SizeSquared() > FMath::Square(100.f); // > 1 m/s
			if (bFastMoving)
			{
				RayHit.bSkipForReflections = true;
			}
		}

		// Second bounce was traced asynchronously when the reflection depth allows it.
		if (InSecondHits.IsValidIndex(RayIndex) && InSecondHits[RayIndex].bBlockingHit)
		{
			const FHitResult& SecondHit = InSecondHits[RayIndex];
			RayHit.bSecondHit = true;
			RayHit.SecondDistance = FMath::Max(SecondHit.Distance, 1.f);
			RayHit.SecondHitPoint = SecondHit.ImpactPoint;
			RayHit.SecondNormal = SecondHit.ImpactNormal.GetSafeNormal();
			RayHit.SecondMaterial = ResolveMaterial(SecondHit, InContext);
			RayHit.bSecondFacesRay = FVector::DotProduct(
				FMath::GetReflectionVector(RayHit.Direction, RayHit.HitNormal),
				RayHit.SecondNormal) < 0.f;
			RayHit.bSecondFoliage = FAcousticTraceEngine::GetFoliagePassDepth(SecondHit, InContext) > 0;
		}

		// Third bounce (no foliage pass-through at this depth or deeper: a
		// foliage hit simply ends the chain).
		if (InThirdHits.IsValidIndex(RayIndex) && InThirdHits[RayIndex].bBlockingHit)
		{
			const FHitResult& ThirdHit = InThirdHits[RayIndex];
			RayHit.bThirdHit = true;
			RayHit.ThirdDistance = FMath::Max(ThirdHit.Distance, 1.f);
			RayHit.ThirdHitPoint = ThirdHit.ImpactPoint;
			RayHit.ThirdNormal = ThirdHit.ImpactNormal.GetSafeNormal();
			RayHit.ThirdMaterial = ResolveMaterial(ThirdHit, InContext);
			const FVector SecondRayDir = FMath::GetReflectionVector(RayHit.Direction, RayHit.HitNormal);
			const FVector ThirdRayDir = FMath::GetReflectionVector(SecondRayDir, RayHit.SecondNormal);
			RayHit.bThirdFacesRay = FVector::DotProduct(ThirdRayDir, RayHit.ThirdNormal) < 0.f;
			RayHit.bThirdFoliage = FAcousticTraceEngine::GetFoliagePassDepth(ThirdHit, InContext) > 0;
		}

		// Fourth bounce.
		if (InFourthHits.IsValidIndex(RayIndex) && InFourthHits[RayIndex].bBlockingHit)
		{
			const FHitResult& FourthHit = InFourthHits[RayIndex];
			RayHit.bFourthHit = true;
			RayHit.FourthDistance = FMath::Max(FourthHit.Distance, 1.f);
			RayHit.FourthHitPoint = FourthHit.ImpactPoint;
			RayHit.FourthNormal = FourthHit.ImpactNormal.GetSafeNormal();
			RayHit.FourthMaterial = ResolveMaterial(FourthHit, InContext);
			const FVector SecondRayDir = FMath::GetReflectionVector(RayHit.Direction, RayHit.HitNormal);
			const FVector ThirdRayDir = FMath::GetReflectionVector(SecondRayDir, RayHit.SecondNormal);
			const FVector FourthRayDir = FMath::GetReflectionVector(ThirdRayDir, RayHit.ThirdNormal);
			RayHit.bFourthFacesRay = FVector::DotProduct(FourthRayDir, RayHit.FourthNormal) < 0.f;
			RayHit.bFourthFoliage = FAcousticTraceEngine::GetFoliagePassDepth(FourthHit, InContext) > 0;
		}

		RayHits.Add(MoveTemp(RayHit));
	}

	// Enclosure fraction: a reverberant field requires the listener to be
	// surrounded by surfaces within a bounded distance — energy that misses
	// everything (or only finds distant isolated objects) escapes into open
	// space. The local enclosure radius is derived from the measured median
	// first-hit distance (mean-free-path scale), so a room full of columns is
	// still fully enclosed while an open field full of poles and trees is not.
	TArray<float> FirstHitDistances;
	FirstHitDistances.Reserve(RayHits.Num());
	for (const FAcousticRayHit& RayHit : RayHits)
	{
		if (RayHit.bHit)
		{
			FirstHitDistances.Add(RayHit.Distance);
		}
	}
	float MedianFirstHitDistance = 0.f;
	if (!FirstHitDistances.IsEmpty())
	{
		FirstHitDistances.Sort();
		MedianFirstHitDistance = FirstHitDistances[FirstHitDistances.Num() / 2];
	}
	const float EnclosureRadius = FMath::Min(
		MaxTraceDistance,
		FMath::Max(1000.f, 1.5f * MedianFirstHitDistance)); // cm

	int32 EnclosedRayCount = 0;
	for (const FAcousticRayHit& RayHit : RayHits)
	{
		if (RayHit.bHit && RayHit.Distance <= EnclosureRadius)
		{
			++EnclosedRayCount;
		}
	}
	const float EnclosureFraction = RayCount > 0
		? static_cast<float>(EnclosedRayCount) / static_cast<float>(RayCount)
		: 0.f;

	// Surface clustering: a real enclosure (walls, floor, ceiling) collects its
	// hits into a few large spatial clusters; a tree canopy or scattered poles
	// collect many small isolated clusters even when every direction hits
	// something. The cluster structure is what separates "surrounded by walls"
	// from "surrounded by foliage" when the hit rate looks similar.
	struct FSurfaceCluster
	{
		FVector Centroid = FVector::ZeroVector;
		int32 RayCount = 0;
	};

	constexpr float SurfaceClusterRadius = 250.f; // cm
	constexpr int32 LargeSurfaceMinRays = 3;

	TArray<FSurfaceCluster> SurfaceClusters;
	TArray<int32> RayClusterIndex;
	RayClusterIndex.SetNumUninitialized(RayHits.Num());
	for (int32 HitIndex = 0; HitIndex < RayHits.Num(); ++HitIndex)
	{
		FAcousticRayHit& RayHit = RayHits[HitIndex];
		if (RayHit.bSkipForReflections)
		{
			RayClusterIndex[HitIndex] = INDEX_NONE;
			continue;
		}

		const FVector& Point = RayHit.HitPoint;
		int32 BestCluster = INDEX_NONE;
		float BestDistanceSquared = FMath::Square(SurfaceClusterRadius);
		for (int32 ClusterIndex = 0; ClusterIndex < SurfaceClusters.Num(); ++ClusterIndex)
		{
			const float DistanceSquared = FVector::DistSquared(SurfaceClusters[ClusterIndex].Centroid, Point);
			if (DistanceSquared <= BestDistanceSquared)
			{
				BestDistanceSquared = DistanceSquared;
				BestCluster = ClusterIndex;
			}
		}

		if (BestCluster != INDEX_NONE)
		{
			FSurfaceCluster& Cluster = SurfaceClusters[BestCluster];
			Cluster.Centroid = (Cluster.Centroid * static_cast<float>(Cluster.RayCount) + Point)
				/ static_cast<float>(Cluster.RayCount + 1);
			++Cluster.RayCount;
			RayClusterIndex[HitIndex] = BestCluster;
		}
		else
		{
			FSurfaceCluster NewCluster;
			NewCluster.Centroid = Point;
			NewCluster.RayCount = 1;
			RayClusterIndex[HitIndex] = SurfaceClusters.Num();
			SurfaceClusters.Add(MoveTemp(NewCluster));
		}
	}

	// Surface continuity by normal: all hits on one flat surface (a wall, the
	// floor, the ceiling) share the same normal no matter how far apart they
	// land, so this clustering is scale-invariant — it recognizes a large room
	// with spread-out hits as easily as a small one, while foliage leaves keep
	// producing scattered random normals.
	struct FNormalSurfaceCluster
	{
		FVector Normal = FVector::ZeroVector;
		int32 RayCount = 0;
	};

	constexpr float NormalClusterDotThreshold = 0.93f; // ~21 degrees

	TArray<FNormalSurfaceCluster> NormalClusters;
	TArray<int32> RayNormalClusterIndex;
	RayNormalClusterIndex.SetNumUninitialized(RayHits.Num());
	for (int32 HitIndex = 0; HitIndex < RayHits.Num(); ++HitIndex)
	{
		const FAcousticRayHit& RayHit = RayHits[HitIndex];
		if (RayHit.bSkipForReflections)
		{
			RayNormalClusterIndex[HitIndex] = INDEX_NONE;
			continue;
		}

		const FVector& HitNormal = RayHit.HitNormal;
		int32 BestCluster = INDEX_NONE;
		float BestDot = NormalClusterDotThreshold;
		for (int32 ClusterIndex = 0; ClusterIndex < NormalClusters.Num(); ++ClusterIndex)
		{
			const float Dot = FVector::DotProduct(NormalClusters[ClusterIndex].Normal, HitNormal);
			if (Dot > BestDot)
			{
				BestDot = Dot;
				BestCluster = ClusterIndex;
			}
		}

		if (BestCluster != INDEX_NONE)
		{
			FNormalSurfaceCluster& Cluster = NormalClusters[BestCluster];
			Cluster.Normal = (Cluster.Normal * static_cast<float>(Cluster.RayCount) + HitNormal).GetSafeNormal();
			++Cluster.RayCount;
			RayNormalClusterIndex[HitIndex] = BestCluster;
		}
		else
		{
			FNormalSurfaceCluster NewCluster;
			NewCluster.Normal = HitNormal;
			NewCluster.RayCount = 1;
			RayNormalClusterIndex[HitIndex] = NormalClusters.Num();
			NormalClusters.Add(MoveTemp(NewCluster));
		}
	}

	// LargeSurfaceShare: fraction of hit rays that belong to coherent surfaces
	// (normal clusters of at least LargeSurfaceMinRays hits).
	int32 LargeSurfaceRays = 0;
	int32 EligibleHitCount = 0;
	int32 LargeNormalClusterCount = 0;
	for (const FNormalSurfaceCluster& Cluster : NormalClusters)
	{
		if (Cluster.RayCount >= LargeSurfaceMinRays)
		{
			LargeSurfaceRays += Cluster.RayCount;
			++LargeNormalClusterCount;
		}
	}
	for (int32 HitIndex = 0; HitIndex < RayHits.Num(); ++HitIndex)
	{
		if (RayNormalClusterIndex[HitIndex] != INDEX_NONE)
		{
			++EligibleHitCount;
		}
	}
	const float LargeSurfaceShare = EligibleHitCount > 0
		? static_cast<float>(LargeSurfaceRays) / static_cast<float>(EligibleHitCount)
		: 0.f;

	// Global scale applied to early reflections and the reverb send alike.
	// Fully enclosed spaces (high enclosure fraction) keep full strength — this
	// is what protects rooms with columns. Once the space is even partially open,
	// the scale follows the surface structure: walls keep their reflections,
	// scattered foliage/poles fade out (energy escapes through the gaps).
	// Ceiling/top coverage: a roof overhead is the strongest indoor/outdoor
	// discriminator we have — real rooms almost always have one, while open
	// ground, tree lines and pole fields do not (foliage passes through and
	// solid overhead structures are genuinely enclosure-like). Count the hits
	// found on downward-facing surfaces in the upper hemisphere; the evidence
	// scales with how much of the sky the roof actually covers, so a partial
	// eave contributes proportionally less than a full ceiling.
	int32 TopHitCount = 0;
	for (const FAcousticRayHit& RayHit : RayHits)
	{
		// A real ceiling is a horizontal surface overhead: the ray went up AND
		// the surface faces down. Just checking the ray direction would count a
		// tall wall's upper face (outdoor facade) as a roof and fake enclosure.
		if (RayHit.bHit && !RayHit.bSkipForReflections
			&& RayHit.Direction.Z > 0.3f && RayHit.HitNormal.Z < -0.3f)
		{
			++TopHitCount;
		}
	}
	// Roof coverage is measured over the upward sky, not over all rays: a small
	// eave only covers a fraction of the upper hemisphere, and that fraction is
	// what matters. Full evidence requires the roof to cover ~70% of the upward
	// rays; below 25% (a shallow eave, a sign, a branch) it does not qualify as
	// enclosure at all.
	int32 UpwardRayCount = 0;
	for (const FVector& Dir : InDirections)
	{
		if (Dir.Z > 0.3f)
		{
			++UpwardRayCount;
		}
	}
	const float RoofCoverage = UpwardRayCount > 0
		? static_cast<float>(TopHitCount) / static_cast<float>(UpwardRayCount)
		: 0.f;
	const float CeilingEvidence = FMath::Clamp((RoofCoverage - 0.25f) / 0.45f, 0.f, 1.f);

	// Coherent directional coverage: a real room confines sound from at least
	// four directions (ceiling + floor + two opposing walls), while an overhang,
	// a hillside or a row of trees covers two at most. Bin each coherent-surface
	// hit (normal cluster >= LargeSurfaceMinRays) by the surface orientation and
	// validate it against the ray direction, using the same pairing rule as the
	// ceiling test: the surface must actually face the ray for its direction to
	// count. A tall wall's upper face is not a ceiling, a sloped roof is not a
	// wall, and a roof top seen from above is not a floor.
	bool BinCovered[6] = { false, false, false, false, false, false };
	for (int32 HitIndex = 0; HitIndex < RayHits.Num(); ++HitIndex)
	{
		const FAcousticRayHit& RayHit = RayHits[HitIndex];
		if (!RayHit.bHit || RayHit.bSkipForReflections)
		{
			continue;
		}
		const int32 NormalClusterIndex = RayNormalClusterIndex[HitIndex];
		if (NormalClusterIndex == INDEX_NONE
			|| NormalClusters[NormalClusterIndex].RayCount < LargeSurfaceMinRays)
		{
			continue;
		}

		const FVector& Dir = RayHit.Direction;
		const FVector& Nrm = RayHit.HitNormal;
		if (Dir.Z > 0.3f && Nrm.Z < -0.3f)
		{
			BinCovered[4] = true; // ceiling: ray up, surface faces down
		}
		else if (Dir.Z < -0.3f && Nrm.Z > 0.3f)
		{
			BinCovered[5] = true; // floor: ray down, surface faces up
		}
		else if (FMath::Abs(Dir.Z) < 0.7f && FMath::Abs(Nrm.Z) < 0.5f)
		{
			// Wall: ray roughly horizontal, surface roughly vertical. Bin by the
			// wall normal's dominant horizontal axis (the true facing direction).
			if (FMath::Abs(Nrm.X) >= FMath::Abs(Nrm.Y))
			{
				BinCovered[Nrm.X >= 0.f ? 0 : 1] = true; // +X / -X
			}
			else
			{
				BinCovered[Nrm.Y >= 0.f ? 2 : 3] = true; // +Y / -Y
			}
		}
	}
	int32 CoveredBins = 0;
	for (int32 i = 0; i < 6; ++i)
	{
		if (BinCovered[i])
		{
			++CoveredBins;
		}
	}
	// Three bins (roof + wall + ground under an eave) is still a half-open
	// space; a real room needs four (ceiling + floor + two opposing walls).
	const float CoverageScore = FMath::Clamp(static_cast<float>(CoveredBins) - 3.f, 0.f, 1.f);

	// The spatial-occupancy view: the base hit fraction dominates, and the
	// ceiling/coverage evidence only compensates for sparse rays (large halls).
	// Partial coverage (an eave) can no longer push a half-open space to full
	// confidence.
	constexpr float EnclosureBaseFraction = 0.8f;
	constexpr float EnclosureConfidenceSpan = 0.12f;
	constexpr float CeilingEvidenceWeight = 0.2f;
	constexpr float CoverageEvidenceWeight = 0.2f;
	const float EnclosureConfidence = FMath::Clamp(
		(EnclosureFraction - EnclosureBaseFraction
			+ CeilingEvidenceWeight * CeilingEvidence
			+ CoverageEvidenceWeight * CoverageScore) / EnclosureConfidenceSpan,
		0.f, 1.f);
	// Continuous instead of a hard 1.0/0.25 switch, keeping the old single-plane
	// value: one dominant surface (open ground) stays at 0.25, a ceiling+floor
	// pair gets 0.5 (was wrongly 1.0 before), and a full room with 4+ distinct
	// surface orientations is unrestricted.
	const float MultiSurfaceFactor = FMath::Clamp(
		0.25f + 0.25f * (static_cast<float>(LargeNormalClusterCount) - 1.f),
		0.25f, 1.f);
	// A roof is a hard requirement for sustained structure: without overhead
	// coverage even a wide corner or a long facade is still open air. The
	// allowance grows quadratically with the roof's sky coverage, so a shallow
	// eave gets almost none of it and a deep roof gets most.
	const float RoofFactor = 0.35f + 0.65f * CeilingEvidence * CeilingEvidence;
	const float StructureScale = FMath::Clamp((LargeSurfaceShare - 0.2f) / 0.5f, 0.f, 1.f)
		* MultiSurfaceFactor * RoofFactor;
	// Map the confidence through an S-curve so the scale responds gently around
	// the threshold instead of linearly: transitions are softened while the
	// extremes (clearly open / clearly enclosed) stay decisive.
	const float EnclosureScaleRaw = FMath::Max(
		FMath::Lerp(StructureScale, 1.f, FMath::SmoothStep(0.f, 1.f, EnclosureConfidence)),
		0.15f);
	// Temporal transition: the raw estimate jumps at frame boundaries when the
	// metrics flip (e.g. crossing a door or leaving a roof). Ease the value
	// instead of feeding taps/reverb a step function. Entering a room ramps in
	// gently (the tail builds naturally); leaving eases out fast so open air
	// does not keep the room's signature.
	constexpr float EnclosureEaseInRate = 8.f;
	constexpr float EnclosureEaseOutRate = 25.f;
	const float EaseRate = (EnclosureScaleRaw < InOutSmoothedEnclosureScale)
		? EnclosureEaseOutRate
		: EnclosureEaseInRate;
	InOutSmoothedEnclosureScale = FMath::FInterpTo(
		InOutSmoothedEnclosureScale, EnclosureScaleRaw,
		FMath::Max(InDeltaTime, 0.f), EaseRate);
	const float EnclosureScale = FMath::Max(InOutSmoothedEnclosureScale, 0.15f);

	// Per-ray coherence penalty now follows the improved confidence instead of
	// the raw hit fraction: a large hall with sparse rays used to look "open"
	// here and got its early reflections damped even though the confidence says
	// it is enclosed. Fully enclosed -> no penalty, open -> full penalty.
	const float OpennessFactor = 1.f - EnclosureConfidence;
	for (int32 HitIndex = 0; HitIndex < RayHits.Num(); ++HitIndex)
	{
		FAcousticRayHit& RayHit = RayHits[HitIndex];
		const int32 ClusterIndex = RayClusterIndex[HitIndex];
		if (ClusterIndex == INDEX_NONE)
		{
			continue;
		}
		const int32 ClusterSize = SurfaceClusters[ClusterIndex].RayCount;
		const float ClusterCoherence = FMath::Clamp(
			static_cast<float>(ClusterSize) / static_cast<float>(LargeSurfaceMinRays),
			0.35f, 1.f);
		// 1.0 in enclosed spaces, down to ClusterCoherence in open spaces.
		RayHit.SurfaceCoherence = 1.f + (ClusterCoherence - 1.f) * OpennessFactor;
	}

	// Evaluate each sound against the shared ray hits. The per-sound math is
	// pure (all materials are already resolved into RayHits), so it runs in
	// parallel. Accumulator entries are pre-created and the output array is
	// pre-sized here so each task only touches its own slot.
	OutRenderData.SetNum(InSounds.Num());
	for (int32 SoundIndex = 0; SoundIndex < InSounds.Num(); ++SoundIndex)
	{
		InOutReverbAccumulators.FindOrAdd(InSounds[SoundIndex].AudioID);
	}
	ParallelFor(InSounds.Num(), [&](int32 SoundIndex)
	{
		const FAcousticSoundProxy& Sound = InSounds[SoundIndex];
		FAcousticRenderData& Data = OutRenderData[SoundIndex];
		Data.AudioID = Sound.AudioID;
		Data.SoundLocation = Sound.Location;
		Data.ListenerLocation = InListenerLocation;
		Data.DirectDistance = FMath::Max(FVector::Dist(Sound.Location, InListenerLocation), 1.f);
		Data.EnclosureFraction = EnclosureFraction;
		Data.CeilingEvidence = CeilingEvidence;
		Data.CoverageScore = CoverageScore;
		Data.EnclosureConfidence = EnclosureConfidence;

		// Listener-attached sounds (the drone's own audio) have a position that can
		// be 50ms+ stale by the time we trace (audio-thread gather -> game thread).
		// At speed that smears their reflections. Treat them as being AT the live
		// listener position for path computation; the DSP already plays the direct
		// tap from the engine's live emitter position.
		const FVector EffectiveSoundLocation = (Data.DirectDistance < 300.f)
			? InListenerLocation
			: Sound.Location;

		TArray<FAcousticTracedPath> Paths;
		Paths.Reserve(1 + InContext.RayCount * (InContext.MaxReflectionDepth + 1));

		// Direct path.
		FAcousticTracedPath DirectPath;
		DirectPath.AudioID = Sound.AudioID;
		DirectPath.Direction = FVector::ZeroVector;
		DirectPath.Distance = Data.DirectDistance;
		DirectPath.FirstHitDistance = Data.DirectDistance;
		DirectPath.ReflectionFactor = 1.f;
		DirectPath.Energy = 1.f;
		DirectPath.ReflectionCount = 0;
		DirectPath.VirtualSourceLocation = Sound.Location;

		// Optional direct occlusion check.
		if (InContext.bTraceOcclusion && InOcclusionHits && InOcclusionHits->IsValidIndex(SoundIndex) && (*InOcclusionHits)[SoundIndex])
		{
			DirectPath.Energy = 0.5f; // Cheap generic transmission estimate.
		}
		Paths.Add(DirectPath);

		// Reflected paths from the shared ray hits.
		// A source farther than the trace budget cannot have any reflected path
		// (every path is at least as long as the direct path), so skip the loop.
		if (Data.DirectDistance <= MaxTraceDistance)
		{
			for (const FAcousticRayHit& RayHit : RayHits)
			{
				if (!RayHit.bHit || RayHit.bSkipForReflections)
				{
					continue;
				}

				const FVector SoundDelta = EffectiveSoundLocation - RayHit.HitPoint;
				const float SoundDistance = FMath::Max(SoundDelta.Size(), 1.f);
				const FVector SoundDirection = SoundDelta / SoundDistance;
				const float DiffuseAttenuation = FMath::Max(FVector::DotProduct(RayHit.HitNormal, SoundDirection), 0.f);
				if (DiffuseAttenuation < 0.01f)
				{
					continue; // Surface faces away from the sound.
				}

				const float TotalDistance = RayHit.Distance + SoundDistance;
				if (TotalDistance > MaxTraceDistance || TotalDistance < InContext.MinReflectionDistance)
				{
					continue;
				}

				// Steam-Audio style surface model: each bounce multiplies the
				// remaining energy by (1 - absorption), on top of the material's
				// reflection factor (which scales the reflected share).
				const float FirstBounceTransmission = FMath::Max(1.f - RayHit.Material.AbsorptionCoefficient, 0.f);
				const float FirstEnergy = FMath::Clamp(
					RayHit.Material.ReflectionFactor
					* FirstBounceTransmission
					* (0.3f + 0.7f * DiffuseAttenuation)
					* (1.f - 0.5f * RayHit.Material.ScatteringFactor)
					* RayHit.SurfaceCoherence,
					0.f, 1.f);

				FAcousticTracedPath Path;
				Path.AudioID = Sound.AudioID;
				Path.DirectionIdx = RayHit.DirectionIdx;
				Path.Direction = RayHit.Direction;
				Path.Distance = TotalDistance;
				Path.FirstHitDistance = RayHit.Distance;
				Path.ReflectionFactor = RayHit.Material.ReflectionFactor * FirstBounceTransmission;
				Path.Energy = FirstEnergy;
				Path.ReflectionCount = 1;
				Path.VirtualSourceLocation = InListenerLocation + RayHit.Direction * TotalDistance;
				Paths.Add(Path);

				// Second bounce evaluation (ray already traced). The pairing rule
				// applies here too: a back-face hit (second surface facing away from
				// the reflected ray) or a foliage hit cannot reflect, so its material
				// never contributes energy.
				float SecondEnergy = 0.f;
				bool bSecondPathValid = false;
				if (RayHit.bSecondHit && RayHit.bSecondFacesRay && !RayHit.bSecondFoliage)
				{
					const FVector SecondSoundDelta = EffectiveSoundLocation - RayHit.SecondHitPoint;
					const float SecondSoundDistance = FMath::Max(SecondSoundDelta.Size(), 1.f);
					const float SecondDiffuse = FMath::Max(
						FVector::DotProduct(RayHit.SecondNormal, SecondSoundDelta / SecondSoundDistance), 0.f);

					if (SecondDiffuse >= 0.01f)
					{
						const float TotalDistance2 = RayHit.Distance + RayHit.SecondDistance + SecondSoundDistance;
						if (TotalDistance2 <= MaxTraceDistance && TotalDistance2 >= InContext.MinReflectionDistance)
						{
							const float SecondBounceTransmission = FMath::Max(1.f - RayHit.SecondMaterial.AbsorptionCoefficient, 0.f);
							SecondEnergy = FMath::Clamp(
								FirstEnergy
								* RayHit.SecondMaterial.ReflectionFactor
								* SecondBounceTransmission
								* (0.3f + 0.7f * SecondDiffuse)
								* (1.f - 0.5f * RayHit.SecondMaterial.ScatteringFactor),
								0.f, 1.f);

							FAcousticTracedPath Path2;
							Path2.AudioID = Sound.AudioID;
							Path2.DirectionIdx = RayHit.DirectionIdx;
							Path2.Direction = RayHit.Direction;
							Path2.Distance = TotalDistance2;
							Path2.FirstHitDistance = RayHit.Distance;
							Path2.ReflectionFactor = RayHit.Material.ReflectionFactor * FirstBounceTransmission;
							Path2.Energy = SecondEnergy;
							Path2.ReflectionCount = 2;
							Path2.VirtualSourceLocation = InListenerLocation + RayHit.Direction * TotalDistance2;
							Paths.Add(Path2);
							bSecondPathValid = true;
						}
					}
				}

				// Third bounce: only continues a valid second path, and skips
				// foliage/back-face hits (no pass-through at this depth).
				float ThirdEnergy = 0.f;
				bool bThirdPathValid = false;
				if (bSecondPathValid && RayHit.bThirdHit && RayHit.bThirdFacesRay && !RayHit.bThirdFoliage)
				{
					const FVector ThirdSoundDelta = EffectiveSoundLocation - RayHit.ThirdHitPoint;
					const float ThirdSoundDistance = FMath::Max(ThirdSoundDelta.Size(), 1.f);
					const float ThirdDiffuse = FMath::Max(
						FVector::DotProduct(RayHit.ThirdNormal, ThirdSoundDelta / ThirdSoundDistance), 0.f);

					if (ThirdDiffuse >= 0.01f)
					{
						const float TotalDistance3 = RayHit.Distance + RayHit.SecondDistance + RayHit.ThirdDistance + ThirdSoundDistance;
						if (TotalDistance3 <= MaxTraceDistance && TotalDistance3 >= InContext.MinReflectionDistance)
						{
							const float ThirdBounceTransmission = FMath::Max(1.f - RayHit.ThirdMaterial.AbsorptionCoefficient, 0.f);
							ThirdEnergy = FMath::Clamp(
								SecondEnergy
								* RayHit.ThirdMaterial.ReflectionFactor
								* ThirdBounceTransmission
								* (0.3f + 0.7f * ThirdDiffuse)
								* (1.f - 0.5f * RayHit.ThirdMaterial.ScatteringFactor),
								0.f, 1.f);

							FAcousticTracedPath Path3;
							Path3.AudioID = Sound.AudioID;
							Path3.DirectionIdx = RayHit.DirectionIdx;
							Path3.Direction = RayHit.Direction;
							Path3.Distance = TotalDistance3;
							Path3.FirstHitDistance = RayHit.Distance;
							Path3.ReflectionFactor = RayHit.Material.ReflectionFactor * FirstBounceTransmission;
							Path3.Energy = ThirdEnergy;
							Path3.ReflectionCount = 3;
							Path3.VirtualSourceLocation = InListenerLocation + RayHit.Direction * TotalDistance3;
							Paths.Add(Path3);
							bThirdPathValid = true;
						}
					}
				}

				// Fourth bounce.
				if (bThirdPathValid && RayHit.bFourthHit && RayHit.bFourthFacesRay && !RayHit.bFourthFoliage)
				{
					const FVector FourthSoundDelta = EffectiveSoundLocation - RayHit.FourthHitPoint;
					const float FourthSoundDistance = FMath::Max(FourthSoundDelta.Size(), 1.f);
					const float FourthDiffuse = FMath::Max(
						FVector::DotProduct(RayHit.FourthNormal, FourthSoundDelta / FourthSoundDistance), 0.f);

					if (FourthDiffuse >= 0.01f)
					{
						const float TotalDistance4 = RayHit.Distance + RayHit.SecondDistance + RayHit.ThirdDistance + RayHit.FourthDistance + FourthSoundDistance;
						if (TotalDistance4 <= MaxTraceDistance && TotalDistance4 >= InContext.MinReflectionDistance)
						{
							const float FourthBounceTransmission = FMath::Max(1.f - RayHit.FourthMaterial.AbsorptionCoefficient, 0.f);
							const float FourthEnergy = FMath::Clamp(
								ThirdEnergy
								* RayHit.FourthMaterial.ReflectionFactor
								* FourthBounceTransmission
								* (0.3f + 0.7f * FourthDiffuse)
								* (1.f - 0.5f * RayHit.FourthMaterial.ScatteringFactor),
								0.f, 1.f);

							FAcousticTracedPath Path4;
							Path4.AudioID = Sound.AudioID;
							Path4.DirectionIdx = RayHit.DirectionIdx;
							Path4.Direction = RayHit.Direction;
							Path4.Distance = TotalDistance4;
							Path4.FirstHitDistance = RayHit.Distance;
							Path4.ReflectionFactor = RayHit.Material.ReflectionFactor * FirstBounceTransmission;
							Path4.Energy = FourthEnergy;
							Path4.ReflectionCount = 4;
							Path4.VirtualSourceLocation = InListenerLocation + RayHit.Direction * TotalDistance4;
							Paths.Add(Path4);
						}
					}
				}
			}
		}

		if (FAcousticReverbAccumulator* Accumulator = InOutReverbAccumulators.Find(Sound.AudioID))
		{
			ParameterizeSound(Sound, InListenerLocation, InDirections, InContext, Paths, EnclosureScale, *Accumulator, Data);
		}
	}, InSounds.Num() < 3);
}

void FAcousticTraceEngine::ParameterizeSound(const FAcousticSoundProxy& InSound,
	const FVector& InListenerLocation,
	const TArray<FVector>& InDirections,
	const FAcousticTraceContext& InContext,
	const TArray<FAcousticTracedPath>& InPaths,
	float InEnclosureScale,
	FAcousticReverbAccumulator& InOutAccumulator,
	FAcousticRenderData& OutData)
{
	OutData.AudioID = InSound.AudioID;
	OutData.EnclosureScale = InEnclosureScale;

	// Early-reflection clustering (direction-based, mirrors the reference's cluster logic).
	TArray<FReflectionCluster> Clusters;
	const float DotThreshold = FMath::Cos(FMath::DegreesToRadians(12.f));
	for (const FAcousticTracedPath& Path : InPaths)
	{
		if (Path.ReflectionCount == 0 || Path.DirectionIdx < 0 || Path.DirectionIdx >= InDirections.Num())
		{
			continue;
		}

		const FVector Direction = InDirections[Path.DirectionIdx];
		bool bMerged = false;
		for (FReflectionCluster& Cluster : Clusters)
		{
			if (FVector::DotProduct(Cluster.Direction, Direction) > DotThreshold)
			{
				Cluster.Energy += Path.Energy;
				Cluster.Distance = FMath::Max(Cluster.Distance, Path.Distance);
				bMerged = true;
				break;
			}
		}
		if (!bMerged)
		{
			FReflectionCluster NewCluster;
			NewCluster.DirectionIdx = Path.DirectionIdx;
			NewCluster.Direction = Direction;
			NewCluster.Energy = Path.Energy;
			NewCluster.Distance = Path.Distance;
			Clusters.Add(NewCluster);
		}
	}

	Algo::Sort(Clusters, [](const FReflectionCluster& A, const FReflectionCluster& B)
	{
		return A.Energy > B.Energy;
	});
	// Drop clusters that are too weak to be audible; they only add noise floor.
	Clusters.RemoveAll([&InContext](const FReflectionCluster& Cluster)
	{
		return Cluster.Energy < InContext.MinReflectionVolume;
	});
	if (Clusters.Num() > InContext.EarlyReflectionMaxCount)
	{
		Clusters.SetNum(InContext.EarlyReflectionMaxCount);
	}

	// Keep the total early-reflection energy from exceeding the direct sound.
	float TotalEarlyEnergy = 0.f;
	for (const FReflectionCluster& Cluster : Clusters)
	{
		TotalEarlyEnergy += Cluster.Energy;
	}
	const float EarlyScale = TotalEarlyEnergy > 1.f ? 1.f / TotalEarlyEnergy : 1.f;

	// Build taps.
	FAcousticSynthTap DirectTap;
	DirectTap.AudioID = InSound.AudioID;
	DirectTap.VirtualSourceLocation = InSound.Location;
	DirectTap.Volume = 1.f;
	DirectTap.Distance = OutData.DirectDistance;
	DirectTap.DirectionIdx = -1;
	DirectTap.ReflectionCount = 0;
	DirectTap.bIsDirect = true;
	OutData.Taps.Add(DirectTap);

	for (const FReflectionCluster& Cluster : Clusters)
	{
		FAcousticSynthTap Tap;
		Tap.AudioID = InSound.AudioID;
		Tap.VirtualSourceLocation = InListenerLocation + Cluster.Direction * Cluster.Distance;
		Tap.Volume = Cluster.Energy * EarlyScale;
		Tap.Distance = Cluster.Distance;
		Tap.DirectionIdx = Cluster.DirectionIdx;
		Tap.ReflectionCount = 1;
		Tap.bIsDirect = false;
		OutData.Taps.Add(Tap);
	}

	// Physics-based spatial scaling: reflections are only strongly perceived when
	// they arrive from all around the listener. When the hits all come from one
	// direction (e.g., flying close to the ground in open space), the single
	// surface produces a short-delay comb on the broadband motor sound — that
	// "boxy / small room" coloration without an actual room. Use the hit-direction
	// centroid to scale reflection taps: surrounded -> full, single direction -> weak.
	FVector HitDirectionSum = FVector::ZeroVector;
	int32 ReflectedPathCount = 0;
	for (const FAcousticTracedPath& Path : InPaths)
	{
		if (Path.ReflectionCount == 1)
		{
			HitDirectionSum += Path.Direction;
			++ReflectedPathCount;
		}
	}
	float SpatialReflectionScale = 1.f;
	if (ReflectedPathCount > 0)
	{
		const float CentroidMagnitude = (HitDirectionSum / static_cast<float>(ReflectedPathCount)).Size();
		// Near-ground / open-space cases are dominated by hits from one direction
		// (e.g. only the floor); keep them strongly suppressed. The floor was
		// lowered so a single dominant surface (ground echo) stays quiet even
		// when the reflection volume cap no longer compresses the mix.
		SpatialReflectionScale = FMath::Clamp(1.f - 2.5f * CentroidMagnitude, 0.03f, 1.f);
	}
	for (FAcousticSynthTap& Tap : OutData.Taps)
	{
		if (!Tap.bIsDirect)
		{
			Tap.Volume *= SpatialReflectionScale * InEnclosureScale;
		}
	}

	// Reverb estimate.
	EstimateReverb(InPaths, InContext, InEnclosureScale,
		InListenerLocation, InSound.Location,
		InOutAccumulator, OutData.RT60, OutData.ReverbGain);

	const float DirectDistance = OutData.DirectDistance;
	// Operate on the sound's own attenuation exactly like the reference plugin:
	// the direct tap stays at 1.0 (the engine applies the direct distance attenuation
	// to the whole source output), while reflections are scaled by the reference's
	// logarithmic/inverse distance curve RELATIVE to the direct distance. This makes
	// short-path reflections strong (close walls/floors) and long paths decay fast
	// (a ground echo from 20m altitude travels 40m and must be much quieter) — the
	// engine's own curve alone falls off too slowly for those long paths.
	const float DirectAttenuation = FMath::Max(DefaultDistanceAttenuate(DirectDistance / 100.f), 1e-4f);
	for (FAcousticSynthTap& Tap : OutData.Taps)
	{
		if (Tap.bIsDirect)
		{
			continue;
		}
		const float PathAttenuation = DefaultDistanceAttenuate(Tap.Distance / 100.f);
		Tap.Volume *= PathAttenuation / DirectAttenuation;
	}

	for (FAcousticSynthTap& Tap : OutData.Taps)
	{
		Tap.Volume = FMath::Clamp(Tap.Volume, 0.f, 4.f);
	}

	// Reflections are bounded by ReflectionVolumeCap (default 0.75); the direct tap
	// always stays at the engine-attenuated level and is never scaled down.
	float ReflectionVolume = 0.f;
	for (const FAcousticSynthTap& Tap : OutData.Taps)
	{
		if (!Tap.bIsDirect)
		{
			ReflectionVolume += Tap.Volume;
		}
	}
	if (ReflectionVolume > InContext.ReflectionVolumeCap)
	{
		const float ReflectionScale = InContext.ReflectionVolumeCap / ReflectionVolume;
		for (FAcousticSynthTap& Tap : OutData.Taps)
		{
			if (!Tap.bIsDirect)
			{
				Tap.Volume *= ReflectionScale;
			}
		}
	}
}

void FAcousticTraceEngine::EstimateReverb(const TArray<FAcousticTracedPath>& InPaths,
	const FAcousticTraceContext& InContext,
	float InEnclosureScale,
	const FVector& InListenerLocation,
	const FVector& InSoundLocation,
	FAcousticReverbAccumulator& InOutAccumulator,
	float& OutRT60,
	float& OutReverbGainDb)
{
	using namespace AcousticTraceEngineLocal;

	OutRT60 = 0.f;
	OutReverbGainDb = -60.f;

	const int32 NumBins = static_cast<int32>(ReverbHistogramTailTime / ReverbHistogramTimeBin);

	// Per-frame energy histogram and room statistics. The direct path is
	// excluded: it is rendered separately and would flatten the decay curve.
	// Reflected bins carry the same relative path attenuation used for the early
	// taps, so the histogram energy is directly comparable to the direct field.
	TArray<float> Histogram;
	Histogram.SetNumZeroed(NumBins);

	float DirectAttenuation = 1.f;
	TArray<float> FirstHitDistances;
	float EnergyWeightedReflection = 0.f;
	float ReflectionEnergySum = 0.f;
	FVector HitDirectionSum = FVector::ZeroVector;
	int32 HitCount = 0;
	int32 ReflectedPathCount = 0;

	for (const FAcousticTracedPath& Path : InPaths)
	{
		if (Path.ReflectionCount == 0)
		{
			DirectAttenuation = FMath::Max(DefaultDistanceAttenuate(Path.Distance / 100.f), 1e-4f);
			continue;
		}

		const float Delay = Path.Distance / InContext.SoundSpeed;
		const int32 BinIndex = FMath::Clamp(static_cast<int32>(Delay / ReverbHistogramTimeBin), 0, NumBins - 1);
		const float PathAttenuation = DefaultDistanceAttenuate(Path.Distance / 100.f);
		Histogram[BinIndex] += Path.Energy * (PathAttenuation / DirectAttenuation);

		if (Path.ReflectionCount == 1)
		{
			FirstHitDistances.Add(Path.FirstHitDistance);
			EnergyWeightedReflection += Path.Energy * Path.ReflectionFactor;
			ReflectionEnergySum += Path.Energy;
			HitDirectionSum += Path.Direction;
			++HitCount;
		}
		++ReflectedPathCount;
	}

	// Nothing reflected (or everything absorbed): no reverberant field.
	if (ReflectedPathCount == 0 || ReflectionEnergySum < 1e-4f)
	{
		InOutAccumulator.Reset(NumBins);
		return;
	}

	FirstHitDistances.Sort();
	const float MedianFirstHitDistanceCm = FirstHitDistances[FirstHitDistances.Num() / 2];

	// Spatial guard: a single dominant plane (e.g. the ground in open space)
	// must not fake a room. Relaxed compared with the old hard gate — the
	// absolute energy below now does most of the open-vs-enclosed work.
	const FVector HitDirectionCentroid = HitDirectionSum / static_cast<float>(HitCount);
	if (HitDirectionCentroid.Size() > 0.55f)
	{
		InOutAccumulator.Reset(NumBins);
		return;
	}

	// Open environments cannot sustain a reverberant field: energy escapes
	// through the directions that miss or only reach distant isolated objects.
	// Scale the send by the measured enclosure fraction.
	const float ReverbScaleDb = 20.f * FMath::LogX(10.f, FMath::Max(InEnclosureScale, 1e-3f));

	// Cross-frame sliding average (Steam Audio's energy-field accumulation):
	// restart when the listener or the sound moves out of the old field,
	// otherwise blend the new frame into the running average.
	// Room-transition fast path: leaving a building collapses the per-frame
	// reflected energy far below the accumulated field (typically 10-20x). A
	// plain blend would smear the old room's tail into the open field for
	// several frames, so restart immediately when the new frame carries less
	// than ~30% of the accumulated energy -- a drop too large for ray noise.
	float FrameTotalEnergy = 0.f;
	for (const float Bin : Histogram)
	{
		FrameTotalEnergy += Bin;
	}
	bool bCollapsed = false;
	if (InOutAccumulator.bValid && InOutAccumulator.NumFrames >= 2)
	{
		float AccumulatedTotal = 0.f;
		for (const float Bin : InOutAccumulator.Histogram)
		{
			AccumulatedTotal += Bin;
		}
		// Energy collapse (leaving a room) or surge (a transient such as a
		// gunshot firing into the previous shot's quiet tail): both mean the
		// accumulated field no longer describes this frame. Restart so the
		// estimate follows the sound instantly instead of being averaged away.
		if (AccumulatedTotal > 1e-3f
			&& (FrameTotalEnergy < 0.3f * AccumulatedTotal || FrameTotalEnergy > 4.f * AccumulatedTotal))
		{
			InOutAccumulator.Restart(Histogram, InListenerLocation, InSoundLocation);
			bCollapsed = true;
		}
	}
	if (!bCollapsed && InOutAccumulator.ShouldRestart(InListenerLocation, InSoundLocation, ReverbAccumulatorRestartDistanceCm))
	{
		InOutAccumulator.Restart(Histogram, InListenerLocation, InSoundLocation);
	}
	else if (!bCollapsed)
	{
		InOutAccumulator.Accumulate(Histogram, InListenerLocation, InSoundLocation);
	}

	const TArray<float>& AccumulatedHistogram = InOutAccumulator.Histogram;

	// Absolute-energy reverb gain (Steam Audio's "room" approach): the send
	// follows the total reflected energy captured per ray. Open fields catch
	// only a few escaped-ray hits, so their gain lands far below enclosed rooms
	// without a hard open/closed classification.
	float TotalHistogramEnergy = 0.f;
	for (const float BinEnergy : AccumulatedHistogram)
	{
		TotalHistogramEnergy += BinEnergy;
	}
	const float AbsoluteEnergyPerRay = TotalHistogramEnergy / static_cast<float>(FMath::Max(InContext.RayCount, 1));
	if (AbsoluteEnergyPerRay < 1e-4f)
	{
		InOutAccumulator.Reset(NumBins);
		return;
	}
	// The calibration boost is fully applied in enclosed spaces (EnclosureScale
	// ~ 1) and fades out as the space opens up, so outdoor reflections stay at
	// the low level the absolute energy already gives them.
	const float EnclosureBoostDb = ReverbGainCalibrationDb * FMath::Max(InEnclosureScale, 0.f);
	OutReverbGainDb = FMath::Clamp(
		10.f * FMath::LogX(10.f, AbsoluteEnergyPerRay) + EnclosureBoostDb + ReverbScaleDb,
		-30.f, 0.f);

	// RT60 from the accumulated energy decay curve. Steam Audio fits the EDC
	// between -5 dB and -25 dB (log10 -0.5..-2.5) and takes RT60 = -6 / slope.
	TArray<float> EDC;
	EDC.SetNumUninitialized(NumBins);
	float RemainingEnergy = 0.f;
	for (int32 i = NumBins - 1; i >= 0; --i)
	{
		RemainingEnergy += AccumulatedHistogram[i];
		EDC[i] = RemainingEnergy;
	}

	const float EDC0 = FMath::Max(EDC[0], 1e-6f);
	constexpr float FitMinLog = -2.5f; // -25 dB
	constexpr float FitMaxLog = -0.5f; // -5 dB
	float SumX = 0.f, SumY = 0.f, SumXY = 0.f, SumXX = 0.f;
	int32 FitCount = 0;
	for (int32 i = 1; i < NumBins; ++i)
	{
		const float Y = FMath::LogX(10.f, EDC[i] / EDC0);
		if (Y >= FitMinLog && Y <= FitMaxLog)
		{
			const float X = i * ReverbHistogramTimeBin;
			SumX += X;
			SumY += Y;
			SumXY += X * Y;
			SumXX += X * X;
			++FitCount;
		}
	}

	if (FitCount >= 5)
	{
		const float MeanX = SumX / FitCount;
		const float MeanY = SumY / FitCount;
		const float Denominator = SumXX - FitCount * MeanX * MeanX;
		if (FMath::Abs(Denominator) > 1e-6f)
		{
			const float Slope = (SumXY - FitCount * MeanX * MeanY) / Denominator;
			if (Slope < 0.f)
			{
				OutRT60 = FMath::Clamp(-6.f / Slope, 0.05f, 10.f);
				return;
			}
		}
	}

	// No clear measured decay within the 2 s histogram (a long tail that never
	// drops 25 dB, typical of large halls): fall back to the Sabine room model
	// from the measured mean free path and average surface absorption.
	const float MedianFirstHitDistance = MedianFirstHitDistanceCm / 100.f; // meters
	const float AverageReflection = FMath::Clamp(EnergyWeightedReflection / ReflectionEnergySum, 0.f, 0.98f);
	const float AverageAbsorption = FMath::Max(1.f - AverageReflection, 0.01f);
	OutRT60 = FMath::Clamp(0.161f * MedianFirstHitDistance / (4.f * AverageAbsorption), 0.05f, 10.f);
}
