#include "AcousticTracingWorldSubsystem.h"

#include "ActiveSound.h"
#include "Audio.h"
#include "AudioDevice.h"
#include "CollisionQueryParams.h"
#include "DrawDebugHelpers.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "AcousticTracingLog.h"
#include "AcousticTraceEngine.h"
#include "AcousticTracing.h"
#include "AcousticTracingSettings.h"
#include "Containers/Set.h"
#include "GameFramework/PlayerController.h"
#include "Sound/AcousticSourceDataOverride.h"
#include "Stats/Stats.h"

namespace
{
	constexpr uint32 AsyncBatchFirstBounce = 1;
	constexpr uint32 AsyncBatchComplexRetry = 2;
	constexpr uint32 AsyncBatchSecondBounce = 3;
	constexpr uint32 AsyncBatchOcclusion = 4;
	constexpr uint32 AsyncBatchFoliagePass = 5;
	constexpr uint32 AsyncBatchThirdBounce = 6;
	constexpr uint32 AsyncBatchFourthBounce = 7;

	constexpr uint32 MakeAsyncUserData(uint32 InBatch, uint32 InIndex)
	{
		return (InBatch << 24) | (InIndex & 0x00FFFFFFu);
	}

	constexpr uint32 AsyncUserDataBatch(uint32 InUserData)
	{
		return InUserData >> 24;
	}

	constexpr uint32 AsyncUserDataIndex(uint32 InUserData)
	{
		return InUserData & 0x00FFFFFFu;
	}
}

// One in-flight async trace batch. The pipeline is serial: stage 1 submits the
// first-bounce rays (plus occlusion tests), and once those results arrive a
// stage 2 batch is submitted for complex-collision retries and/or second
// bounces. Render data is produced when every submitted stage has been received.
struct FAcousticAsyncFrame
{
	double SubmittedTime = 0.0;
	FVector ListenerLocation = FVector::ZeroVector;
	TArray<FAcousticSoundProxy> Sounds;
	FAcousticTraceContext Context;
	TArray<FVector> Directions;

	// Query params are snapshotted at submission time so stage 2 can reuse the
	// same ignored-actor list without keeping raw actor pointers alive.
	FCollisionQueryParams FirstBounceParams;
	FCollisionQueryParams SimpleRetryParams;
	FCollisionQueryParams ComplexRetryParams;

	// Stage 1: first bounce, one query per ray.
	int32 FirstPending = 0;
	int32 FirstReceived = 0;
	TArray<FHitResult> FirstHits;
	TArray<bool> FirstHitReceived;

	// Stage 1: optional direct-occlusion hit tests (one per sound).
	int32 OcclusionPending = 0;
	int32 OcclusionReceived = 0;
	TArray<bool> OcclusionHit;
	TArray<bool> OcclusionHitReceived;

	// Stage 2: collision-mode retry for stage-1 misses. Rays that missed the
	// configured mode are re-traced with the other one (simple <-> complex), so
	// geometry that only has one collision representation still produces hits.
	// Results overwrite FirstHits.
	bool bComplexRetrySubmitted = false;
	int32 ComplexPending = 0;
	int32 ComplexReceived = 0;
	TArray<int32> ComplexRayIndices;

	// Stage 2: second bounce, one query per eligible first hit.
	bool bSecondBounceSubmitted = false;
	int32 SecondPending = 0;
	int32 SecondReceived = 0;
	TArray<int32> SecondRayIndices;
	TArray<FHitResult> SecondHits;

	// Stage 2: foliage pass-through. Surfaces with the Two Sided Foliage shading
	// model are acoustically transparent: the ray continues behind the leaf and
	// the new result replaces the foliage hit (or becomes a miss when there is
	// nothing behind).
	bool bFoliagePassSubmitted = false;
	int32 FoliagePassPending = 0;
	int32 FoliagePassReceived = 0;
	TArray<int32> FoliagePassRayIndices;
	TArray<float> FoliagePassBaseDistance;
	TArray<int8> FoliagePassesUsed;

	// Stage 3: third bounce. Deeper bounces do not run the foliage pass-through:
	// a foliage hit simply ends the chain (no reflection, no extra trace).
	bool bThirdBounceSubmitted = false;
	int32 ThirdPending = 0;
	int32 ThirdReceived = 0;
	TArray<int32> ThirdRayIndices;
	TArray<FHitResult> ThirdHits;

	// Stage 4: fourth bounce.
	bool bFourthBounceSubmitted = false;
	int32 FourthPending = 0;
	int32 FourthReceived = 0;
	TArray<int32> FourthRayIndices;
	TArray<FHitResult> FourthHits;

	bool IsStage1Complete() const
	{
		return FirstReceived >= FirstPending && OcclusionReceived >= OcclusionPending;
	}

	bool IsStage2Complete() const
	{
		if (bComplexRetrySubmitted && ComplexReceived < ComplexPending)
		{
			return false;
		}
		if (bSecondBounceSubmitted && SecondReceived < SecondPending)
		{
			return false;
		}
		if (bFoliagePassSubmitted && FoliagePassReceived < FoliagePassPending)
		{
			return false;
		}
		return true;
	}

	bool IsStage3Complete() const
	{
		return !bThirdBounceSubmitted || ThirdReceived >= ThirdPending;
	}

	bool IsStage4Complete() const
	{
		return !bFourthBounceSubmitted || FourthReceived >= FourthPending;
	}

	bool IsComplete() const
	{
		return IsStage1Complete() && IsStage2Complete()
			&& IsStage3Complete() && IsStage4Complete();
	}

	bool NeedsAnotherFoliagePass() const
	{
		for (int32 RayIndex = 0; RayIndex < FirstHits.Num(); ++RayIndex)
		{
			const FHitResult& Hit = FirstHits[RayIndex];
			if (!Hit.bBlockingHit)
			{
				continue;
			}
			const int32 MaxDepth = FAcousticTraceEngine::GetFoliagePassDepth(Hit, Context);
			if (MaxDepth > 0 && FoliagePassesUsed.IsValidIndex(RayIndex) && FoliagePassesUsed[RayIndex] < MaxDepth)
			{
				return true;
			}
		}
		return false;
	}
};

// Declared in the header so UHT does not emit it in the generated .cpp where
// FAcousticAsyncFrame would be incomplete (C4150).
UAcousticTracingWorldSubsystem::UAcousticTracingWorldSubsystem()
{
}

UAcousticTracingWorldSubsystem::~UAcousticTracingWorldSubsystem()
{
}

// Required because the class holds a TUniquePtr to a forward-declared type:
// without this constructor UHT would emit it in the generated .cpp where
// FAcousticAsyncFrame is incomplete (C4150). It is only used by the GC
// vtable-helper path and is never called during normal gameplay.
UAcousticTracingWorldSubsystem::UAcousticTracingWorldSubsystem(FVTableHelper& Helper)
	: Super(Helper)
{
}

void UAcousticTracingWorldSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
}

void UAcousticTracingWorldSubsystem::Deinitialize()
{
	PendingAsyncFrame.Reset();
	CachedSourceDataOverride = nullptr;
	Super::Deinitialize();
}

TStatId UAcousticTracingWorldSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UAcousticTracingWorldSubsystem, STATGROUP_Tickables);
}

void UAcousticTracingWorldSubsystem::Tick(float DeltaTime)
{
	const bool bTracingEnabled = AcousticTracing::IsTracingEnabled();
	if (bTracingEnabled != bWasTracingEnabled)
	{
		UE_LOG(LogAcousticTracing, Warning,
			TEXT("Acoustic tracing %s (console override or project setting)."),
			bTracingEnabled ? TEXT("ENABLED") : TEXT("DISABLED"));
	}
	if (!bTracingEnabled)
	{
		// Master switch off: clear the last render state once so reflections and
		// reverb don't ring forever from stale data, then stay idle.
		if (bWasTracingEnabled)
		{
			bWasTracingEnabled = false;
			ClearRenderData();
		}
		return;
	}
	bWasTracingEnabled = true;

	// Refresh the active sound list at 25 Hz (matching the trace rate). The
	// gather runs on the audio thread (it must touch FAudioDevice state) and
	// results land on the game thread; the predictive tracer derives velocity
	// from these positions.
	const double Now = FPlatformTime::Seconds();
	if (Now - LastActiveSoundUpdateTime >= 0.04)
	{
		LastActiveSoundUpdateTime = Now;
		UpdateActiveSounds();
	}

	RunTracePass(DeltaTime);

	if (AcousticTracing::IsDebugVisualizationEnabled())
	{
		DrawDebugVisualization();
	}
}

void UAcousticTracingWorldSubsystem::UpdateActiveSounds()
{
	FAudioThread::RunCommandOnAudioThread([this]()
	{
		FAudioDeviceHandle AudioDeviceHandle = GEngine->GetActiveAudioDevice();
		FAudioDevice* AudioDevice = AudioDeviceHandle.GetAudioDevice();
		if (!AudioDevice)
		{
			return;
		}

		const TArray<FActiveSound*> ActiveSounds = AudioDevice->GetActiveSounds();

		TArray<FAcousticSoundProxy> NewProxies;
		NewProxies.Reserve(ActiveSounds.Num());
		for (const FActiveSound* ActiveSound : ActiveSounds)
		{
			if (!ActiveSound->bHasAttenuationSettings)
			{
				continue;
			}
			if (ActiveSound->AttenuationSettings.SpatializationAlgorithm != SPATIALIZATION_HRTF)
			{
				continue;
			}
			if (!ActiveSound->AttenuationSettings.bEnableSourceDataOverride)
			{
				continue;
			}

			FAcousticSoundProxy Proxy;
			Proxy.Location = ActiveSound->Transform.GetLocation();
			Proxy.AudioID = ActiveSound->GetPlayOrder();
			Proxy.AttenuationSettings = MakeShared<FSoundAttenuationSettings, ESPMode::ThreadSafe>(ActiveSound->AttenuationSettings);
			NewProxies.Add(MoveTemp(Proxy));
		}

		FScopeLock Lock(&ProxyMutex);
		ActiveSoundProxies = MoveTemp(NewProxies);
	});
}

void UAcousticTracingWorldSubsystem::RunTracePass(float InDeltaTime)
{
	const double Now = FPlatformTime::Seconds();
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	FVector ListenerLocation = FVector::ZeroVector;
	FVector ListenerFront = FVector::ZeroVector;
	FVector ListenerRight = FVector::ZeroVector;
	if (!GetListenerPosition(ListenerLocation, ListenerFront, ListenerRight))
	{
		if (AcousticTracing::IsDebugVisualizationEnabled() && Now - LastDebugLogTime >= 1.0)
		{
			LastDebugLogTime = Now;
			UE_LOG(LogAcousticTracing, Warning, TEXT("[Debug] No audio listener found (first player controller missing)."));
		}
		return;
	}

	// Nothing to trace when no qualifying sounds are active: bail before the
	// listener-body traversal and context build (runs at the trace rate).
	TArray<FAcousticSoundProxy> Proxies;
	{
		FScopeLock Lock(&ProxyMutex);
		Proxies = ActiveSoundProxies;
	}
	if (Proxies.IsEmpty())
	{
		return;
	}

	TArray<AActor*> IgnoredActors;
	if (APlayerController* PlayerController = World->GetFirstPlayerController())
	{
		// Exclude the listener's own body from the trace, exactly like the reference
		// plugin's hardware TLAS effectively did (drone meshes don't cast RT rays).
		// With CPU collision the rays would otherwise hit the drone's frame and the
		// spinning propellers, producing short, jittering "reflections" -> buzzing.
		TArray<AActor*> ActorsToVisit;
		if (APawn* Pawn = PlayerController->GetPawn())
		{
			ActorsToVisit.Add(Pawn);
		}
		TSet<AActor*> Visited;
		while (ActorsToVisit.Num() > 0)
		{
			AActor* Actor = ActorsToVisit.Pop(EAllowShrinking::No);
			if (!Actor || Visited.Contains(Actor))
			{
				continue;
			}
			Visited.Add(Actor);
			IgnoredActors.Add(Actor);

			TArray<AActor*> AttachedActors;
			Actor->GetAttachedActors(AttachedActors, false);
			ActorsToVisit.Append(AttachedActors);
		}
	}

	const UAcousticTracingSettings* Settings = GetDefault<UAcousticTracingSettings>();
	if (!Settings)
	{
		return;
	}

	FAcousticTraceContext Context;
	Context.World = GetWorld();
	Context.PreviousEnclosureScale = SmoothedEnclosureScale;
	Context.SoundSpeed = AcousticTracing::GetSoundSpeed();
	Context.MaxTraceTime = AcousticTracing::GetMaxTraceTime();
	Context.RayCount = AcousticTracing::GetRayCount();
	Context.MaxReflectionDepth = AcousticTracing::GetMaxReflectionDepth();
	Context.MaxActiveSoundSources = AcousticTracing::GetMaxActiveSoundSources();
	Context.EarlyReflectionMaxCount = Settings->EarlyReflectionMaxCount;
	Context.TraceChannel = Settings->TraceChannel;
	Context.bTraceComplex = Settings->bTraceComplex;
	Context.bTraceOcclusion = Settings->bTraceOcclusion;
	Context.bAutoDetectMaskedTransparency = Settings->bAutoDetectMaskedTransparency;
	Context.FallbackReflectionFactor = Settings->FallbackReflectionFactor;
	Context.FallbackScatteringFactor = Settings->FallbackScatteringFactor;
	Context.FallbackAbsorptionCoefficient = Settings->FallbackAbsorptionCoefficient;
	Context.MinReflectionDistance = Settings->MinReflectionDistance;
	Context.MinReflectionVolume = Settings->MinReflectionVolume;
	Context.ReflectionVolumeCap = Settings->ReflectionVolumeCap;
	Context.CustomPrimitiveDataStartFloatIndex = Settings->CustomPrimitiveDataStartFloatIndex;

	// Sort & limit once: the async ray submission and the render pass must both
	// use this order so the occlusion results line up with the sounds.
	TArray<FAcousticSoundProxy> SortedSounds;
	FAcousticTraceEngine::SortAndLimitSounds(ListenerLocation, Proxies, Context, SortedSounds);
	if (SortedSounds.IsEmpty())
	{
		PendingAsyncFrame.Reset();
		LatestRenderData.Reset();
		return;
	}

	// Safety net: if a batch never completes (e.g. world tick is interrupted or
	// paused), drop it so the pipeline can start fresh instead of stalling.
	if (PendingAsyncFrame && Now - PendingAsyncFrame->SubmittedTime > 0.5)
	{
		PendingAsyncFrame.Reset();
	}

	// Advance the pipeline. Stage-1 results are copied into the frame by the
	// delegate during the world's ResetAsyncTrace, which runs before this
	// subsystem ticks, so a completed stage is visible here in the same frame.
	if (PendingAsyncFrame)
	{
		FAcousticAsyncFrame& Frame = *PendingAsyncFrame;

		if (Frame.IsStage1Complete() && !Frame.bComplexRetrySubmitted && !Frame.bSecondBounceSubmitted && !Frame.bFoliagePassSubmitted)
		{
			SubmitAsyncStage2(Frame);
		}
		else if (Frame.IsStage2Complete() && Frame.bFoliagePassSubmitted
			&& Frame.NeedsAnotherFoliagePass())
		{
			SubmitFoliagePass(Frame);
		}
		else if (Frame.IsStage2Complete() && !Frame.bThirdBounceSubmitted)
		{
			SubmitThirdBounce(Frame);
		}
		else if (Frame.IsStage3Complete() && !Frame.bFourthBounceSubmitted)
		{
			SubmitFourthBounce(Frame);
		}

		if (Frame.IsComplete())
		{
			ProcessAsyncFrame(Frame, InDeltaTime);
			PendingAsyncFrame.Reset();
		}
	}

	// Adaptive trace rate: run at the full (minimum) interval during fast motion
	// and slow down when the listener and sounds barely move. Motion is measured
	// since the last submitted trace so the decision is stable.
	float EffectiveInterval = AcousticTracing::GetMinUpdateInterval();
	float MotionSpeed = 0.f;
	if (Settings->bAdaptiveTraceRate)
	{
		const float Elapsed = FMath::Max(static_cast<float>(Now - LastTraceTime), 0.001f);
		if (LastTraceTime > 0.0)
		{
			MotionSpeed = FVector::Dist(ListenerLocation, LastTraceListenerLocation) / Elapsed;
			for (const FAcousticSoundProxy& Sound : SortedSounds)
			{
				if (const FAcousticSoundMotionState* State = SoundMotionStates.Find(Sound.AudioID))
				{
					MotionSpeed = FMath::Max(MotionSpeed, FVector::Dist(Sound.Location, State->Location) / Elapsed);
				}
			}
		}
		const float Slowdown = FMath::Clamp(
			1.f - SmoothedMotionSpeed / FMath::Max(Settings->AdaptiveTraceFastSpeed, 1.f), 0.f, 1.f);
		EffectiveInterval *= 1.f + (FMath::Max(Settings->AdaptiveTraceMaxScale, 1.f) - 1.f) * Slowdown;
		SmoothedMotionSpeed = FMath::Lerp(SmoothedMotionSpeed, MotionSpeed, 0.5f);
	}

	// A brand-new sound must not wait for the next adaptive interval: force an
	// immediate trace so the first shot's reflections/reverb arrive as fast as
	// the async pipeline allows (otherwise a transient's initial crack plays
	// dry and its tail is much weaker than later shots).
	bool bHasNewSound = false;
	for (const FAcousticSoundProxy& Sound : SortedSounds)
	{
		if (!SoundMotionStates.Contains(Sound.AudioID))
		{
			bHasNewSound = true;
			break;
		}
	}

	if (!PendingAsyncFrame && (Now - LastTraceTime >= EffectiveInterval || bHasNewSound))
	{
		LastTraceTime = Now;
		LastTraceListenerLocation = ListenerLocation;

		// Refresh per-sound motion states and smoothed velocities (position
		// deltas between consecutive traces; FActiveSound exposes no velocity).
		for (const FAcousticSoundProxy& Sound : SortedSounds)
		{
			FAcousticSoundMotionState& State = SoundMotionStates.FindOrAdd(Sound.AudioID);
			const float Elapsed = FMath::Max(static_cast<float>(Now - State.Time), 0.001f);
			if (State.Time > 0.0)
			{
				const FVector InstantVelocity = (Sound.Location - State.Location) / Elapsed;
				// Responsive EMA: converge fast on straight flight, and snap
				// almost completely when the direction changes (a turn must be
				// tracked within one gather, otherwise the prediction points
				// the wrong way for several frames).
				float Smoothing = 0.75f;
				if (!State.Velocity.IsNearlyZero() && !InstantVelocity.IsNearlyZero())
				{
					const float DirectionDot = FVector::DotProduct(
						State.Velocity.GetSafeNormal(), InstantVelocity.GetSafeNormal());
					if (DirectionDot < 0.7f)
					{
						Smoothing = 0.95f;
					}
				}
				State.Velocity = FMath::Lerp(State.Velocity, InstantVelocity, Smoothing);
			}
			else
			{
				State.Velocity = FVector::ZeroVector;
			}
			State.Location = Sound.Location;
			State.Time = Now;
		}
		// Evict states for sounds that left the mix.
		for (auto It = SoundMotionStates.CreateIterator(); It; ++It)
		{
			bool bFound = false;
			for (const FAcousticSoundProxy& Sound : SortedSounds)
			{
				if (Sound.AudioID == It.Key())
				{
					bFound = true;
					break;
				}
			}
			if (!bFound)
			{
				It.RemoveCurrent();
			}
		}

		// Predictive position tracing: the audio-thread gather is stale by a
		// frame or more, so extrapolate each far sound one prediction-time ahead
		// from its (position-delta) velocity. A safety trace (velocity*time + a
		// bit) stops at the first blocking surface and the predicted position
		// backs off a little — the sound never ends up inside or beyond a wall.
		// Near sounds are excluded: they snap to the listener for path
		// computation anyway.
		if (Settings->bPredictiveTracing)
		{
			FCollisionQueryParams PredictionParams(SCENE_QUERY_STAT(AcousticTrace), Context.bTraceComplex);
			for (const AActor* IgnoredActor : IgnoredActors)
			{
				if (IgnoredActor)
				{
					PredictionParams.AddIgnoredActor(IgnoredActor);
				}
			}

			const float PredictionTime = FMath::Max(Settings->PredictiveTraceTime, 0.01f);
			const float Backoff = FMath::Max(Settings->PredictiveTraceBackoffCm, 0.f);
			const float NearSnapRadiusSq = FMath::Square(300.f);
			for (FAcousticSoundProxy& Sound : SortedSounds)
			{
				if (FVector::DistSquared(Sound.Location, ListenerLocation) < NearSnapRadiusSq)
				{
					continue;
				}
				const FAcousticSoundMotionState* State = SoundMotionStates.Find(Sound.AudioID);
				const FVector Prediction = State ? State->Velocity * PredictionTime : FVector::ZeroVector;
				const float PredictionLen = Prediction.Size();
				if (PredictionLen <= 1.f)
				{
					continue;
				}
				const FVector PredictionDir = Prediction / PredictionLen;
				FHitResult Hit;
				if (World->LineTraceSingleByChannel(
					Hit, Sound.Location, Sound.Location + PredictionDir * (PredictionLen + 20.f),
					Context.TraceChannel, PredictionParams))
				{
					// Stop at the wall and back off a little.
					Sound.Location += PredictionDir * FMath::Max(Hit.Distance - Backoff, 0.f);
				}
				else
				{
					Sound.Location += Prediction;
				}
			}
		}

		SubmitAsyncFrame(ListenerLocation, SortedSounds, Context, IgnoredActors);
	}
}

bool UAcousticTracingWorldSubsystem::SubmitAsyncFrame(const FVector& InListenerLocation,
	const TArray<FAcousticSoundProxy>& InSounds,
	const FAcousticTraceContext& InContext,
	const TArray<AActor*>& InIgnoredActors)
{
	UWorld* World = GetWorld();
	if (!World || InSounds.IsEmpty())
	{
		return false;
	}

	PendingAsyncFrame = MakeUnique<FAcousticAsyncFrame>();
	FAcousticAsyncFrame& Frame = *PendingAsyncFrame;
	Frame.SubmittedTime = FPlatformTime::Seconds();
	Frame.ListenerLocation = InListenerLocation;
	Frame.Sounds = InSounds;
	Frame.Context = InContext;

	const int32 RayCount = FMath::Max(InContext.RayCount, 1);
	Frame.Directions = FAcousticTraceEngine::MakeUniformDirections(RayCount);
	Frame.FirstHits.SetNum(RayCount);
	Frame.FirstHitReceived.SetNumZeroed(RayCount);
	Frame.SecondHits.SetNum(RayCount);
	Frame.ThirdHits.SetNum(RayCount);
	Frame.FourthHits.SetNum(RayCount);
	Frame.FoliagePassesUsed.SetNumZeroed(RayCount);
	Frame.OcclusionHit.SetNum(InSounds.Num());
	Frame.OcclusionHitReceived.SetNumZeroed(InSounds.Num());

	const float MaxTraceDistance = InContext.GetMaxTraceDistance();

	// Snapshot the query params (including the ignored-actor list as weak refs)
	// so stage 2 can reuse them without keeping raw actor pointers alive.
	FCollisionQueryParams FirstBounceParams(SCENE_QUERY_STAT(AcousticTrace), InContext.bTraceComplex);
	FCollisionQueryParams SimpleRetryParams(SCENE_QUERY_STAT(AcousticTrace), false);
	FCollisionQueryParams ComplexRetryParams(SCENE_QUERY_STAT(AcousticTrace), true);
	for (const AActor* IgnoredActor : InIgnoredActors)
	{
		if (IgnoredActor)
		{
			FirstBounceParams.AddIgnoredActor(IgnoredActor);
			SimpleRetryParams.AddIgnoredActor(IgnoredActor);
			ComplexRetryParams.AddIgnoredActor(IgnoredActor);
		}
	}
	Frame.FirstBounceParams = FirstBounceParams;
	Frame.SimpleRetryParams = SimpleRetryParams;
	Frame.ComplexRetryParams = ComplexRetryParams;

	FTraceDelegate Delegate;
	Delegate.BindUObject(this, &UAcousticTracingWorldSubsystem::HandleAsyncTraceResult);

	// Stage 1: first-bounce rays, one per direction, shared by every sound.
	Frame.FirstPending = RayCount;
	for (int32 RayIndex = 0; RayIndex < RayCount; ++RayIndex)
	{
		const FVector& Direction = Frame.Directions[RayIndex];
		World->AsyncLineTraceByChannel(
			EAsyncTraceType::Single,
			InListenerLocation + Direction * 5.f,
			InListenerLocation + Direction * MaxTraceDistance,
			InContext.TraceChannel,
			FirstBounceParams,
			FCollisionResponseParams::DefaultResponseParam,
			&Delegate,
			MakeAsyncUserData(AsyncBatchFirstBounce, static_cast<uint32>(RayIndex)));
	}

	// Direct-occlusion hit tests: only hit/miss is needed, so use the cheapest
	// async query type (Test), which returns no hit details.
	if (InContext.bTraceOcclusion)
	{
		Frame.OcclusionPending = InSounds.Num();
		for (int32 SoundIndex = 0; SoundIndex < InSounds.Num(); ++SoundIndex)
		{
			const FVector DeltaToSound = InSounds[SoundIndex].Location - InListenerLocation;
			const float DistanceToSound = FMath::Max(DeltaToSound.Size(), 1.f);
			World->AsyncLineTraceByChannel(
				EAsyncTraceType::Test,
				InListenerLocation + DeltaToSound / DistanceToSound * 5.f,
				InSounds[SoundIndex].Location,
				InContext.TraceChannel,
				FirstBounceParams,
				FCollisionResponseParams::DefaultResponseParam,
				&Delegate,
				MakeAsyncUserData(AsyncBatchOcclusion, static_cast<uint32>(SoundIndex)));
		}
	}

	return true;
}

void UAcousticTracingWorldSubsystem::SubmitAsyncStage2(FAcousticAsyncFrame& InFrame)
{
	UWorld* World = GetWorld();
	const FAcousticTraceContext& Context = InFrame.Context;

	FTraceDelegate Delegate;
	Delegate.BindUObject(this, &UAcousticTracingWorldSubsystem::HandleAsyncTraceResult);

	// Collision-mode retry: rays that missed the configured collision mode are
	// re-traced with the other one (simple <-> complex). Geometry that only
	// bakes one representation (e.g. simple-only modular kits under a complex
	// trace setting) still produces hits. The retry overwrites the miss.
	InFrame.bComplexRetrySubmitted = true;
	if (World)
	{
		const float MaxTraceDistance = Context.GetMaxTraceDistance();
		const FCollisionQueryParams& RetryParams = Context.bTraceComplex
			? InFrame.SimpleRetryParams
			: InFrame.ComplexRetryParams;
		for (int32 RayIndex = 0; RayIndex < InFrame.FirstHits.Num(); ++RayIndex)
		{
			if (InFrame.FirstHits[RayIndex].bBlockingHit)
			{
				continue;
			}
			const FVector& Direction = InFrame.Directions[RayIndex];
			InFrame.ComplexRayIndices.Add(RayIndex);
			++InFrame.ComplexPending;
			World->AsyncLineTraceByChannel(
				EAsyncTraceType::Single,
				InFrame.ListenerLocation + Direction * 5.f,
				InFrame.ListenerLocation + Direction * MaxTraceDistance,
				Context.TraceChannel,
				RetryParams,
				FCollisionResponseParams::DefaultResponseParam,
				&Delegate,
				MakeAsyncUserData(AsyncBatchComplexRetry, static_cast<uint32>(InFrame.ComplexRayIndices.Num() - 1)));
		}
	}

	// Second bounce: only for eligible first hits (same skip rules as the render
	// pass: near-body and fast-moving close geometry are excluded).
	InFrame.bSecondBounceSubmitted = true;
	if (World && Context.MaxReflectionDepth >= 2)
	{
		const float MaxTraceDistance = Context.GetMaxTraceDistance();
		for (int32 RayIndex = 0; RayIndex < InFrame.FirstHits.Num(); ++RayIndex)
		{
			const FHitResult& FirstHit = InFrame.FirstHits[RayIndex];
			if (!FirstHit.bBlockingHit || FAcousticTraceEngine::GetFoliagePassDepth(FirstHit, Context) > 0)
			{
				continue;
			}
			const float FirstDistance = FMath::Max(FirstHit.Distance, 1.f);
			if (FirstDistance < 30.f)
			{
				continue;
			}
			const AActor* HitActor = FirstHit.GetActor();
			if (HitActor && !HitActor->IsRootComponentStatic() && FirstDistance < 200.f)
			{
				continue;
			}

			const FVector HitNormal = FirstHit.ImpactNormal.GetSafeNormal();
			const FVector ReflectedDirection = FMath::GetReflectionVector(InFrame.Directions[RayIndex], HitNormal);
			const float RemainingDistance = MaxTraceDistance - FirstDistance;
			if (RemainingDistance <= 10.f)
			{
				continue;
			}

			InFrame.SecondRayIndices.Add(RayIndex);
			++InFrame.SecondPending;
			World->AsyncLineTraceByChannel(
				EAsyncTraceType::Single,
				FirstHit.ImpactPoint + HitNormal * 5.f,
				FirstHit.ImpactPoint + HitNormal * 5.f + ReflectedDirection * RemainingDistance,
				Context.TraceChannel,
				InFrame.FirstBounceParams,
				FCollisionResponseParams::DefaultResponseParam,
				&Delegate,
				MakeAsyncUserData(AsyncBatchSecondBounce, static_cast<uint32>(InFrame.SecondRayIndices.Num() - 1)));
		}
	}

	// Foliage pass-through (pass 1): foliage-shading-model surfaces are
	// acoustically transparent, so rays continue behind the leaf. Each ray
	// tracks how many passes it has used (Two Sided Foliage = up to 2);
	// remaining foliage hits after the last pass are treated as misses when the
	// frame is processed.
	InFrame.bFoliagePassSubmitted = true;
	SubmitFoliagePass(InFrame);
}

void UAcousticTracingWorldSubsystem::SubmitFoliagePass(FAcousticAsyncFrame& InFrame)
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	InFrame.FoliagePassRayIndices.Reset();
	InFrame.FoliagePassBaseDistance.Reset();
	InFrame.FoliagePassPending = 0;
	InFrame.FoliagePassReceived = 0;

	const FAcousticTraceContext& Context = InFrame.Context;
	const float MaxTraceDistance = Context.GetMaxTraceDistance();

	FTraceDelegate Delegate;
	Delegate.BindUObject(this, &UAcousticTracingWorldSubsystem::HandleAsyncTraceResult);

	for (int32 RayIndex = 0; RayIndex < InFrame.FirstHits.Num(); ++RayIndex)
	{
		const FHitResult& Hit = InFrame.FirstHits[RayIndex];
		const int32 MaxDepth = FAcousticTraceEngine::GetFoliagePassDepth(Hit, Context);
		if (!Hit.bBlockingHit || MaxDepth <= 0
			|| !InFrame.FoliagePassesUsed.IsValidIndex(RayIndex)
			|| InFrame.FoliagePassesUsed[RayIndex] >= MaxDepth)
		{
			continue;
		}

		const FVector& Direction = InFrame.Directions[RayIndex];
		const FVector PassStart = Hit.ImpactPoint + Direction * 50.f;
		const FVector PassEnd = InFrame.ListenerLocation + Direction * MaxTraceDistance;
		if (FVector::DistSquared(PassStart, PassEnd) < FMath::Square(100.f))
		{
			continue;
		}

		InFrame.FoliagePassRayIndices.Add(RayIndex);
		InFrame.FoliagePassBaseDistance.Add(FMath::Max(Hit.Distance, 0.f) + 50.f);
		++InFrame.FoliagePassesUsed[RayIndex];
		++InFrame.FoliagePassPending;
		World->AsyncLineTraceByChannel(
			EAsyncTraceType::Single,
			PassStart,
			PassEnd,
			Context.TraceChannel,
			InFrame.FirstBounceParams,
			FCollisionResponseParams::DefaultResponseParam,
			&Delegate,
			MakeAsyncUserData(AsyncBatchFoliagePass, static_cast<uint32>(InFrame.FoliagePassRayIndices.Num() - 1)));
	}
}

void UAcousticTracingWorldSubsystem::SubmitThirdBounce(FAcousticAsyncFrame& InFrame)
{
	UWorld* World = GetWorld();
	InFrame.bThirdBounceSubmitted = true;
	if (!World || InFrame.Context.MaxReflectionDepth < 3)
	{
		return;
	}

	const FAcousticTraceContext& Context = InFrame.Context;
	const float MaxTraceDistance = Context.GetMaxTraceDistance();

	FTraceDelegate Delegate;
	Delegate.BindUObject(this, &UAcousticTracingWorldSubsystem::HandleAsyncTraceResult);

	for (int32 RayIndex : InFrame.SecondRayIndices)
	{
		const FHitResult& FirstHit = InFrame.FirstHits[RayIndex];
		const FHitResult& SecondHit = InFrame.SecondHits[RayIndex];
		if (!FirstHit.bBlockingHit || !SecondHit.bBlockingHit
			|| FAcousticTraceEngine::GetFoliagePassDepth(SecondHit, Context) > 0)
		{
			continue;
		}
		const float FirstDistance = FMath::Max(FirstHit.Distance, 1.f);
		const float SecondDistance = FMath::Max(SecondHit.Distance, 1.f);
		if (SecondDistance < 30.f)
		{
			continue;
		}
		const AActor* HitActor = SecondHit.GetActor();
		if (HitActor && !HitActor->IsRootComponentStatic() && SecondDistance < 200.f)
		{
			continue;
		}

		// Third-leg direction: reflect the second-leg direction about the second
		// hit normal (the second leg is the first-leg reflection).
		const FVector FirstNormal = FirstHit.ImpactNormal.GetSafeNormal();
		const FVector SecondRayDir = FMath::GetReflectionVector(InFrame.Directions[RayIndex], FirstNormal);
		const FVector SecondNormal = SecondHit.ImpactNormal.GetSafeNormal();
		const FVector ThirdRayDir = FMath::GetReflectionVector(SecondRayDir, SecondNormal);

		const float AccumulatedDistance = FirstDistance + SecondDistance;
		const float RemainingDistance = MaxTraceDistance - AccumulatedDistance;
		if (RemainingDistance <= 10.f)
		{
			continue;
		}

		InFrame.ThirdRayIndices.Add(RayIndex);
		++InFrame.ThirdPending;
		World->AsyncLineTraceByChannel(
			EAsyncTraceType::Single,
			SecondHit.ImpactPoint + SecondNormal * 5.f,
			SecondHit.ImpactPoint + SecondNormal * 5.f + ThirdRayDir * RemainingDistance,
			Context.TraceChannel,
			InFrame.FirstBounceParams,
			FCollisionResponseParams::DefaultResponseParam,
			&Delegate,
			MakeAsyncUserData(AsyncBatchThirdBounce, static_cast<uint32>(InFrame.ThirdRayIndices.Num() - 1)));
	}
}

void UAcousticTracingWorldSubsystem::SubmitFourthBounce(FAcousticAsyncFrame& InFrame)
{
	UWorld* World = GetWorld();
	InFrame.bFourthBounceSubmitted = true;
	if (!World || InFrame.Context.MaxReflectionDepth < 4)
	{
		return;
	}

	const FAcousticTraceContext& Context = InFrame.Context;
	const float MaxTraceDistance = Context.GetMaxTraceDistance();

	FTraceDelegate Delegate;
	Delegate.BindUObject(this, &UAcousticTracingWorldSubsystem::HandleAsyncTraceResult);

	for (int32 RayIndex : InFrame.ThirdRayIndices)
	{
		const FHitResult& SecondHit = InFrame.SecondHits[RayIndex];
		const FHitResult& ThirdHit = InFrame.ThirdHits[RayIndex];
		if (!SecondHit.bBlockingHit || !ThirdHit.bBlockingHit
			|| FAcousticTraceEngine::GetFoliagePassDepth(ThirdHit, Context) > 0)
		{
			continue;
		}
		const float FirstDistance = FMath::Max(InFrame.FirstHits[RayIndex].Distance, 1.f);
		const float SecondDistance = FMath::Max(SecondHit.Distance, 1.f);
		const float ThirdDistance = FMath::Max(ThirdHit.Distance, 1.f);
		if (ThirdDistance < 30.f)
		{
			continue;
		}
		const AActor* HitActor = ThirdHit.GetActor();
		if (HitActor && !HitActor->IsRootComponentStatic() && ThirdDistance < 200.f)
		{
			continue;
		}

		const FVector FirstNormal = InFrame.FirstHits[RayIndex].ImpactNormal.GetSafeNormal();
		const FVector SecondRayDir = FMath::GetReflectionVector(InFrame.Directions[RayIndex], FirstNormal);
		const FVector SecondNormal = SecondHit.ImpactNormal.GetSafeNormal();
		const FVector ThirdRayDir = FMath::GetReflectionVector(SecondRayDir, SecondNormal);
		const FVector ThirdNormal = ThirdHit.ImpactNormal.GetSafeNormal();
		const FVector FourthRayDir = FMath::GetReflectionVector(ThirdRayDir, ThirdNormal);

		const float AccumulatedDistance = FirstDistance + SecondDistance + ThirdDistance;
		const float RemainingDistance = MaxTraceDistance - AccumulatedDistance;
		if (RemainingDistance <= 10.f)
		{
			continue;
		}

		InFrame.FourthRayIndices.Add(RayIndex);
		++InFrame.FourthPending;
		World->AsyncLineTraceByChannel(
			EAsyncTraceType::Single,
			ThirdHit.ImpactPoint + ThirdNormal * 5.f,
			ThirdHit.ImpactPoint + ThirdNormal * 5.f + FourthRayDir * RemainingDistance,
			Context.TraceChannel,
			InFrame.FirstBounceParams,
			FCollisionResponseParams::DefaultResponseParam,
			&Delegate,
			MakeAsyncUserData(AsyncBatchFourthBounce, static_cast<uint32>(InFrame.FourthRayIndices.Num() - 1)));
	}
}

void UAcousticTracingWorldSubsystem::HandleAsyncTraceResult(const FTraceHandle& InHandle, FTraceDatum& InData)
{
	FAcousticAsyncFrame* Frame = PendingAsyncFrame.Get();
	if (!Frame)
	{
		return;
	}

	const uint32 Batch = AsyncUserDataBatch(InData.UserData);
	const uint32 Index = AsyncUserDataIndex(InData.UserData);

	switch (Batch)
	{
	case AsyncBatchFirstBounce:
		if (Index < static_cast<uint32>(Frame->FirstHits.Num()) && !Frame->FirstHitReceived[static_cast<int32>(Index)])
		{
			Frame->FirstHits[static_cast<int32>(Index)] = InData.OutHits.IsEmpty() ? FHitResult() : InData.OutHits[0];
			Frame->FirstHitReceived[static_cast<int32>(Index)] = true;
			++Frame->FirstReceived;
		}
		break;
	case AsyncBatchComplexRetry:
		if (Index < static_cast<uint32>(Frame->ComplexRayIndices.Num()))
		{
			const int32 RayIndex = Frame->ComplexRayIndices[static_cast<int32>(Index)];
			Frame->FirstHits[RayIndex] = InData.OutHits.IsEmpty() ? FHitResult() : InData.OutHits[0];
			++Frame->ComplexReceived;
		}
		break;
	case AsyncBatchSecondBounce:
		if (Index < static_cast<uint32>(Frame->SecondRayIndices.Num()))
		{
			const int32 RayIndex = Frame->SecondRayIndices[static_cast<int32>(Index)];
			Frame->SecondHits[RayIndex] = InData.OutHits.IsEmpty() ? FHitResult() : InData.OutHits[0];
			++Frame->SecondReceived;
		}
		break;
	case AsyncBatchThirdBounce:
		if (Index < static_cast<uint32>(Frame->ThirdRayIndices.Num()))
		{
			const int32 RayIndex = Frame->ThirdRayIndices[static_cast<int32>(Index)];
			Frame->ThirdHits[RayIndex] = InData.OutHits.IsEmpty() ? FHitResult() : InData.OutHits[0];
			++Frame->ThirdReceived;
		}
		break;
	case AsyncBatchFourthBounce:
		if (Index < static_cast<uint32>(Frame->FourthRayIndices.Num()))
		{
			const int32 RayIndex = Frame->FourthRayIndices[static_cast<int32>(Index)];
			Frame->FourthHits[RayIndex] = InData.OutHits.IsEmpty() ? FHitResult() : InData.OutHits[0];
			++Frame->FourthReceived;
		}
		break;
	case AsyncBatchOcclusion:
		if (Index < static_cast<uint32>(Frame->OcclusionHit.Num()) && !Frame->OcclusionHitReceived[static_cast<int32>(Index)])
		{
			Frame->OcclusionHit[static_cast<int32>(Index)] = !InData.OutHits.IsEmpty();
			Frame->OcclusionHitReceived[static_cast<int32>(Index)] = true;
			++Frame->OcclusionReceived;
		}
		break;
	case AsyncBatchFoliagePass:
		if (Index < static_cast<uint32>(Frame->FoliagePassRayIndices.Num()))
		{
			const int32 RayIndex = Frame->FoliagePassRayIndices[static_cast<int32>(Index)];
			FHitResult PassResult = InData.OutHits.IsEmpty() ? FHitResult() : InData.OutHits[0];
			if (PassResult.bBlockingHit)
			{
				// Distance is measured from the pass start; add the distance to
				// the leaf plus the pass offset so delays stay listener-relative.
				PassResult.Distance += Frame->FoliagePassBaseDistance[static_cast<int32>(Index)];
			}
			Frame->FirstHits[RayIndex] = PassResult;
			++Frame->FoliagePassReceived;
		}
		break;
	default:
		break;
	}
}

void UAcousticTracingWorldSubsystem::ProcessAsyncFrame(FAcousticAsyncFrame& InFrame, float InDeltaTime)
{
	// Foliage is acoustically transparent: any hit that is still a foliage
	// surface after the allowed pass-through depth counts as a miss.
	for (FHitResult& Hit : InFrame.FirstHits)
	{
		if (Hit.bBlockingHit && FAcousticTraceEngine::GetFoliagePassDepth(Hit, InFrame.Context) > 0)
		{
			Hit = FHitResult();
		}
	}

	// Evict reverb accumulators for sounds that are no longer active so stale
	// energy fields cannot resurface when a new sound reuses the same AudioID.
	{
		TSet<uint32> LiveAudioIDs;
		LiveAudioIDs.Reserve(InFrame.Sounds.Num());
		for (const FAcousticSoundProxy& Sound : InFrame.Sounds)
		{
			LiveAudioIDs.Add(Sound.AudioID);
		}
		for (auto It = ReverbAccumulators.CreateIterator(); It; ++It)
		{
			if (!LiveAudioIDs.Contains(It.Key()))
			{
				It.RemoveCurrent();
			}
		}
	}

	TArray<FAcousticRenderData> Results;
	FAcousticTraceEngine::BuildRenderData(
		InFrame.ListenerLocation,
		InFrame.Sounds,
		InFrame.Context,
		InFrame.Directions,
		InFrame.FirstHits,
		InFrame.SecondHits,
		InFrame.ThirdHits,
		InFrame.FourthHits,
		InFrame.Context.bTraceOcclusion ? &InFrame.OcclusionHit : nullptr,
		ReverbAccumulators,
		SmoothedEnclosureScale,
		InDeltaTime,
		Results);

	if (FAcousticSourceDataOverride* SourceDataOverride = GetSourceDataOverride())
	{
		for (const FAcousticRenderData& Data : Results)
		{
			SourceDataOverride->UpdateRenderData(Data);
		}
	}

	LatestRenderData = MoveTemp(Results);

	const double Now = FPlatformTime::Seconds();
	if (AcousticTracing::IsDebugVisualizationEnabled() && Now - LastDebugLogTime >= 1.0)
	{
		LastDebugLogTime = Now;
		UE_LOG(LogAcousticTracing, Warning, TEXT("[Debug] listener=(%.0f, %.0f, %.0f) activeSounds=%d tracedSounds=%d"),
			InFrame.ListenerLocation.X, InFrame.ListenerLocation.Y, InFrame.ListenerLocation.Z,
			InFrame.Sounds.Num(), LatestRenderData.Num());
		if (LatestRenderData.IsEmpty())
		{
			UE_LOG(LogAcousticTracing, Warning, TEXT("[Debug] No trace results. Check that sounds have HRTF + SourceDataOverride, and that the trace channel hits geometry."));
		}
		else
		{
			for (const FAcousticRenderData& Data : LatestRenderData)
			{
				int32 ReflectionCount = 0;
				for (const FAcousticSynthTap& Tap : Data.Taps)
				{
					if (!Tap.bIsDirect)
					{
						++ReflectionCount;
					}
				}
				UE_LOG(LogAcousticTracing, Warning, TEXT("[Debug] Sound %u taps=%d (reflections=%d)"),
					Data.AudioID, Data.Taps.Num(), ReflectionCount);
			}
		}
	}

	if (AcousticTracing::IsTapLoggingEnabled() && Now - LastTapLogTime >= 1.0)
	{
		LastTapLogTime = Now;
		for (const FAcousticRenderData& Data : LatestRenderData)
		{
			const FAcousticReverbAccumulator* Accumulator = ReverbAccumulators.Find(Data.AudioID);
			const int32 AccumFrames = Accumulator ? Accumulator->NumFrames : 0;
			UE_LOG(LogAcousticTracing, Warning,
				TEXT("[Taps] Sound %u direct=%.2fm RT60=%.2fs ReverbGain=%.1fdB frac=%.2f ceil=%.2f cov=%.2f conf=%.2f scale=%.2f acc=%d taps=%d"),
				Data.AudioID, Data.DirectDistance / 100.f, Data.RT60, Data.ReverbGain,
				Data.EnclosureFraction, Data.CeilingEvidence, Data.CoverageScore, Data.EnclosureConfidence,
				Data.EnclosureScale, AccumFrames, Data.Taps.Num());
			for (const FAcousticSynthTap& Tap : Data.Taps)
			{
				UE_LOG(LogAcousticTracing, Warning, TEXT("  %s dir=%d dist=%.2fm delay=%.1fms vol=%.3f"),
					Tap.bIsDirect ? TEXT("DIRECT") : TEXT("REFL"),
					Tap.DirectionIdx,
					Tap.Distance / 100.f,
					Tap.Distance / 34300.f * 1000.f,
					Tap.Volume);
			}
		}
	}

	if (AcousticTracing::IsDebugVisualizationEnabled())
	{
		DrawBounceChains(InFrame);
	}
}

void UAcousticTracingWorldSubsystem::ClearRenderData()
{
	// Push an empty per-sound update so the audio plugins fade the old taps and
	// reverb sends out instead of keeping the last traced state ringing forever.
	if (FAcousticSourceDataOverride* SourceDataOverride = GetSourceDataOverride())
	{
		FVector ListenerLocation = FVector::ZeroVector;
		FVector ListenerFront = FVector::ZeroVector;
		FVector ListenerRight = FVector::ZeroVector;
		GetListenerPosition(ListenerLocation, ListenerFront, ListenerRight);

		TArray<FAcousticSoundProxy> Proxies;
		{
			FScopeLock Lock(&ProxyMutex);
			Proxies = ActiveSoundProxies;
		}
		for (const FAcousticSoundProxy& Sound : Proxies)
		{
			FAcousticRenderData Cleared;
			Cleared.AudioID = Sound.AudioID;
			Cleared.DirectDistance = FMath::Max(FVector::Dist(Sound.Location, ListenerLocation), 1.f);
			// Keep the direct tap so the dry path never dips; only reflections
			// and reverb fade out.
			FAcousticSynthTap DirectTap;
			DirectTap.AudioID = Sound.AudioID;
			DirectTap.bIsDirect = true;
			DirectTap.Volume = 1.f;
			DirectTap.Distance = Cleared.DirectDistance;
			Cleared.Taps.Add(DirectTap);
			Cleared.RT60 = 0.f;
			Cleared.ReverbGain = -60.f;
			SourceDataOverride->UpdateRenderData(MoveTemp(Cleared));
		}
	}

	ReverbAccumulators.Reset();
	SmoothedEnclosureScale = 1.f;
	LatestRenderData.Reset();
	PendingAsyncFrame.Reset();
	LastTraceListenerLocation = FVector::ZeroVector;
	SoundMotionStates.Reset();
	SmoothedMotionSpeed = 0.f;
}

void UAcousticTracingWorldSubsystem::DrawDebugVisualization()
{
	if (LatestRenderData.IsEmpty())
	{
		return;
	}

	const UAcousticTracingSettings* Settings = GetDefault<UAcousticTracingSettings>();
	const bool bPredictive = Settings && Settings->bPredictiveTracing;

	for (const FAcousticRenderData& Data : LatestRenderData)
	{
		// Emitter markers, kept unobtrusive (small crosshairs, no spheres). With
		// predictive tracing: green = predicted position (used by the paths),
		// yellow = actual gathered position, yellow line = prediction vector.
		// Without prediction: cyan = sound position.
		if (bPredictive)
		{
			if (const FAcousticSoundMotionState* State = SoundMotionStates.Find(Data.AudioID))
			{
				DrawDebugCrosshairs(GetWorld(), State->Location, FRotator::ZeroRotator, 4.f, FColor::Yellow, false, 0.f, 0);
				DrawDebugLine(GetWorld(), State->Location, Data.SoundLocation, FColor::Yellow, false, 0.f, 0, 0.f);
			}
		}
		DrawDebugCrosshairs(GetWorld(), Data.SoundLocation, FRotator::ZeroRotator, 4.f,
			bPredictive ? FColor::Green : FColor::Cyan, false, 0.f, 0);

		for (const FAcousticSynthTap& Tap : Data.Taps)
		{
			// Mirror the reference plugin: color by volume, loud = green, quiet = red.
			const float VolumeDb = 20.f * FMath::LogX(10.f, FMath::Max(Tap.Volume, 0.001f));
			const FColor LineColor = FColor::MakeRedToGreenColorFromScalar(
				FMath::Clamp((30.f + VolumeDb) / 30.f, 0.f, 1.f));

			if (Tap.bIsDirect)
			{
				// Direct sound sits at the listener (center of the FPV view) — skip it,
				// it only adds clutter.
				continue;
			}

			const FVector End = Tap.VirtualSourceLocation;
			const FVector Start = Data.ListenerLocation;
			const float Length = FVector::Dist(Start, End);
			if (Length < 20.f)
			{
				DrawDebugSphere(GetWorld(), End, 2.f, 8, LineColor, false, 0.f, 0, 0.f);
			}
			else
			{
				DrawDebugDirectionalArrow(
					GetWorld(),
					Start,
					End,
					4.f,
					LineColor,
					false,
					0.f,
					0,
					0.f);
			}
		}
	}
}

void UAcousticTracingWorldSubsystem::DrawBounceChains(FAcousticAsyncFrame& InFrame)
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	// Draw the actual multi-bounce geometry as thin polylines, starting at the
	// FIRST hit: yellow = 2nd bounce, orange = 3rd, red = 4th. The 1st-bounce
	// leg is intentionally not drawn — the tap arrows already show first-order
	// paths, and 48 green legs radiating from the camera are just clutter.
	const int32 RayCount = FMath::Min(InFrame.Directions.Num(), InFrame.FirstHits.Num());
	for (int32 RayIndex = 0; RayIndex < RayCount; ++RayIndex)
	{
		const FHitResult& FirstHit = InFrame.FirstHits[RayIndex];
		const FHitResult& SecondHit = InFrame.SecondHits[RayIndex];
		if (!FirstHit.bBlockingHit || !SecondHit.bBlockingHit)
		{
			continue;
		}

		// The chains are only redrawn at the trace rate (10-25 Hz), so give the
		// lines a lifetime longer than one trace frame — otherwise consecutive
		// frames strobe and the deeper legs flicker.
		constexpr float ChainLifeTime = 0.15f;
		FVector Prev = FirstHit.ImpactPoint;
		DrawDebugLine(World, Prev, SecondHit.ImpactPoint, FColor::Yellow, false, ChainLifeTime, 0, 0.5f);
		Prev = SecondHit.ImpactPoint;

		const FHitResult& ThirdHit = InFrame.ThirdHits[RayIndex];
		if (!ThirdHit.bBlockingHit)
		{
			continue;
		}
		DrawDebugLine(World, Prev, ThirdHit.ImpactPoint, FColor::Orange, false, ChainLifeTime, 0, 0.5f);
		Prev = ThirdHit.ImpactPoint;

		const FHitResult& FourthHit = InFrame.FourthHits[RayIndex];
		if (!FourthHit.bBlockingHit)
		{
			continue;
		}
		DrawDebugLine(World, Prev, FourthHit.ImpactPoint, FColor::Red, false, ChainLifeTime, 0, 0.5f);
	}
}

bool UAcousticTracingWorldSubsystem::GetListenerPosition(FVector& OutLocation, FVector& OutFront, FVector& OutRight) const
{
	if (APlayerController* PlayerController = GetWorld()->GetFirstPlayerController())
	{
		PlayerController->GetAudioListenerPosition(OutLocation, OutFront, OutRight);
		return true;
	}
	return false;
}

FAcousticSourceDataOverride* UAcousticTracingWorldSubsystem::GetSourceDataOverride()
{
	if (CachedSourceDataOverride == nullptr)
	{
		if (const FAudioDeviceHandle AudioDeviceHandle = GetWorld()->GetAudioDevice())
		{
			if (const FAudioDevice* AudioDevice = AudioDeviceHandle.GetAudioDevice())
			{
				if (IAudioSourceDataOverride* Override = AudioDevice->SourceDataOverridePluginInterface.Get())
				{
					CachedSourceDataOverride = static_cast<FAcousticSourceDataOverride*>(Override);
				}
			}
		}
	}
	return CachedSourceDataOverride;
}
