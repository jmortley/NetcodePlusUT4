
#include "UTWeaponFix.h"
#include "NCFireAnchor.h"
#include "NCFireAnchorPolicy.h"
#include "NCPlusPerformanceSettings.h"
#include "NCPlusVersionGate.h"
#include "NCFireDiagnostics.h"
#include "NCClientFireTiming.h"
#include "NCShockInputTrace.h"
#include "NCShotOriginDiagnostics.h"
#include "NCPClockSync.h"
#include "UTGameState.h"
#include "UTPlayerController.h"
#include "UTCharacter.h"
#include "UTLift.h"
#include "TeamArenaCharacter.h"
#include "NCAimTrainerCharacter.h"
#include "TeamArenaCharacterMovement.h"
#include "UTWeaponAttachment.h"
#include "Engine/World.h"
#include "Components/InputComponent.h"
#include "Engine/NetConnection.h"
#include "Engine/DemoNetDriver.h"
#include "TimerManager.h"
#include "Net/UnrealNetwork.h"
#include "UTWeaponStateFiring_Transactional.h"
#include "UTWeaponStateFiringChargedRocket_Transactional.h"
#include "UTWeaponStateEquipping.h"
#include "UTWeaponStateZooming.h"
#include "UTWeaponStateFiringSpinUp.h"
#include "UTPlusShockRifle.h"
#include "UTPlusFlakCannon.h"
#include "UTWeap_Minigun_Plus.h"
#include "UTPlusSniper.h"
#include "UTPlusProj_ShockBall.h"
#include "UTPlusProj_Rocket.h"
#include "UTPlusProj_FlakShell.h"
#include "UTProj_FlakShard.h"
#include "UTProj_FlakShell.h"
#include "UTPlusProj_StingerShard.h"
#include "UTInventory.h"    // TInventoryIterator (FindFiringWeaponForProjectile)
#include "UTDamageType.h"   // FUTRadialDamageEvent (grace-buffer direct-hit damage)
#include "UTPlusWeap_RocketLauncher.h"
#include "UTDualWeapon.h"   // ApplyWeaponHideState: dual-enforcer LeftMesh
#include "UTWeaponSkin.h"
#include "AssetRegistryModule.h"
#include "Modules/ModuleManager.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Misc/ConfigCacheIni.h"
#include "HAL/PlatformTime.h"
#include "UObject/GCObject.h"
#include "ClientHitsounds.h"
#include "NCPlusDisplaySettings.h"
#include "NCPlusWeaponPresentation.h"
#include "EngineUtils.h"
#include "UTPlayerState.h"
#include "UTBot.h"


DEFINE_LOG_CATEGORY_STATIC(LogUTWeaponFix, Log, All);
#include "NCShotTelemetry.inl"
static bool NCShouldCapture(AUTWeaponFix*, AUTCharacter*);
static bool NCProjectileViewWeapon(AUTWeaponFix*);
#include "NCProjectileArc.inl"
#include "NCB6Types.inl"
#include "NCFrameView.inl"
#include "NCFrameShot.inl"
#include "NCFrameHistory.inl"
#include "NCB6.inl"
// UTServerMoveSaved sends the reference axes as floats. The shot RPC
// compresses each axis to a short, which can cross the admission boundary.
static bool NCFrameAxisFits(float Axis, float Reference)
{
    const float Wire = FRotator::DecompressAxisFromShort(FRotator::CompressAxisToShort(Axis));
    return FMath::Abs(FMath::FindDeltaAngleDegrees(Axis, Reference)) <= NCFireAnchorPolicy::MaxAimDeltaDegrees &&
        FMath::Abs(FMath::FindDeltaAngleDegrees(Wire, Reference)) <= NCFireAnchorPolicy::MaxAimDeltaDegrees;
}

static bool NCShouldCapture(AUTWeaponFix* Weapon, AUTCharacter* Shooter)
{
    return NCFrameShot::Enabled() && IsDrawnViewRifle(Weapon,0) && NCFrameShot::PeerFor(Weapon,Shooter);
}


static TAutoConsoleVariable<int32> NCProjectileFrameAim(TEXT("ncp.ProjectileFrameAim"), 1,
    TEXT("Allow F5 click-frame aim to use the previous camera direction for ordinary NCP projectile launches."), ECVF_Default);
static TAutoConsoleVariable<int32> NCFlakArc(TEXT("ncp.FlakShellArc"), 1,
    TEXT("Use the Flak shell's ballistic path for the initial server catch-up check."), ECVF_Default);
static TAutoConsoleVariable<int32> NCProjectileTrace(TEXT("ncp.ProjectileFrameDebug"), 0,
    TEXT("Log projectile launch angles and Flak shell catch-up. Off by default."), ECVF_Default);

static bool NCProjectileViewWeapon(AUTWeaponFix* W)
{
    return NCProjectileFrameAim.GetValueOnGameThread() == 1 &&
        (W->IsA<AUTPlusWeap_RocketLauncher>() || W->IsA<AUTPlusFlakCannon>() ||
         W->IsA<AUTWeap_Minigun_Plus>() || NCRegularShock(W));
}

static TAutoConsoleVariable<int32> CVarProjectileTickRate(
    TEXT("ut.ProjectileTickRate"),
    240,
    TEXT("Client-side projectile simulation rate in Hz.\n")
    TEXT("Snapped to nearest multiple of 60. Range: 60-660.\n")
    TEXT("Server always uses native 120Hz tick."),
    ECVF_Scalability
);

// Client fire-input diagnostics (held-M1 beam-stall hunt). 0=off; 1=Warning logs of every
// StartFire/StopFire/retry fork so a repro names the branch that eats the held primary beam.
// Pure logging, no behaviour change, client-side (no replication / no version bump).
static TAutoConsoleVariable<int32> CVarFireDebug(
    TEXT("ncp.FireDebug"), 0,
    TEXT("Client fire-input diagnostics: 1=log every StartFire/StopFire/retry decision (traces the held-M1 beam stall). Off by default, no behaviour change."),
    ECVF_Default);

static TAutoConsoleVariable<int32> CVarSkinTiming(
    TEXT("ncp.SkinTiming"), 0,
    TEXT("Weapon-skin timing diagnostics: 1=log settings preload, SetSkin, and BringUp timing. Off by default."),
    ECVF_Default);

static FORCEINLINE bool SkinTiming()
{
    return CVarSkinTiming.GetValueOnGameThread() > 0;
}

static FORCEINLINE bool FireDbg()
{
    return CVarFireDebug.GetValueOnGameThread() > 0;
}

static TAutoConsoleVariable<int32> CVarFireProvenance(
    TEXT("ncp.FireProvenance"), 0,
    TEXT("328 firing diagnostics: stock sync, request ownership, dropped Stops and projectile spawn results. 0=off."),
    ECVF_Default);

static bool FireProvenance() { return CVarFireProvenance.GetValueOnGameThread() > 0; }
static TAutoConsoleVariable<int32> CVarShotOriginDebug(
    TEXT("ncp.ShotOriginDebug"), 0,
    TEXT("Server precision-shot origin diagnostics. 1=log actual origin queries and stock delayed movement-marker selection during FireShot. Marker age is not packet latency. 0=off; no gameplay or protocol change."),
    ECVF_Default);
static bool ShotOriginDebug() { return CVarShotOriginDebug.GetValueOnGameThread() > 0; }
static const TCHAR* const FireReconciliationBuild = TEXT("328-fire-auth-r2");
// Actual RPC funnel markers; stock also sets bNetDelayedShot.
static TSet<const AUTWeaponFix*> FixedRetryWeapons;
static TSet<const AUTWeaponFix*> StockSyncWeapons;

// Rocket primary diagnostics only. This intentionally changes no firing state, timers,
// timestamps, or RPC payloads. Level 1 traces the M1 transaction/cadence lifecycle; level 2
// also traces predicted-projectile delay, charged load/release ownership, and wedge transitions.
// Default 0 for live (restored for the 2026-08-14 328 cut; was 2 during the 328-RC dogfood).
static TAutoConsoleVariable<int32> CVarRocketPrimaryDiag(
    TEXT("ncp.RocketPrimaryDiag"), 0,
    TEXT("Rocket M1 diagnostics: 0=off, 1=refire/event/server/ACK lifecycle, 2=also fake-delay and charged load/release details. Set separately on clients and dedicated servers. Logging only; no behavior change."),
    ECVF_Default);

static FORCEINLINE int32 RocketPrimaryDiagLevel()
{
    return CVarRocketPrimaryDiag.GetValueOnGameThread();
}

static FORCEINLINE bool RocketPrimaryDiagFor(AUTWeaponFix* Weapon, uint8 FireModeNum = 0, int32 RequiredLevel = 1)
{
	const int32 Level = RocketPrimaryDiagLevel();
	return Level >= RequiredLevel
		&& (FireModeNum == 0 || Level >= 2)
		&& Cast<AUTPlusWeap_RocketLauncher>(Weapon) != nullptr;
}

static FORCEINLINE const TCHAR* RocketPrimaryDiagPlayer(AUTWeaponFix* Weapon)
{
	return Weapon && Weapon->GetUTOwner() && Weapon->GetUTOwner()->PlayerState
		? *Weapon->GetUTOwner()->PlayerState->PlayerName : TEXT("?");
}

// "Ghost rocket" fix toggle (default OFF so the build is identical to today until
// flipped). When 1: carry the REAL held-fire state across a weapon switch instead of
// the retry-timer graduation, and clear the server's PendingFire on a genuine release.
// 0 = legacy retry-graduation + :1779-guarded server clear (today's behaviour).
// Runtime-toggleable (rcon) so ONE hub can A/B it live. See StartFire / StopFire /
// PutDown / ServerStopFireFixed. No replicated/RPC change; pairs with ncp.FireDebug.
// Click buffer (ncp.ClickBufferMs): Shock primary only. A same-mode press queued
// to the next legal fire time whose RELEASE arrives inside the configured window
// keeps that release-time view rotation and fires exactly once at the legal time.
// The shot timestamp, muzzle, collision world, target claim, and server ROF remain
// legal-execution-time values; this does not grant extra rewind. 0 = off. The
// effective value is hard-clamped to 40ms even if the cvar is set higher; a
// separate 50ms snapshot-age ceiling leaves 10ms of high-FPS timer slack.
static TAutoConsoleVariable<float> CVarClickBufferMs(
    TEXT("ncp.ClickBufferMs"), 0.0f,
    TEXT("Shock-primary rapid-click reliability: a queued click released while its shot is due within this many ms fires once ")
    TEXT("at the legal time using RELEASE-time aim. Execution time/world/rewind are not backdated. Effective range 0-40ms; 0=off."),
    ECVF_Default);

static constexpr float MaxClickBufferMs = 40.0f;
static constexpr float ClickBufferDispatchSlackSeconds = 0.025f;
static constexpr float MaxBufferedAimAgeSeconds = 0.050f;

// Exact zero rotation is a legitimate aim. This synchronous scope is the
// validity bit for CachedTransactionalRotation; it avoids changing the weapon
// object layout or relying on FRotator::IsZero() as a sentinel.
static TSet<const AUTWeaponFix*> ScopedTransactionalAimWeapons;

/** One server-only accepted request, immediate or waiting for state completion.
 *  Kept outside AUTWeaponFix so the 328 native UObject layout does not change. */
struct FDeferredEquipFireContext
{
	bool bShotDispatched = false;
	bool bReleaseSeen = false;
	uint8 FireMode = 0;
	float ResolvedZOffset = 0.f;
	float ServerAcceptTime = 0.f;
	int32 FireEventIndex = INDEX_NONE;
	uint32 Generation = 0;
	float ClientTimestamp = 0.f;
	FRotator ClientViewRot = FRotator::ZeroRotator;
	TWeakObjectPtr<AUTCharacter> Owner;
	TWeakObjectPtr<AUTCharacter> ClientHitChar;
	FVector ClientHeadOffset = FVector::ZeroVector;
    FNCFireAnchor Anchor;
    NCFrameShot::FDecision Frame;
    const TCHAR* Source = TEXT("FixedInitial");
    // Preserve the accepted RPC route even when Source becomes DeferredEquip
    // or DeferredStateTail. Diagnostic metadata only; not a client timestamp.
    bool bAcceptedViaRetry = false;
    bool bDeferredEquip = false;
    bool bDeferredState = false;
    // Separate from equip/state-tail replay: no backdated fire-rate credit.
    bool bDeferredRate = false;
    float RateDueTime = 0.f;
    float RateMaxAge = 0.f;
    float RatePredictionTime = 0.f;
    float RateObservedRTTMs = 0.f;
    bool bRateObservedRTTValid = false;
    FVector RateFireOrigin = FVector::ZeroVector;
    FTimerHandle RateTimer;
    bool bDispatchReady = false;
    TWeakObjectPtr<UUTWeaponState> ExpectedFiringState;
    TWeakObjectPtr<UUTWeaponState> WaitingState;
};

static TMap<TWeakObjectPtr<AUTWeaponFix>, FDeferredEquipFireContext> DeferredEquipFireContexts;
static TMap<TWeakObjectPtr<AUTWeaponFix>, uint32> DeferredEquipFireGenerations;
// Release cleanup is owned by a cycle, independently of server reservations.
static TMap<TWeakObjectPtr<AUTWeaponFix>, uint64> DeferredActiveGenerations;
static uint64 NextDeferredActiveGeneration = 1;
static TMap<TWeakObjectPtr<AUTWeaponFix>, FDeferredEquipFireContext> FollowingRateFireContexts;
static uint32 NextDeferredEquipFireGeneration = 1;

static TAutoConsoleVariable<float> CVarServerRateQueueMs(
    TEXT("ncp.ServerRateQueueMs"), 100.f,
    TEXT("Server-only ordinary transactional shot reservation for arrival compression. 0=legacy rejection. Hard maximum 100ms, further limited to half refire; no catch-up burst."),
    ECVF_Default);
static constexpr float ServerRateMaxAgeSeconds = 0.250f;
// Actual dispatch, not the rhythm-compensated logical LastFireTime.
static TMap<TWeakObjectPtr<AUTWeaponFix>, TArray<float>> ServerActualFireTimes;

static float ServerRateReservationDelay(float Now, float LogicalLast, float ActualLast,
    float Refire, float ConfiguredMs)
{
    if (!FMath::IsFinite(Now) || !FMath::IsFinite(LogicalLast)
        || !FMath::IsFinite(ActualLast) || !FMath::IsFinite(Refire)
        || !FMath::IsFinite(ConfiguredMs) || Refire <= 0.f || LogicalLast <= 0.f)
        return 0.f;
    const float Limit = FMath::Min(FMath::Clamp(ConfiguredMs, 0.f, 100.f) * 0.001f, Refire * 0.5f);
    const float Delay = FMath::Max(LogicalLast, ActualLast) + Refire - Now;
    return Delay > 0.f && Delay <= Limit + SMALL_NUMBER ? Delay : 0.f;
}

// Stack-scoped payload only while the accepted shot executes. No later stream
// tick or unrelated weapon can inherit a saved origin or extra rewind.
struct FServerRateDispatchScope;
static TMap<const AUTWeaponFix*, const FServerRateDispatchScope*> ServerRateDispatchScopes;
struct FServerRateDispatchScope
{
    const AUTWeaponFix* Weapon;
    const FDeferredEquipFireContext* Context;
    const FServerRateDispatchScope* Previous = nullptr;
    float QueueAge = 0.f;
    FServerRateDispatchScope(const AUTWeaponFix* InWeapon, const FDeferredEquipFireContext* InContext, float Now)
        : Weapon(InWeapon), Context(InContext)
    {
        if (Context && Context->bDeferredRate)
        {
            QueueAge = FMath::Max(0.f, Now - Context->ServerAcceptTime);
        }
        const FServerRateDispatchScope* const* Old = ServerRateDispatchScopes.Find(Weapon);
        Previous = Old ? *Old : nullptr;
        ServerRateDispatchScopes.Add(Weapon, this);
    }
    ~FServerRateDispatchScope()
    {
        if (Previous) ServerRateDispatchScopes.Add(Weapon, Previous);
        else ServerRateDispatchScopes.Remove(Weapon);
    }
};
static const FServerRateDispatchScope* FindServerRateDispatch(const AUTWeaponFix* Weapon)
{
    const FServerRateDispatchScope* const* Entry = ServerRateDispatchScopes.Find(Weapon);
    return Entry && (*Entry)->Context && (*Entry)->Context->bDeferredRate ? *Entry : nullptr;
}

// A stack-only snapshot keeps origin, raw rewind and all render checks on one
// accepted shot. Anchor age already includes any server reservation wait.
struct FFireAnchorScope;
static TMap<const AUTWeaponFix*, const FFireAnchorScope*> FireAnchorScopes;
struct FFireAnchorScope
{
    const AUTWeaponFix* Weapon;
    const FNCFireAnchor* Anchor;
    const FFireAnchorScope* Previous = nullptr;
    float Extra = 0.f;
    bool bApplied = false;
    FFireAnchorScope(const AUTWeaponFix* InWeapon, const FNCFireAnchor& InAnchor, float Now)
        : Weapon(InWeapon), Anchor(&InAnchor)
    {
        bApplied = InAnchor.bEnforce && NCFireAnchor::Mode() == 2 && NCFireAnchor::Dispatch(InAnchor, Now, Extra);
        const FFireAnchorScope* const* Old = FireAnchorScopes.Find(Weapon);
        Previous = Old ? *Old : nullptr;
        // Even an unanchored nested shot masks its parent's epoch and origin.
        FireAnchorScopes.Add(Weapon, this);
    }
    ~FFireAnchorScope()
    {
        if (Previous) FireAnchorScopes.Add(Weapon, Previous);
        else FireAnchorScopes.Remove(Weapon);
    }
};
static const FFireAnchorScope* FindFireAnchor(const AUTWeaponFix* Weapon)
{
    const FFireAnchorScope* const* Found = FireAnchorScopes.Find(Weapon);
    return Found && (*Found)->bApplied ? *Found : nullptr;
}

static uint32 AllocateDeferredEquipFireGeneration()
{
	const uint32 Result = NextDeferredEquipFireGeneration++;
	if (NextDeferredEquipFireGeneration == 0)
	{
		NextDeferredEquipFireGeneration = 1;
	}
	return Result;
}

// Synchronous observation only. A timestamp is not a spawn ledger; the spawn
// hook below records actual SpawnActor results independently of FireShot.
struct FNCFireObservation;
static TMap<const AUTWeaponFix*, FNCFireObservation*> FireObservations;
struct FNCFireObservation
{
    const AUTWeaponFix* Weapon;
    const TCHAR* Source;
    uint8 Mode;
    int32 Event;
    uint32 Generation;
    int32 Attempts = 0;
    int32 Spawns = 0;
    int32 OriginQueries = 0;
    const TCHAR* AcceptedRoute = TEXT("untracked");
    float AcceptTime = -1.f;
    FNCFireObservation* Previous = nullptr;
    bool bEnabled;
    FNCFireObservation(const AUTWeaponFix* InWeapon, const TCHAR* InSource,
        uint8 InMode, int32 InEvent, uint32 InGeneration)
        : Weapon(InWeapon), Source(InSource), Mode(InMode), Event(InEvent),
          Generation(InGeneration), bEnabled(FireProvenance() || ShotOriginDebug())
    {
        if (bEnabled)
        {
            FNCFireObservation** Existing = FireObservations.Find(Weapon);
            Previous = Existing ? *Existing : nullptr;
            FireObservations.Add(Weapon, this);
        }
    }
    ~FNCFireObservation()
    {
        if (bEnabled)
        {
            if (Previous) FireObservations.Add(Weapon, Previous);
            else FireObservations.Remove(Weapon);
        }
    }
};

static void ObserveFireProjectile(AUTWeaponFix* Weapon, uint8 Mode,
    UClass* ProjectileClass, AUTProjectile* Projectile, const TCHAR* Result)
{
    NCFireDiagnostics::Projectile(Weapon, Mode, Projectile, Result);
    if (!FireProvenance() || Weapon->Role != ROLE_Authority) return;
    FNCFireObservation** Entry = FireObservations.Find(Weapon);
    FNCFireObservation* Observation = Entry ? *Entry : nullptr;
    if (Observation && Observation->Mode != Mode) Observation = nullptr;
    if (Observation)
    {
        ++Observation->Attempts;
        if (Projectile) ++Observation->Spawns;
    }
    // Charged direct fire intentionally bypasses AUTWeaponFix::FireShot. It is
    // stock-managed, and has no numbered transactional-primary authorization.
    const TCHAR* Source = Observation ? Observation->Source
        : Cast<UUTWeaponStateFiringChargedRocket_Transactional>(Weapon->GetCurrentState())
            ? TEXT("ChargedDirect") : TEXT("UnscopedProjectile");
    UE_LOG(LogUTWeaponFix, Warning,
        TEXT("[NCFireAuth] SPAWN source=%s weapon=%s mode=%d event=%d generation=%u result=%s class=%s projectile=%s pitch=%.3f yaw=%.3f roll=%.3f"),
        Source, *Weapon->GetName(), Mode, Observation ? Observation->Event : INDEX_NONE,
        Observation ? Observation->Generation : 0, Result,
        ProjectileClass ? *ProjectileClass->GetName() : TEXT("null"),
        Projectile ? *Projectile->GetName() : TEXT("null"),
        Projectile ? Projectile->GetActorRotation().Pitch : 0.f,
        Projectile ? Projectile->GetActorRotation().Yaw : 0.f,
        Projectile ? Projectile->GetActorRotation().Roll : 0.f);
}

static FORCEINLINE bool IsShockPrimaryClickBuffer(AUTWeaponFix* Weapon, uint8 FireModeNum)
{
    return FireModeNum == 0 && Cast<AUTPlusShockRifle>(Weapon) != nullptr;
}

static FORCEINLINE float GetClickBufferWindowSeconds()
{
    return FMath::Clamp(CVarClickBufferMs.GetValueOnGameThread(), 0.0f, MaxClickBufferMs) * 0.001f;
}

static FORCEINLINE bool HasScopedTransactionalAim(const AUTWeaponFix* Weapon)
{
    return ScopedTransactionalAimWeapons.Contains(Weapon);
}

static FORCEINLINE bool IsImmediateEquipFireState(const UUTWeaponState* State)
{
	return State != nullptr
		&& !State->IsA(UUTWeaponStateZooming::StaticClass())
		&& !State->IsA(UUTWeaponStateFiringChargedRocket_Transactional::StaticClass())
		&& !State->GetName().Contains(TEXT("Charged"));
}

static TAutoConsoleVariable<float> CVarMouseDebounceCap(
    TEXT("ncp.MouseDebounceCap"), 0.01f,
    TEXT("Client cap (seconds) on every weapon's MouseDebounceWindow: effective window = min(weapon BP value, this). ")
    TEXT("Default 0.01 (2026-07-17): the BP 30ms default eats REAL clicks on modern mice — optical switches (Viper V3/")
    TEXT("DeathAdder V3) cannot bounce at all, mechanical mice already debounce in firmware (4-8ms), and a fast tap-firer's ")
    TEXT("release->press gap dips under 30ms (high duty cycle; frame quantization stops padding it at high fps). Eaten ")
    TEXT("click = 'my weapon didn't fire'; a rare double-event just gets absorbed by the server ROF gate — so bias small. ")
    TEXT("10ms still covers degraded switches + keeps scroll-wheel notch trains coalescing as held intent. ")
    TEXT("0 = debounce fully off; -1 = no cap (pure BP values, pre-2026-07-17 behaviour)."),
    ECVF_Default);

static TAutoConsoleVariable<int32> CVarGhostFix(
    TEXT("ncp.GhostFix"), 0,
    TEXT("Ghost-rocket-on-weapon-switch fix: 1=carry real held-fire across a switch, 0=legacy. KNOWN ISSUE (live-confirmed 2026-07-05): 1 BREAKS consecutive held weapon switches (per-weapon held flag never arms on auto-fired weapons) — DO NOT ENABLE until the pawn-level v2. Off by default."),
    ECVF_Default);

static FORCEINLINE bool GhostFix()
{
    return CVarGhostFix.GetValueOnGameThread() > 0;
}

// Ghost-rocket first fix (2026-07-22): a received ServerStopFireFixed always clears that
// mode's pawn PendingFire, regardless of the weapon's current state. Restores the stock
// EndFiringSequence semantics (stock clears unconditionally, UTWeapon.cpp:817) that the
// state-gated clear in ServerStopFireFixed lost: a release whose Stop landed while this
// weapon was Unequipping/Equipping/Active left the server's PendingFire latched, and stock
// UUTWeaponStateActive::BeginState then auto-fired the NEXT weapon on equip — the
// authoritative ghost rocket/flak. Safe for hold-through-switch: every client StopFire
// path that emits this RPC has already cleared the client's own PendingFire for the mode
// (in-state EndFiringSequence, the out-of-state else-branch, or the charged Super path),
// and a held switch emits no Stop at all — so this only ever converges server state to
// what the client already applied. Independent of ncp.GhostFix (per-weapon held
// prototype, known broken, stays off). 0 = legacy state-gated clear (kill switch).
static TAutoConsoleVariable<int32> CVarStopClearsPending(
    TEXT("ncp.StopClearsPending"), 1,
    TEXT("Server honors every received Stop: 1=always clear that mode's pawn PendingFire in ServerStopFireFixed regardless of weapon state (default; fixes the authoritative ghost rocket on release-during-switch), 0=legacy state-gated clear (kill switch)."),
    ECVF_Default);

static FORCEINLINE bool StopClearsPending()
{
    return CVarStopClearsPending.GetValueOnGameThread() > 0;
}

// Held-beam stall fix (shock "hold M1, nothing comes out"). A cross-mode press landing
// inside the other mode's firing cycle used to be dropped with NO retry — input is
// edge-triggered, so a HELD button never re-fires the request and the beam stalls until
// re-press. Deterministic repro (captured [FireDbg] 2026-07-05): hold M2 to the edge of
// the 2nd core, release, immediately hold M1. 1 = schedule the same retry the same-mode
// cooldown path uses (fires at cycle end; released tap auto-cancels via StopFire's
// unconditional retry-clear). 0 = legacy drop. Client-side, no replication, no bump.
static TAutoConsoleVariable<int32> CVarCrossModeRetry(
    TEXT("ncp.CrossModeRetry"), 1,
    TEXT("Cross-mode held-fire retry (fixes the held-M1 shock beam stall after a ball): 1=queue a retry at the current cycle's end (default), 0=restore the legacy drop (kill-switch). A still-active arm transfers to Pawn PendingFire only when PutDown begins; a release cancels the timer first."),
    ECVF_Default);

static FORCEINLINE bool CrossModeRetry()
{
    return CVarCrossModeRetry.GetValueOnGameThread() > 0;
}

static TAutoConsoleVariable<int32> CVarInstagibSharedHold(
    TEXT("ncp.InstagibSharedHold"), 1,
    TEXT("Preserve held fire when the other identical Instagib beam mode is pressed. "
         "1=enabled, 0=legacy cross-mode behavior. Normal Shock/core modes are unaffected."),
    ECVF_Default);

static TAutoConsoleVariable<int32> CVarFlushMoveBeforePrecisionFire(
    TEXT("ncp.FlushMoveBeforePrecisionFire"), 1,
    TEXT("Submit fresh queued movement before Shock/Instagib/Sniper hitscan fire. Client-only, existing 328 messages. 0 disables."),
    ECVF_Default);

static TAutoConsoleVariable<int32> CVarAlwaysSendFireZ(
    TEXT("ncp.AlwaysSendFireZ"), 1,
    TEXT("Always encode client eye height in the existing 328 fire Z byte. Client-only. 0 restores omission near BaseEyeHeight."),
    ECVF_Default);

static uint8 EncodeClientFireZOffset(float RawOffset, float DefaultOffset, bool bAlwaysSend)
{
    // Zero is the legacy 'use server default' sentinel, not an explicit height.
    // Retain the existing one-unit codec; invalid view data falls back safely.
    if (!FMath::IsFinite(RawOffset)
        || (!bAlwaysSend && FMath::IsNearlyEqual(RawOffset, DefaultOffset, 1.f)))
    {
        return 0;
    }
    return (uint8)FMath::Clamp(RawOffset + 127.5f, bAlwaysSend ? 1.f : 0.f, 255.f);
}

static TAutoConsoleVariable<float> CVarVisualHitscanClaimTolerance(
    TEXT("ncp.VisualHitscanClaimTolerance"), 4.0f,
    TEXT("Client-only extra radius (units) when confirming an actor-capsule hit against the rendered-position capsule. Default: 4."),
    ECVF_Default);

static TAutoConsoleVariable<int32> CVarVisualHitscanClaimDebug(
    TEXT("ncp.VisualHitscanClaimDebug"), 0,
    TEXT("Client rendered-capsule claim diagnostics: 0=off, 1=rejections, 2=all actor-capsule candidates."),
    ECVF_Default);

// Server-live exact-hitscan validation tuning. These are deliberately separate
// from the legacy per-weapon FudgeFactorMs/HitScanPadding fields: the former is
// also used by projectile presentation, while the latter was bypassed by the
// hardcoded moving-target primary pad below. Client values have no authority.
static TAutoConsoleVariable<float> CVarHitscanFudgeMs(
    TEXT("ncp.HitscanFudgeMs"), 10.0f,
    TEXT("Full-RTT buffer subtracted before halving server-observed RTT for hitscan target rewind, ms. ")
    TEXT("10 means a 5ms-newer-than-half-RTT primary epoch. Server-authoritative; live rollback: 20."),
    ECVF_Default);

// The old default-mode sentinel accidentally kept this experimental origin
// shift dormant. Keep corrected mode resolution, but preserve shipped projectile
// origins unless a server explicitly opts into testing the rewind.
static TAutoConsoleVariable<int32> CVarProjectileOriginRewind(
	TEXT("ncp.ProjectileOriginRewind"), 0,
	TEXT("Server projectile shooter-origin rewind: 1=shift to historical shooter position, 0=stock origin (default)."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarHitscanPrimaryPadding(
    TEXT("ncp.HitscanPrimaryPadding"), 40.0f,
    TEXT("Extra radius (uu) for the specifically client-claimed moving target at the primary hitscan epoch. ")
    TEXT("Stationary targets continue to use HitScanPaddingStationary. Server-authoritative; live."),
    ECVF_Default);

static TAutoConsoleVariable<float> CVarHitscanSearchPadding(
    TEXT("ncp.HitscanSearchPadding"), 40.0f,
    TEXT("Extra radius (uu) at each claimed-target hitscan time-search fallback rung. ")
    TEXT("Server-authoritative; live rollback: 45."),
    ECVF_Default);

static TAutoConsoleVariable<float> CVarHitscanSlideSearchExtraMs(
    TEXT("ncp.HitscanSlideSearchExtraMs"), 15.0f,
    TEXT("Additional claimed-target older-history search budget (ms, clamped 0-15) "
        "used only when server posture history proves that outer epoch was floor-sliding. "
        "The outer rung requires ACK timing and continuous non-teleport history and gets "
        "no search padding. 0 restores the standard +/-45ms search."),
    ECVF_Default);

// =========================================================================
// RESCUE LEAD GATE (time search) — a CREDITED-POSITION displacement gate,
// not an aim judge. Each accepted time-search rung credits a historical
// capsule position; the gate bounds how far that position may sit ahead of
// the render-epoch estimate (halfRTT + ncp.HitAttribRenderExtraMs), measured
// along the target's HISTORICAL motion between the two epochs. It carries no
// shot-ray term: two shots at the same target get the same verdict, and for
// steady movement the quantity approximates target speed x epoch gap, so the
// cap is also a de-facto speed threshold (~1150 uu/s at 40uu under default
// epochs; dodges block, runs pass). Ray-relative telemetry (rescueRayAheadUU,
// rescueRenderMissUU) is logged per shot so a shadow night can separate
// rendered-body aim from leading aim BEFORE enforcement is trusted; the
// 2026-08 pug corpus (386 rescues, 95% crediting positions ahead of render,
// honest ping-spike recoveries near zero) is the motivating prior, not the
// calibration — the shadow fields are. Above the 250ms rewind cap the
// validation/render epoch gap grows with RTT and honest fast movement can
// exceed the cap; that is a deliberate bound on extreme-latency rescues.
// Primary and padding acceptance are untouched.
// =========================================================================
static TAutoConsoleVariable<int32> CVarHitscanRescueLeadGate(
    TEXT("ncp.HitscanRescueLeadGate"), 0,
    TEXT("Per-rung credited-position lead gate on the claimed-target time search: 0=shadow ")
    TEXT("(default; verdicts appear as rescueLead= fields on [HitAttrib] lines, which ")
    TEXT("require ncp.HitAttribDebug=1 — no behavior change), 1=enforce (a rung crediting ")
    TEXT("a position more than ncp.HitscanMaxRescueLeadUU ahead of the render-epoch ")
    TEXT("estimate is skipped; deeper rungs may still accept, otherwise the claimed-target ")
    TEXT("search yields nothing and any primary/world result stands). No RTT measurement = ")
    TEXT("fail closed. Server-side only; flippable live."),
    ECVF_Default);

static TAutoConsoleVariable<float> CVarHitscanMaxRescueLeadUU(
    TEXT("ncp.HitscanMaxRescueLeadUU"), 40.0f,
    TEXT("Maximum distance (uu) a time-search rung's credited capsule position may sit ")
    TEXT("ahead of the render-epoch estimate, along the target's historical motion. Also ")
    TEXT("acts as a speed threshold (~cap/epoch-gap uu/s) for steady movers. Calibrate ")
    TEXT("from shadow-night rescueLeadUU data before enforcing. Default: 40."),
    ECVF_Default);

// =========================================================================
// HIT-ATTRIBUTION TELEMETRY (read-only, log-only).
// Server: one [HitAttrib] line per validated hitscan, attributing the
// acceptance route: bare rewound-capsule hit vs claim-conditional forgiveness
// (moving/stationary padding, bidirectional time search) vs miss. Client: one
// [HitAttrib.Client] line per claim-capable shot with the anchor pre-trace
// result, the rendered-vs-anchor visual offset, and the claim actually sent.
// Exists to answer which route grants "gifted" hits landing ahead of the
// rendered model at low ping. Changes no validation behavior at any setting.
// Default 0 for live (restored for the 2026-08-14 328 cut; was 1 during the
// 328-RC dogfood — SERVER-ADMINS.md documents the live default).
// =========================================================================
static TAutoConsoleVariable<int32> CVarHitAttribDebug(
    TEXT("ncp.HitAttribDebug"), 0,
    TEXT("Hitscan acceptance attribution: 0=off, 1=log one [HitAttrib] line per server-validated shot and one [HitAttrib.Client] line per client claim decision."),
    ECVF_Default);

// The server cannot see what the shooter's client actually rendered, so the
// exact-hitscan unclaimed render gate and leadUU telemetry approximate that
// position as GetRewindLocation(halfRTT + this many ms). Keep this estimate
// independent from Link/Minigun's claimless render-authority estimate below:
// those modes use a different client proxy-prediction path and need to be
// calibrated without moving the Shock/Sniper acceptance epoch.
static TAutoConsoleVariable<float> CVarHitAttribRenderExtraMs(
    TEXT("ncp.HitAttribRenderExtraMs"), 30.0f,
    TEXT("Estimated render latency beyond half-RTT for the unclaimed exact-hitscan render gate and [HitAttrib], ms. Does not affect Link/Minigun render authority. Default: 30."),
    ECVF_Default);

// =========================================================================
// UNCLAIMED-HIT RENDER CHECK — the "fix the server claim" gate.
// Phase-1 attribution (LA dogfood 2026-07-26) showed the gifted leading-edge
// hits arrive as route=primary-rewind-unclaimed: the shooter's client crossed
// NOTHING (claimSent=none) yet the server's under-rewound capsule was hit.
// Rather than hard-requiring claim presence (the reverted 2026-07-18 gate —
// it starved shooters whose claims are lost or unproduceable), the server
// checks an estimate: an UNCLAIMED exact-hitscan pawn hit must also cross the
// capsule at halfRTT + ncp.HitAttribRenderExtraMs, plus slack. Require bracketed
// position and posture history; a fallback location/current posture is not
// evidence. This cannot prove the client's actual mesh/smoothing state.
// Claimed routes (primary/padding/time-search) are untouched. Applies only to
// remote human shooters on claim-capable modes (bots/spread never claim).
// =========================================================================
static TAutoConsoleVariable<int32> CVarUnclaimedRenderGate(
    TEXT("ncp.UnclaimedRenderGate"), 1,
    TEXT("Unclaimed exact-hitscan pawn hits require continuous position history, known historical posture, and intersection with the estimated render-time capsule: 1=enforce (default; failures demote to world impact), 0=shadow kill switch (verdict logged via ncp.HitAttribDebug). Server-side only; claimed routes unaffected."),
    ECVF_Default);

static TAutoConsoleVariable<float> CVarUnclaimedRenderSlack(
    TEXT("ncp.UnclaimedRenderSlack"), 20.0f,
    TEXT("Extra radius (uu) forgiven by the unclaimed render-time check, absorbing render-lag estimate error and ping jitter. Default: 20."),
    ECVF_Default);

// Exploratory timing uncertainty probe, not an acceptance window. Only runs
// with HitAttribDebug, and only after the central unclaimed check passes.
// There is deliberately no enforcement setting for neighboring-time verdicts.
static TAutoConsoleVariable<float> CVarUnclaimedRenderProbeMs(
    TEXT("ncp.UnclaimedRenderProbeMs"), 10.0f,
    TEXT("Diagnostic ONLY: with ncp.HitAttribDebug=1, test the same unclaimed target this many ms younger and older than the passing central render sample. 0=off; clamped to 0..50, default 10 per side. Logs agreement/unknown evidence; NEVER changes hit acceptance."),
    ECVF_Default);

// Render-authoritative targeting for opted-in claim-INCAPABLE fire (the Link
// beam's per-tick re-traces and Minigun spread bullets). Those modes can never
// provide a client target claim. Testing BOTH raw validation history and the
// estimated render-time history creates two separate acceptance lobes: a target
// can be hit at a server-history position the shooter was never shown. With this
// enabled, the render-time capsule REPLACES the raw capsule as the sole target-
// selection sample. The ray, world-geometry clipping, timing estimate, and
// target choice remain server-owned — this is not client-side hit detection.
// The legacy cvar/method names are retained for live rollback and config
// compatibility. Weapons opt in via AUTWeaponFix::SupportsRenderCredit().
static TAutoConsoleVariable<int32> CVarRenderCredit(
    TEXT("ncp.RenderCredit"), 1,
    TEXT("Opted-in claim-incapable fire (Link beam, Minigun) selects targets only at the estimated render-time capsule: 1=render-authoritative (default), 0=raw rewind only (live rollback). Server-side only; flippable live."),
    ECVF_Default);

// Link beam and Minigun primary cannot attach a per-tick target claim, and the
// client proxy path used while holding those weapons forward-simulates remote
// characters. Its residual presentation delay is therefore not the same value
// calibrated for unclaimed Shock/Sniper shots above. The current 50ms movement
// smoothing setting is an exponential correction window, not a fixed 50ms
// interpolation buffer; character proxies also extrapolate between replicated
// updates. Start with 15ms as a conservative residual estimate and keep this
// server-live CVar separate so Link/Minigun tuning cannot silently change exact
// hitscan registration. The half-RTT term still represents the age of the
// client aim state when it reaches the server.
static TAutoConsoleVariable<float> CVarRenderCreditExtraMs(
    TEXT("ncp.RenderCreditExtraMs"), 15.0f,
    TEXT("Estimated presentation delay beyond half server-observed RTT for render-authoritative Link beam and Minigun primary targeting, ms. Independent of ncp.HitAttribRenderExtraMs. Default: 15."),
    ECVF_Default);

static TAutoConsoleVariable<float> CVarRenderCreditSlack(
    TEXT("ncp.RenderCreditSlack"), 0.0f,
    TEXT("Extra radius (uu) around the render-authoritative capsule for opted-in claimless fire. Deliberately 0 by default; widen only with evidence."),
    ECVF_Default);

bool AUTWeaponFix::GetServerObservedRTTMs(const AUTPlayerController* ShooterPC,
    float& OutRTTMs)
{
    OutRTTMs = 0.f;
    // UT's ExactPing is reported back through an RPC whose validation accepts
    // any float. Prefer the server connection's ACK-derived RTT so a modified
    // client cannot select its own target-history epoch. AvgLag initializes to
    // 9999; report "unavailable" until the server has a measurement so each
    // caller can reject or deliberately use a zero base epoch.
    if (ShooterPC != nullptr)
    {
        const UNetConnection* Connection = ShooterPC->GetNetConnection();
        if (Connection != nullptr && Connection->AvgLag >= 0.f && Connection->AvgLag < 5.f)
        {
            OutRTTMs = Connection->AvgLag * 1000.f;
            return true;
        }
    }
    return false;
}

float AUTWeaponFix::GetConfiguredHitscanFudgeMs()
{
    return FMath::Max(0.f, CVarHitscanFudgeMs.GetValueOnGameThread());
}

// GetRewindLocation() silently falls back to the oldest/current location when
// the requested time is not bracketed by history. That is acceptable for
// stock-style forgiveness, but not when this sample is the sole authority for
// what a remote shooter was estimated to have rendered. Require a real bracket
// and reject any interval containing a teleport marker.
static bool HasContinuousRenderHistory(AUTCharacter* Target, float RenderTime,
    float ValidationTime, int32& OutOlderIndex, int32& OutNewerIndex)
{
    OutOlderIndex = INDEX_NONE;
    OutNewerIndex = INDEX_NONE;
    if (Target == nullptr || Target->GetWorld() == nullptr)
    {
        return false;
    }
    if (RenderTime <= 0.f)
    {
        return true;
    }

    const TArray<FSavedPosition>& History = Target->SavedPositions;
    if (History.Num() < 2)
    {
        // Preserve the sole available endpoint as a conservative blocker.
        if (History.Num() == 1)
        {
            OutNewerIndex = 0;
        }
        return false;
    }

    const float Now = Target->GetWorld()->GetTimeSeconds();
    const float RenderWorldTime = Now - RenderTime;
    for (int32 Index = History.Num() - 1; Index >= 0; --Index)
    {
        // Match GetRewindLocation()'s strict comparison so the same two
        // samples are treated as the render-time bracket.
        if (History[Index].Time < RenderWorldTime)
        {
            OutOlderIndex = Index;
            break;
        }
    }

    if (OutOlderIndex == INDEX_NONE)
    {
        // Requested epoch predates retained history. We cannot validate a hit,
        // but the oldest available capsule must still occlude farther targets.
        OutNewerIndex = 0;
        return false;
    }
    if (OutOlderIndex == History.Num() - 1)
    {
        // No newer sample exists. A stationary authority anchor is still
        // provable: clamping to it cannot invent a different target position.
        // A moving/changed anchor remains unverifiable and fails closed.
        return !History[OutOlderIndex].bTeleported &&
            (Target->GetActorLocation() - History[OutOlderIndex].Position).IsNearlyZero(0.1f);
    }

    OutNewerIndex = OutOlderIndex + 1;
    if (History[OutOlderIndex].bTeleported || History[OutNewerIndex].bTeleported)
    {
        return false;
    }

    const float IntervalStart = Now - FMath::Max(RenderTime, ValidationTime);
    const float IntervalEnd = Now - FMath::Min(RenderTime, ValidationTime);
    for (int32 Index = 0; Index < History.Num(); ++Index)
    {
        if (History[Index].Time > IntervalEnd)
        {
            break;
        }
        if (History[Index].Time >= IntervalStart && History[Index].bTeleported)
        {
            return false;
        }
    }

    return true;
}

// All state here is local to a server trace. Keep this separate from the
// permissive shared posture helpers used by other validation families.
struct FUnclaimedRenderSample
{
    const TCHAR* Reason = TEXT("na");
    bool bMeasured = false;
    bool bPass = false;
    bool bFloorSliding = false;
    float MissBy = BIG_NUMBER;
    float HalfHeight = 0.f;
    float Radius = 0.f;
};

static FUnclaimedRenderSample EvaluateUnclaimedRenderSample(
    AUTCharacter* Target, float RenderTime, float ValidationTime,
    const FVector& RayStart, const FVector& RayEnd, float TraceRadius, float Slack)
{
    FUnclaimedRenderSample Result;
    // Retain the existing 250ms ceiling without silently substituting another
    // epoch. Neighbor probes also report out-of-range times, never clamp them.
    if (!FMath::IsFinite(RenderTime) || RenderTime < 0.f || RenderTime > 0.25f ||
        !FMath::IsFinite(ValidationTime) || ValidationTime < 0.f)
    {
        Result.Reason = TEXT("invalid-age");
        return Result;
    }

    int32 OlderIndex = INDEX_NONE;
    int32 NewerIndex = INDEX_NONE;
    if (!HasContinuousRenderHistory(Target, RenderTime, ValidationTime,
            OlderIndex, NewerIndex) ||
        (RenderTime > 0.f && (OlderIndex == INDEX_NONE || NewerIndex == INDEX_NONE)))
    {
        // The shared helper allows a stationary newest endpoint for other
        // callers. This gate requires a real bracket for every historical age.
        Result.Reason = TEXT("no-history");
        return Result;
    }

    const ATeamArenaCharacter* const TeamTarget = Cast<ATeamArenaCharacter>(Target);
    float SlideElapsed = 0.f;
    if (TeamTarget == nullptr || !TeamTarget->GetRewindCapsulePosture(RenderTime,
            Result.HalfHeight, Result.bFloorSliding, SlideElapsed))
    {
        // Includes missing posture samples, teleports, and slide transitions.
        // A non-NCP character has no posture history and cannot prove this hit.
        Result.Reason = TEXT("no-posture");
        return Result;
    }

    Result.Radius = Target->GetCapsuleComponent()->GetScaledCapsuleRadius();
    if (!FMath::IsFinite(Result.Radius) || Result.Radius <= 0.f ||
        !FMath::IsFinite(Result.HalfHeight) || Result.HalfHeight <= 0.f ||
        (Result.bFloorSliding &&
            (!FMath::IsFinite(Target->SlideTargetHeight) || Target->SlideTargetHeight <= 0.f)))
    {
        Result.Reason = TEXT("invalid-capsule");
        return Result;
    }

    FVector CapsuleCentre = Target->GetRewindLocation(RenderTime);
    if (Result.bFloorSliding)
    {
        // Match the client rendered-capsule slide shape, bottom-aligned to the
        // RECORDED physical capsule. No live slide state, standing alternative,
        // or SlideGrace expansion. Non-sliding crouch uses recorded half-height.
        CapsuleCentre.Z += Target->SlideTargetHeight - Result.HalfHeight;
        Result.HalfHeight = Target->SlideTargetHeight;
    }
    if (CapsuleCentre.ContainsNaN())
    {
        Result.Reason = TEXT("invalid-capsule");
        return Result;
    }

    FVector ClosestOnRay(0.f);
    FVector ClosestOnCapsule = CapsuleCentre;
    const float EffectiveRadius = FMath::Min(Result.Radius, Result.HalfHeight);
    if (Result.Radius >= Result.HalfHeight)
    {
        ClosestOnRay = FMath::ClosestPointOnSegment(CapsuleCentre, RayStart, RayEnd);
    }
    else
    {
        const FVector Axis(0.f, 0.f, Result.HalfHeight - Result.Radius);
        FMath::SegmentDistToSegmentSafe(RayStart, RayEnd,
            CapsuleCentre - Axis, CapsuleCentre + Axis, ClosestOnRay, ClosestOnCapsule);
    }
    Result.MissBy = FVector::Dist(ClosestOnRay, ClosestOnCapsule) -
        (EffectiveRadius + TraceRadius);
    Result.bMeasured = FMath::IsFinite(Result.MissBy);
    if (!Result.bMeasured)
    {
        Result.Reason = TEXT("invalid-capsule");
        return Result;
    }
    // Radius and SlideTargetHeight are class/current values: only position,
    // physical half-height and slide state are recorded in existing 328 history.
    Result.bPass = Result.MissBy <= Slack;
    Result.Reason = Result.bPass ? TEXT("pass") : TEXT("miss");
    return Result;
}

namespace NCFrameShot
{
    static const NCB6::FBounds* ServerBounds(AUTCharacter* P,float Age)
    {
        if (!P || !P->GetWorld() || !FMath::IsFinite(Age) || Age<=0.f || Age>.25f) return nullptr;
        const auto* Data=NCB6::Worlds.Find(P->GetWorld());
        return Data ? Data->Bounds.Find(P) : nullptr;
    }

    static bool ServerGap(AUTCharacter* P,float Age,FVector& Center)
    {
        const auto* Bounds=ServerBounds(P,Age);
        auto* T=Cast<ATeamArenaCharacter>(P);
        if (!Bounds || !T || !P->GetCapsuleComponent() || !P->UTCharacterMovement ||
            P->UTCharacterMovement->bJustTeleported || P->UTCharacterMovement->bIsFloorSliding ||
            P->SavedPositions.Num()<2 || !T->OrderPostures().Num()) return false;
        const auto& Pose=T->OrderPostures().Last();
        const auto& Last=P->SavedPositions.Last();
        const float Now=P->GetWorld()->GetTimeSeconds();
        return Pose.Time==Last.Time && !Pose.bTeleported && !Pose.bFloorSliding &&
            Pose.HalfHeight==P->GetCapsuleComponent()->GetScaledCapsuleHalfHeight() &&
            !Last.Velocity.ContainsNaN() && !P->GetVelocity().ContainsNaN() &&
            NCB6::ReadGapSample(*Bounds,T,Now,Now-Age,Last.Time,Center);
    }

    // A missing pose can only excuse a bystander. Require all measured and
    // network positions to stay far to one side of both eyes and the muzzle.
    static bool RemoteBlockerClear(AUTWeaponFix* W,AUTCharacter* P,float Age,
        const FVector& From,const FVector& Entry,const FVector& A,const FVector& B,float Radius)
    {
        const auto* Bounds=ServerBounds(P,Age);
        if (!Bounds || !W || W->GetWorld()!=P->GetWorld()) return false;
        float Clearance=0.f;
        return NCB6::OffLane(*Bounds,NCB6::FLane(From,Entry,A,B,Radius),P,W,
            FPlatformTime::Seconds(),Clearance,P->GetWorld()->GetTimeSeconds()-Age);
    }
}

// The first rifle test and the final order check must sample the same lift.
static bool NCFrameLiftSample(AUTWeaponFix* W,AUTCharacter* P,float Age,FVector& Center)
{
    const auto* S=NCFrameShot::Trace;
    return S && S->Weapon==W && S->Decision && S->Order.Mode==5 && !S->Six.bUse &&
        MovementBaseUtility::UseRelativeLocation(P->GetMovementBase()) &&
        NCFrameShot::ServerGap(P,Age,Center);
}

extern bool NCGetHeadCorrectionBand(float&,float&,float&);
#include "NCOrder.inl"
#include "NCLiftContact.inl"

FVector NCFrameHeadBody(AUTWeaponFix* W,AUTCharacter* P,float Age,float& Half)
{
    // The first primary head test used half-RTT while the final test and
    // blockers used the validated frame age. Use the same historical body.
    const auto* S=NCFrameShot::Trace;
    if (S && S->Weapon==W && S->Decision && S->bView && S->bLogged && !S->bBlocked &&
        !S->Six.bUse && S->Order.Mode==5 && S->Order.bClock && S->bClaim &&
        S->Claim.Get()==P && S->Result.Get()==P && S->Decision->Offer.bClaim &&
        S->Decision->Offer.Claim.Get()==P && !S->Decision->Offer.Head.IsZero())
    {
        NCFrameShot::FOrderBody Body;
        bool Still=false,Moving=false,Slide=false;
        if (NCFrameShot::ReadBody5(P,S->Order.Age,Body,Still,Moving,nullptr,false,&Slide) && !Slide)
        {
            Half=Body.Height;
            return Body.Center;
        }
    }
    FVector Center;
    return NCFrameLiftSample(W,P,Age,Center) ? Center : P->GetRewindLocation(Age);
}

#include "NCUpgrade.inl"

static bool ShotIntersectsRenderedCapsule(
    AUTCharacter* Target,
    const FVector& StartLocation,
    const FVector& EndTrace,
    float TraceRadius,
    FVector& OutVisualOffset,
    float& OutMissBy)
{
    OutVisualOffset = FVector::ZeroVector;
    OutMissBy = 0.0f;

    // Fail open if visual data is unavailable: this safeguard must never turn a
    // missing/unregistered mesh into a genuine no-reg.
    if (Target == nullptr || Target->GetMesh() == nullptr || !Target->GetMesh()->IsRegistered() ||
        Target->GetCapsuleComponent() == nullptr)
    {
        return true;
    }

    // Network smoothing moves the mesh relative to the actor/capsule. Remove the
    // character's normal mesh offset to recover the capsule centre that was
    // actually rendered to the shooter.
    const FVector ActorLocation = Target->GetActorLocation();
    const FVector ExpectedMeshLocation =
        ActorLocation + Target->GetActorQuat().RotateVector(Target->GetBaseTranslationOffset());
    OutVisualOffset = Target->GetMesh()->GetComponentLocation() - ExpectedMeshLocation;
    FVector VisualTargetLocation = ActorLocation + OutVisualOffset;
    float ViewRadius = 0.f, ViewHeight = 0.f;
    const bool bFrameBody = NCFrameShot::ApplyBody(Target,VisualTargetLocation,ViewRadius,ViewHeight);
    if (bFrameBody) OutVisualOffset = VisualTargetLocation - ActorLocation;

    float CollisionHeight = bFrameBody ? ViewHeight : Target->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
    if (Target->UTCharacterMovement && Target->UTCharacterMovement->bIsFloorSliding)
    {
        VisualTargetLocation.Z = VisualTargetLocation.Z - CollisionHeight + Target->SlideTargetHeight;
        CollisionHeight = Target->SlideTargetHeight;
    }
    const float CollisionRadius = bFrameBody ? ViewRadius : Target->GetCapsuleComponent()->GetScaledCapsuleRadius();

    FVector ClosestPoint = FVector::ZeroVector;
    FVector ClosestCapsulePoint = VisualTargetLocation;
    if (CollisionRadius >= CollisionHeight)
    {
        ClosestPoint = FMath::ClosestPointOnSegment(VisualTargetLocation, StartLocation, EndTrace);
    }
    else
    {
        const FVector CapsuleSegment(0.0f, 0.0f, CollisionHeight - CollisionRadius);
        FMath::SegmentDistToSegmentSafe(
            StartLocation, EndTrace,
            VisualTargetLocation - CapsuleSegment, VisualTargetLocation + CapsuleSegment,
            ClosestPoint, ClosestCapsulePoint);
    }

    const float BaseRadius = FMath::Min(CollisionRadius, CollisionHeight) +
        TraceRadius;
    const float Distance = FVector::Dist(ClosestPoint, ClosestCapsulePoint);
    OutMissBy = Distance - BaseRadius;
    const float Tolerance = bFrameBody ? 0.f : FMath::Max(0.0f, CVarVisualHitscanClaimTolerance.GetValueOnGameThread());
    return Distance <= BaseRadius + Tolerance;
}

// Return the same geometry-clipped end point used by HitScanTrace's pawn pass.
// The rendered capsule must be in front of client-visible cover before an
// immediate sound is trustworthy. Claims keep their existing path; this extra
// trace is performed only after a client pawn candidate already exists.
static FVector GetPredictedHitsoundTraceEnd(
    UWorld* World,
    AActor* IgnoreActor,
    const FVector& StartLocation,
    const FVector& EndTrace,
    float TraceRadius)
{
    if (World == nullptr)
    {
        return EndTrace;
    }

    FHitResult WorldHit;
    FCollisionQueryParams QueryParams(
        FName(TEXT("PredictedHitsoundWorldClip")), true, IgnoreActor);

    constexpr int32 MaxCosmeticAttachmentSkips = 16;
    int32 CosmeticAttachmentSkips = 0;
    for (;;)
    {
        const bool bWorldHit = (TraceRadius <= 0.0f)
            ? World->LineTraceSingleByChannel(
                WorldHit, StartLocation, EndTrace,
                COLLISION_TRACE_WEAPONNOCHARACTER, QueryParams)
            : World->SweepSingleByChannel(
                WorldHit, StartLocation, EndTrace, FQuat::Identity,
                COLLISION_TRACE_WEAPONNOCHARACTER,
                FCollisionShape::MakeSphere(TraceRadius), QueryParams);

        if (!bWorldHit || !WorldHit.bBlockingHit)
        {
            return EndTrace;
        }

        AUTWeaponAttachment* CosmeticAttachment =
            Cast<AUTWeaponAttachment>(WorldHit.GetActor());
        if (CosmeticAttachment == nullptr ||
            CosmeticAttachmentSkips >= MaxCosmeticAttachmentSkips)
        {
            return WorldHit.Location;
        }

        QueryParams.AddIgnoredActor(CosmeticAttachment);
        ++CosmeticAttachmentSkips;
    }
}

// Client prediction is intentionally stricter than hit claiming. A claim can
// still be corrected or rejected by the authority, but an immediate sound
// cannot be taken back. Keep edge contacts and targets the server is already
// guaranteed to reject on the authoritative-sound path.
static bool IsHighConfidencePredictedHitsoundTarget(const AUTCharacter* Target)
{
    return Target != nullptr &&
        !Target->IsDead() &&
        Target->Health > 0 &&
        Target->bCanBeDamaged &&
        !Target->bSpawnProtectionEligible;
}

// Require the hitscan ray to pass this far inside the rendered capsule before
// producing speculative audio. This is separate from (and deliberately more
// conservative than) ncp.VisualHitscanClaimTolerance: edge claims still reach
// the server and receive an authoritative sound if accepted.
static constexpr float PredictedHitsoundCapsuleInset = 4.0f;

// =========================================================================
// PROJECTILE DIRECT-HIT LAG COMPENSATION (rocket + flak shell) — server-only.
// Validates a client's direct-hit claim by finding, in the target's rewound
// history, the instant its capsule sat at the client-reported ClaimedHitLocation,
// then confirming the REAL projectile actually passed through that point
// (server owns the hit decision). See ServerProjectileHitClaim_Implementation.
// =========================================================================
static TAutoConsoleVariable<int32> CVarRocketLagComp(
    TEXT("ut.RocketLagComp"),
    1,
    TEXT("Server switch for projectile direct-hit lag compensation (rocket/flak shell).\n")
    TEXT("1 = on (default), 0 = present-time only. Requires bEnableProjectileRewind on the\n")
    TEXT("weapon so clients are actually sending claims."),
    ECVF_Default
);
static TAutoConsoleVariable<float> CVarRocketLagCompMaxWindowMs(
    TEXT("ut.RocketLagCompMaxWindowMs"),
    200.0f,
    TEXT("Max rewind/lookback window in ms, applied at any ping. Bounds 'shot behind cover'\n")
    TEXT("(keep <= the hitscan rewind envelope) and naturally degrades compensation once a\n")
    TEXT("shooter's RTT exceeds it. Full coverage holds for RTT up to ~window/1.1. Pairs with\n")
    TEXT("ut.RocketLagCompGraceMs (keep them matched; both ~= the ping cutoff)."),
    ECVF_Default
);
// Grace buffer: how long a RESOLVED (exploded) rocket/flak shell is retained so a claim that
// arrives after the server projectile is already gone (the close-range timing race, where the
// claim is ~one shooter-RTT late) can still rewind-rescue. Match to ut.RocketLagCompMaxPingMs.
// 0 disables the grace path entirely (kill switch -> live-projectile-only, the pre-grace behavior).
static TAutoConsoleVariable<float> CVarRocketLagCompGraceMs(
    TEXT("ut.RocketLagCompGraceMs"),
    200.0f,
    TEXT("Grace buffer (ms) for retaining a resolved rocket/flak shell so a late claim can still\n")
    TEXT("rewind-rescue (close-range timing race). Match ut.RocketLagCompMaxPingMs. 0 = disabled."),
    ECVF_Default
);
static TAutoConsoleVariable<float> CVarRocketLagCompMaxPingMs(
    TEXT("ut.RocketLagCompMaxPingMs"),
    150.0f,
    TEXT("Reject direct-hit claims from shooters whose RTT (ms) exceeds this. Anti-abuse cutoff.\n")
    TEXT("150 covers Israel/EU->NYC (~143ms). Matched to MaxWindowMs/GraceMs (both 200)."),
    ECVF_Default
);

// Projectile-rewind claim diagnostics. These can be high-volume on a live server, so keep
// them opt-in just like ncp.RocketPairDebug and ncp.ShockDebug. Gameplay validation and
// rewind decisions are unchanged when logging is disabled.
static TAutoConsoleVariable<int32> CVarRocketLagCompDebug(
    TEXT("ut.RocketLagCompDebug"),
    0,
    TEXT("Projectile rewind claim diagnostics. 0=off (default), 1=claim/rejection/save logs."),
    ECVF_Default
);

static FORCEINLINE bool RocketLagCompDbg()
{
    return CVarRocketLagCompDebug.GetValueOnGameThread() > 0;
}

// ── Slide-posture grace for hit validation ─────────────────────────────────
// A floor slide shrinks the authoritative capsule THE SAME FRAME it starts
// (bWantsToCrouch |= bIsFloorSliding), but the shooter's screen keeps a
// mostly-standing body for one replication interp (~50-100ms) plus the animBP
// blend-in (~150-250ms). Position rewind cannot fix this: it reconstructs WHERE
// the target was, never WHAT SHAPE. Slide posture, unlike posture in general,
// IS reconstructible after the fact — PerformFloorSlide re-stamps
// FloorSlideTapTime at true slide start (landing slides included), so the slide
// age at the claimed moment is (movement-time now - tap time) - rewind.
static TAutoConsoleVariable<float> CVarSlideGraceMs(
    TEXT("ncp.SlideGraceMs"),
    250.0f,
    TEXT("Grace window (ms) after a floor slide starts during which hitscan AND projectile\n")
    TEXT("rewind validation test the standing capsule envelope instead of the slide capsule, covering the\n")
    TEXT("replication interp + slide anim blend-in still on the shooter's screen.\n")
    TEXT("0 = off (always the slide capsule, the pre-grace behavior)."),
    ECVF_Default
);

bool AUTWeaponFix::IsLiveHitscanTarget(const AUTCharacter* Target)
{
    // bHidden is intentional: ping-compensated spawn uses it to mark a live
    // pawn that must not be shootable until reveal. Feign death does not hide
    // the character actor; it only disables the capsule's query collision.
    if (Target == nullptr || Target->IsDead() || Target->IsPendingKillPending() ||
        Target->bHidden)
    {
        return false;
    }

    // Manual hitscan uses capsule geometry directly, independent of the
    // component's collision state. A live feigning player is ragdolled with a
    // NoCollision capsule and must remain hittable; collision-state filtering
    // here would turn the FeignDeath console command into hitscan immunity.
    return Target->GetCapsuleComponent() != nullptr;
}

void AUTWeaponFix::ApplySlidePostureForValidation(const AUTCharacter* Target,
    float RewindTime, FVector& InOutTargetLocation, float& InOutCollisionHeight)
{
    if (Target == nullptr || Target->UTCharacterMovement == nullptr ||
        !Target->UTCharacterMovement->bIsFloorSliding)
    {
        return;
    }

    const float GraceSeconds =
        FMath::Max(0.f, CVarSlideGraceMs.GetValueOnGameThread() * 0.001f);
    // Slide age at the claimed moment, not at validation time: the claim is
    // RewindTime in the past. Negative = target had not even started sliding at
    // the claimed moment, which the standing envelope also covers.
    const float SlideElapsedAtClaim =
        (Target->UTCharacterMovement->GetCurrentMovementTime() -
            Target->UTCharacterMovement->FloorSlideTapTime) - RewindTime;
    if (GraceSeconds > 0.f && SlideElapsedAtClaim < GraceSeconds)
    {
        // Bottom-aligned standing envelope. Raising the (already crouch-shrunk)
        // live capsule centre by (standing - live) covers BOTH regimes a rewound
        // location can be in: its top reaches a pre-shrink standing head exactly,
        // its bottom keeps the post-shrink feet. Standing strictly contains the
        // slide capsule (same radius, greater half-height), so one test suffices.
        const ACharacter* DefaultChar =
            Target->GetClass()->GetDefaultObject<ACharacter>();
        const float StandingHalfHeight =
            (DefaultChar != nullptr && DefaultChar->GetCapsuleComponent() != nullptr)
            ? DefaultChar->GetCapsuleComponent()->GetScaledCapsuleHalfHeight()
            : InOutCollisionHeight;
        if (StandingHalfHeight > InOutCollisionHeight)
        {
            InOutTargetLocation.Z += StandingHalfHeight - InOutCollisionHeight;
            InOutCollisionHeight = StandingHalfHeight;
        }
        return;
    }

    // Established slide (or grace disabled): the classic bottom-aligned shrink.
    InOutTargetLocation.Z =
        InOutTargetLocation.Z - InOutCollisionHeight + Target->SlideTargetHeight;
    InOutCollisionHeight = Target->SlideTargetHeight;
}

int32 AUTWeaponFix::GetTargetProjectileTickRate()
{
    int32 TargetHz = CVarProjectileTickRate.GetValueOnGameThread();
    return FMath::Clamp(TargetHz, 120, 720);
}

static int32 GetClampedProjectileHz()
{
    int32 TargetHz = CVarProjectileTickRate.GetValueOnGameThread();
    return FMath::Clamp(TargetHz, 120, 720);
}





//extern FCollisionResponseParams WorldResponseParams;

TMap<FName, bool> AUTWeaponFix::HiddenWeaponsByTag;
TMap<FName, FString> AUTWeaponFix::SavedSkinPaths;
TMap<FName, UUTWeaponSkin*> AUTWeaponFix::CachedSkinAssets;
static TMap<FName, FString> PendingWeaponSkinPaths;
static TMap<FString, UUTWeaponSkin*> PreloadedWeaponSkinCatalog;
static bool bWeaponSkinCatalogReady = false;
/** Ready AND every optional entry loaded. Ready gates catalog use; complete gates the
 *  periodic rescan, so an optional skin whose PAK mounts late can still join. */
static bool bWeaponSkinCatalogComplete = false;

class FNCPWeaponSkinCatalogReferences : public FGCObject
{
public:
	TArray<UObject*> Assets;

	virtual void AddReferencedObjects(FReferenceCollector& Collector) override
	{
		Collector.AddReferencedObjects(Assets);
	}
};

static FNCPWeaponSkinCatalogReferences* WeaponSkinCatalogReferences = nullptr;
bool AUTWeaponFix::bWeaponSettingsLoaded = false;
// Default = BP-parity hide; true = classic camera-beam hide (pre-2026-07-19).
bool AUTWeaponFix::bClassicWeaponHide = false;
// Stomach-height defaults; LoadWeaponSettings overrides from Mod.ini.
float AUTWeaponFix::HiddenBeamBackOffset = 10.f;
float AUTWeaponFix::HiddenBeamDownOffset = 35.f;

static const TCHAR* WEAPON_SETTINGS_SECTION = TEXT("NetcodePlus.WeaponSettings");
static const FName WEAPON_SKIN_CATALOG_ROOT(TEXT("/Game/NetcodePlusOptional"));

// Versioned public selection manifest for the weapon skins shipped in the
// MutAnnouncers optional-content PAK. These paths are unrestricted and carry a
// real weapon-family tag; utility and cook-specific variants remain invalid.
// Future folder additions do not become network-valid automatically.
// Two tiers:
//   REQUIRED — all-or-nothing: the catalog only goes ready when EVERY entry
//     resolves, so a missing entry disables weapon skins entirely. This is the
//     deployment tripwire for content proven to be in the shipped PAK.
//   OPTIONAL — best-effort: entries that resolve join the catalog; missing ones
//     are logged and skipped without taking the feature down. New/experimental
//     skins go here until their cook is proven, then graduate to REQUIRED.
// Both tiers pass the same per-asset validation; nothing outside these lists
// ever becomes network-valid.
static const TCHAR* const REQUIRED_WEAPON_SKIN_ASSETS[] =
{
	TEXT("FlakPink"),
	TEXT("FlakRedDeath"),
	TEXT("FlakVoid"),
	TEXT("InvisibleBio"),
	TEXT("InvisibleFlak"),
	TEXT("InvisibleLG"),
	TEXT("InvisibleLinkElim"),
	TEXT("InvisibleMinigun"),
	TEXT("InvisibleRocketRegular"),
	TEXT("InvisibleShock"),
	TEXT("InvisibleSniper"),
	TEXT("RocketBeeElim"),
	TEXT("RocketBurn"),
	TEXT("RocketMahoganyElim"),
	TEXT("RocketSnowElim"),
	TEXT("ShockBlackTiger"),
	TEXT("ShockBlueBird"),
	TEXT("SniperBlueBird"),
	TEXT("SniperMahogany"),
	TEXT("SniperPink")
};

static const TCHAR* const OPTIONAL_WEAPON_SKIN_ASSETS[] =
{
	TEXT("GhostBio"),
	TEXT("GhostFlak"),
	TEXT("GhostIGRifle"),
	TEXT("GhostLG"),
	TEXT("GhostLinkElim"),
	TEXT("InvisibleIGRifle"),
	TEXT("PinkLG"),
	TEXT("RocketPink")
};

static FString GetWeaponSkinObjectPath(const TCHAR* AssetName)
{
	return FString::Printf(TEXT("%s/%s.%s"),
		*WEAPON_SKIN_CATALOG_ROOT.ToString(), AssetName, AssetName);
}

static int32 RefreshWeaponSkinCatalog()
{
	FAssetRegistryModule& AssetRegistryModule =
		FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));
	IAssetRegistry& AssetRegistry = AssetRegistryModule.Get();

	TMap<FString, UUTWeaponSkin*> NewCatalog;
	int32 LoadedRequiredCount = 0;
	int32 LoadedOptionalCount = 0;
	auto LoadManifestGroup = [&AssetRegistry, &NewCatalog](
		const TCHAR* const* AssetNames, int32 AssetCount, int32& LoadedCount)
	{
		for (int32 Index = 0; Index < AssetCount; ++Index)
		{
			const FString ObjectPath = GetWeaponSkinObjectPath(AssetNames[Index]);
			// Query only the exact cooked manifest entry. GetAssetsByPath() defaults
			// to including in-memory assets; in UE 4.15 that walks every live asset
			// under the path and calls GetAssetRegistryTags(). Custom announcer waves
			// share this mount, and their ResourceSize tag can trip SoundWave.cpp's
			// DTYPE_Native shipping ensure during startup or map travel.
			const FAssetData AssetData = AssetRegistry.GetAssetByObjectPath(
				FName(*ObjectPath), true);
			if (!AssetData.IsValid()
				|| AssetData.AssetClass != UUTWeaponSkin::StaticClass()->GetFName())
			{
				continue;
			}

			// This is the only synchronous load in the feature, and it occurs during
			// lifecycle preload. Unlisted folder assets are never loaded or approved.
			UUTWeaponSkin* Skin = Cast<UUTWeaponSkin>(AssetData.GetAsset());
			if (Skin == nullptr || Skin->GetPathName() != ObjectPath ||
				Skin->WeaponType.ToString().IsEmpty() ||
				Skin->WeaponSkinCustomizationTag == NAME_None || Skin->bRequiresItem ||
				Skin->RequiredAchievement != NAME_None)
			{
				UE_LOG(LogUTWeaponFix, Warning,
					TEXT("Weapon skin manifest entry rejected: %s"), *ObjectPath);
				continue;
			}

			NewCatalog.Add(ObjectPath, Skin);
			++LoadedCount;
		}
	};

	LoadManifestGroup(REQUIRED_WEAPON_SKIN_ASSETS,
		ARRAY_COUNT(REQUIRED_WEAPON_SKIN_ASSETS), LoadedRequiredCount);
	LoadManifestGroup(OPTIONAL_WEAPON_SKIN_ASSETS,
		ARRAY_COUNT(OPTIONAL_WEAPON_SKIN_ASSETS), LoadedOptionalCount);

	if (LoadedRequiredCount == ARRAY_COUNT(REQUIRED_WEAPON_SKIN_ASSETS))
	{
		if (WeaponSkinCatalogReferences == nullptr)
		{
			WeaponSkinCatalogReferences = new FNCPWeaponSkinCatalogReferences();
		}
		WeaponSkinCatalogReferences->Assets.Empty(NewCatalog.Num());
		for (const TPair<FString, UUTWeaponSkin*>& Pair : NewCatalog)
		{
			WeaponSkinCatalogReferences->Assets.Add(Pair.Value);
		}
		// Missing optionals must be surfaced before NewCatalog is consumed below.
		if (LoadedOptionalCount != ARRAY_COUNT(OPTIONAL_WEAPON_SKIN_ASSETS))
		{
			for (int32 Index = 0; Index < ARRAY_COUNT(OPTIONAL_WEAPON_SKIN_ASSETS); ++Index)
			{
				const FString ObjectPath =
					GetWeaponSkinObjectPath(OPTIONAL_WEAPON_SKIN_ASSETS[Index]);
				if (!NewCatalog.Contains(ObjectPath))
				{
					UE_LOG(LogUTWeaponFix, Warning,
						TEXT("Weapon skin manifest optional entry missing: %s"),
						*ObjectPath);
				}
			}
		}
		PreloadedWeaponSkinCatalog = MoveTemp(NewCatalog);
		bWeaponSkinCatalogReady = true;
		bWeaponSkinCatalogComplete =
			LoadedOptionalCount == ARRAY_COUNT(OPTIONAL_WEAPON_SKIN_ASSETS);
	}
	else if (!bWeaponSkinCatalogReady)
	{
		PreloadedWeaponSkinCatalog.Empty();
	}

	if (!bWeaponSkinCatalogReady)
	{
		UE_LOG(LogUTWeaponFix, Warning,
			TEXT("Weapon skin manifest incomplete: loaded=%d required=%d"),
			LoadedRequiredCount, ARRAY_COUNT(REQUIRED_WEAPON_SKIN_ASSETS));
	}
	return PreloadedWeaponSkinCatalog.Num();
}

UUTWeaponSkin* AUTWeaponFix::FindPreloadedWeaponSkin(const FString& SkinPath)
{
	return (!bWeaponSkinCatalogReady || SkinPath.IsEmpty())
		? nullptr
		: PreloadedWeaponSkinCatalog.FindRef(SkinPath);
}

void AUTWeaponFix::GetPreloadedWeaponSkins(TArray<UUTWeaponSkin*>& OutSkins)
{
	if (!bWeaponSkinCatalogReady)
	{
		OutSkins.Empty();
		return;
	}
	OutSkins.Empty(PreloadedWeaponSkinCatalog.Num());
	PreloadedWeaponSkinCatalog.GenerateValueArray(OutSkins);
	OutSkins.Sort([](const UUTWeaponSkin& A, const UUTWeaponSkin& B)
	{
		return A.GetPathName() < B.GetPathName();
	});
}

bool AUTWeaponFix::IsWeaponSkinCompatible(UUTWeaponSkin* Skin, UClass* WeaponClass)
{
	if (Skin == nullptr || WeaponClass == nullptr)
	{
		return false;
	}
	const AUTWeapon* WeaponCDO = Cast<AUTWeapon>(WeaponClass->GetDefaultObject());
	if (Skin->WeaponSkinCustomizationTag == NAME_None || WeaponCDO == nullptr ||
		WeaponCDO->WeaponSkinCustomizationTag == NAME_None ||
		Skin->WeaponSkinCustomizationTag != WeaponCDO->WeaponSkinCustomizationTag)
	{
		return false;
	}

	FString TargetClassPath = Skin->WeaponType.ToString();
	TargetClassPath.RemoveFromStart(TEXT("BlueprintGeneratedClass'"));
	TargetClassPath.RemoveFromStart(TEXT("Class'"));
	TargetClassPath.RemoveFromEnd(TEXT("'"));
	for (UClass* Candidate = WeaponClass;
		Candidate != nullptr && Candidate->IsChildOf(AUTWeapon::StaticClass());
		Candidate = Candidate->GetSuperClass())
	{
		if (Candidate->GetPathName() == TargetClassPath)
		{
			return true;
		}
	}

	return false;
}

UUTWeaponSkin* AUTWeaponFix::FindWeaponSkinForClass(
	const TArray<UUTWeaponSkin*>& WeaponSkins, UClass* WeaponClass)
{
	for (int32 Index = WeaponSkins.Num() - 1; Index >= 0; --Index)
	{
		UUTWeaponSkin* Candidate = WeaponSkins[Index];
		if (Candidate != nullptr &&
			FindPreloadedWeaponSkin(Candidate->GetPathName()) == Candidate &&
			IsWeaponSkinCompatible(Candidate, WeaponClass))
		{
			return Candidate;
		}
	}
	return nullptr;
}

FString AUTWeaponFix::GetConfiguredWeaponSkinPath(const AUTWeapon* Weapon)
{
	if (!bSkinsEnabled || Weapon == nullptr || Weapon->WeaponSkinCustomizationTag == NAME_None)
	{
		return FString();
	}

	const FString* SkinPath = SavedSkinPaths.Find(Weapon->WeaponSkinCustomizationTag);
	return SkinPath != nullptr ? *SkinPath : FString();
}

UUTWeaponSkin* AUTWeaponFix::GetConfiguredWeaponSkin(const AUTWeapon* Weapon)
{
	if (Weapon == nullptr)
	{
		return nullptr;
	}

	UUTWeaponSkin* Skin = FindPreloadedWeaponSkin(GetConfiguredWeaponSkinPath(Weapon));
	return IsWeaponSkinCompatible(Skin, Weapon->GetClass()) ? Skin : nullptr;
}

void AUTWeaponFix::LoadWeaponSettings()
{
	if (bWeaponSettingsLoaded || GConfig == nullptr) return;
	bWeaponSettingsLoaded = true;
	const bool bLogTiming = SkinTiming();
	const double LoadStartTime = bLogTiming ? FPlatformTime::Seconds() : 0.0;
	const int32 CatalogSkinCount = bSkinsEnabled ? RefreshWeaponSkinCatalog() : 0;
	int32 LoadedSelectionCount = 0;

	FString ModIniPath = FPaths::GeneratedConfigDir() + TEXT("Mod.ini");

	// Hidden-weapon beam-origin offsets. Clamped 0-100 so a corrupted value
	// can't spawn beams behind the player or through the floor. Sliders in
	// SUTWeaponSkinSelector write back to these same keys.
	{
		FString OffsetStr;
		if (GConfig->GetString(WEAPON_SETTINGS_SECTION, TEXT("HiddenBeamBack"), OffsetStr, ModIniPath) && !OffsetStr.IsEmpty())
		{
			HiddenBeamBackOffset = FMath::Clamp(FCString::Atof(*OffsetStr), 0.f, 100.f);
		}
		if (GConfig->GetString(WEAPON_SETTINGS_SECTION, TEXT("HiddenBeamDown"), OffsetStr, ModIniPath) && !OffsetStr.IsEmpty())
		{
			HiddenBeamDownOffset = FMath::Clamp(FCString::Atof(*OffsetStr), 0.f, 100.f);
		}
	}

	// Hidden-weapon style. Absent key = BP-parity default, so configs from before
	// this option (and untouched seq-51 configs) render without any ini edit.
	GConfig->GetBool(WEAPON_SETTINGS_SECTION, TEXT("ClassicWeaponHide"), bClassicWeaponHide, ModIniPath);

	// Enumerate persisted keys directly so settings can be loaded before map packages
	// (and their Blueprint weapon classes) are resident.
	FConfigSection* SettingsSection = GConfig->GetSectionPrivate(
		WEAPON_SETTINGS_SECTION, false, true, ModIniPath);
	if (SettingsSection != nullptr)
	{
		TSet<FName> SeenSkinTags;
		for (FConfigSection::TIterator It(*SettingsSection); It; ++It)
		{
			const FString Key = It.Key().ToString();
			const FString Value = It.Value().GetValue();
			if (Key.StartsWith(TEXT("Hide.")))
			{
				const FName HideKey(*Key.Mid(5));
				if (HideKey != NAME_None)
				{
					HiddenWeaponsByTag.Add(HideKey,
						Value == TEXT("1") || Value.Equals(TEXT("true"), ESearchCase::IgnoreCase));
				}
			}
			else if (bSkinsEnabled && !IsRunningDedicatedServer() &&
				Key.StartsWith(TEXT("Skin.")) && !Value.IsEmpty())
			{
				const FName SkinTag(*Key.Mid(5));
				if (SkinTag != NAME_None && !SeenSkinTags.Contains(SkinTag))
				{
					SeenSkinTags.Add(SkinTag);
					SavedSkinPaths.Add(SkinTag, Value);
					if (UUTWeaponSkin* Skin = FindPreloadedWeaponSkin(Value))
					{
						CachedSkinAssets.Add(SkinTag, Skin);
						++LoadedSelectionCount;
					}
					else
					{
						PendingWeaponSkinPaths.Add(SkinTag, Value);
						UE_LOG(LogUTWeaponFix, Warning,
							TEXT("Weapon skin preload deferred: tag=%s path=%s"),
							*SkinTag.ToString(), *Value);
					}
				}
			}
		}
	}

	if (bLogTiming)
	{
		UE_LOG(LogUTWeaponFix, Warning,
			TEXT("[SkinTiming] catalog/settings preload: catalog=%d selected=%d time=%.3fms"),
			CatalogSkinCount, LoadedSelectionCount,
			(FPlatformTime::Seconds() - LoadStartTime) * 1000.0);
	}
}

void AUTWeaponFix::RetryPendingWeaponSkins()
{
	const bool bLogTiming = SkinTiming();
	const double RetryStartTime = bLogTiming ? FPlatformTime::Seconds() : 0.0;
	// Gate the rescan on COMPLETE, not ready: a ready-but-incomplete catalog keeps
	// refreshing here so an optional skin whose PAK mounts late can still join.
	const int32 CatalogSkinCount = bSkinsEnabled
		? (bWeaponSkinCatalogComplete
			? PreloadedWeaponSkinCatalog.Num()
			: RefreshWeaponSkinCatalog())
		: 0;
	if (IsRunningDedicatedServer() || PendingWeaponSkinPaths.Num() == 0)
	{
		if (bLogTiming)
		{
			UE_LOG(LogUTWeaponFix, Warning,
				TEXT("[SkinTiming] catalog retry: catalog=%d time=%.3fms"),
				CatalogSkinCount,
				(FPlatformTime::Seconds() - RetryStartTime) * 1000.0);
		}
		return;
	}

	const TMap<FName, FString> RetryPaths = PendingWeaponSkinPaths;
	PendingWeaponSkinPaths.Empty();
	int32 LoadedSkinCount = 0;

	for (const TPair<FName, FString>& Pair : RetryPaths)
	{
		const FString* CurrentPath = SavedSkinPaths.Find(Pair.Key);
		if (CurrentPath == nullptr || *CurrentPath != Pair.Value)
		{
			continue;
		}

		if (UUTWeaponSkin* Skin = FindPreloadedWeaponSkin(Pair.Value))
		{
			CachedSkinAssets.Add(Pair.Key, Skin);
			++LoadedSkinCount;
		}
		else
		{
			PendingWeaponSkinPaths.Add(Pair.Key, Pair.Value);
			UE_LOG(LogUTWeaponFix, Warning,
				TEXT("Weapon skin unavailable after world initialization: tag=%s path=%s"),
				*Pair.Key.ToString(), *Pair.Value);
		}
	}

	if (bLogTiming)
	{
		UE_LOG(LogUTWeaponFix, Warning,
			TEXT("[SkinTiming] world-init retry: catalog=%d requested=%d loaded=%d pending=%d time=%.3fms"),
			CatalogSkinCount, RetryPaths.Num(), LoadedSkinCount,
			PendingWeaponSkinPaths.Num(),
			(FPlatformTime::Seconds() - RetryStartTime) * 1000.0);
	}
}

void AUTWeaponFix::CleanupWeaponSettings()
{
	CachedSkinAssets.Empty();
	SavedSkinPaths.Empty();
	PendingWeaponSkinPaths.Empty();
	PreloadedWeaponSkinCatalog.Empty();
	bWeaponSkinCatalogReady = false;
	bWeaponSkinCatalogComplete = false;
	delete WeaponSkinCatalogReferences;
	WeaponSkinCatalogReferences = nullptr;
	bWeaponSettingsLoaded = false;
}

void AUTWeaponFix::SaveWeaponSettings()
{
	FString ModIniPath = FPaths::GeneratedConfigDir() + TEXT("Mod.ini");

	// Save hide settings
	for (auto& Pair : HiddenWeaponsByTag)
	{
		FString Key = FString::Printf(TEXT("Hide.%s"), *Pair.Key.ToString());
		GConfig->SetString(WEAPON_SETTINGS_SECTION, *Key, Pair.Value ? TEXT("1") : TEXT("0"), ModIniPath);
	}

	GConfig->SetBool(WEAPON_SETTINGS_SECTION, TEXT("ClassicWeaponHide"), bClassicWeaponHide, ModIniPath);

	GConfig->Flush(false, ModIniPath);
}

AUTWeaponFix::AUTWeaponFix(const FObjectInitializer& ObjectInitializer)
    : Super(ObjectInitializer)
{
    // Initialize arrays for standard two fire modes
    AuthoritativeFireEventIndex.SetNum(2);
    LastProcessedStopEventIndex.SetNum(2);
    ClientFireEventIndex.SetNum(2);
    LastFireTime.SetNum(2);
    LastReleaseTime.SetNum(2);
    FireModeActiveState.SetNum(2);
    bIsTransactionalFire = false;
    bHandlingRetry = false;
    bFireHeldByPlayer[0] = false;
    bFireHeldByPlayer[1] = false;
    bCrossModeRetryArmed[0] = false;
    bCrossModeRetryArmed[1] = false;
    HitScanPadding = 30.f;
    HitScanPaddingStationary = 10.0f;
	FudgeFactorMs = 20;
	ProjectilePredictionCapMs = 120.0f;
    LastMultiPressTime = 0.f;
    LastShockCoreSpawnTime = 0.0f;
    LastFlakShellSpawnTime = 0.0f;
    NextDelayedFlakReservationId = 1;
    MouseDebounceWindow = 0.030f;  // 30ms — mouse-bounce / scroll-wheel coalesce
    bBufferedClickPending[0] = false;
    bBufferedClickPending[1] = false;
    AppliedFPSMaterialSlotMask = 0u;
    bCapturedOriginalFPSMaterials = false;
    FirstPersonHologramDepthMesh = nullptr;
    bFirstPersonHologramSkinActive = false;
    ShockInputTraceInputComponent = nullptr;
    ShockInputTraceController = nullptr;
    ShockInputTraceActionComponent = nullptr;
	bShockInputTraceDeferredSnapshotValid = false;
	bShockInputTraceHadDeferredStartBeforeDown = false;

    for (int32 i = 0; i < 2; i++)
    {
        AuthoritativeFireEventIndex[i] = 0;
        LastProcessedStopEventIndex[i] = INDEX_NONE;
        ClientFireEventIndex[i] = 0;
        LastFireTime[i] = -1.0f;
        LastReleaseTime[i] = -1.0f;
        FireModeActiveState[i] = 0;
    }

    CurrentlyFiringMode = 255; // No mode currently firing
}

void AUTWeaponFix::RefreshShockInputTrace()
{
	// This diagnostic is deliberately client-local and shock-primary only. The
	// cast includes Blueprint instagib-rifle children whose native parent is
	// AUTPlusShockRifle. No server, RPC, or weapon-state path is touched.
	const bool bShouldTrace = NCShockInputTrace::GetMode() > 0
		&& GetNetMode() != NM_DedicatedServer
		&& Cast<AUTPlusShockRifle>(this) != nullptr
		&& UTOwner != nullptr
		&& UTOwner->IsLocallyControlled()
		&& UTOwner->GetWeapon() == this;
	AUTPlayerController* PC = bShouldTrace
		? Cast<AUTPlayerController>(UTOwner->Controller) : nullptr;

	if (!bShouldTrace || PC == nullptr || PC->InputComponent == nullptr)
	{
		StopShockInputTrace();
		return;
	}
	if (ShockInputTraceInputComponent != nullptr
		&& ShockInputTraceController == PC
		&& ShockInputTraceActionComponent == PC->InputComponent)
	{
		return;
	}

	StopShockInputTrace();

	// Refuse to install the post-action observers unless the stock PC bindings
	// are already present. Appending is what guarantees OnFire/OnStopFire run
	// first, letting the observer verify their deferred-queue result without
	// wrapping or replacing gameplay input.
	bool bHasStockStart = false;
	bool bHasStockStop = false;
	for (int32 Index = 0; Index < PC->InputComponent->GetNumActionBindings(); ++Index)
	{
		const FInputActionBinding& Binding = PC->InputComponent->GetActionBinding(Index);
		if (Binding.ActionName == FName(TEXT("StartFire"))
			&& Binding.KeyEvent == IE_Pressed
			&& Binding.ActionDelegate.IsBoundToObject(PC))
		{
			bHasStockStart = true;
		}
		else if (Binding.ActionName == FName(TEXT("StopFire"))
			&& Binding.KeyEvent == IE_Released
			&& Binding.ActionDelegate.IsBoundToObject(PC))
		{
			bHasStockStop = true;
		}
	}
	if (!bHasStockStart || !bHasStockStop)
	{
		return;
	}

	ShockInputTraceController = PC;
	ShockInputTraceActionComponent = PC->InputComponent;
	ShockInputTraceInputComponent = NewObject<UInputComponent>(
		PC, UInputComponent::StaticClass(), NAME_None, RF_Transient);
	if (ShockInputTraceInputComponent == nullptr)
	{
		ShockInputTraceController = nullptr;
		ShockInputTraceActionComponent = nullptr;
		return;
	}
	ShockInputTraceInputComponent->Priority = MAX_int32;
	ShockInputTraceInputComponent->bBlockInput = false;
	ShockInputTraceInputComponent->RegisterComponent();

	FInputKeyBinding& DownBinding = ShockInputTraceInputComponent->BindKey(
		EKeys::LeftMouseButton, IE_Pressed, this,
		&AUTWeaponFix::ShockInputTracePlayerDown);
	DownBinding.bConsumeInput = false;
	DownBinding.bExecuteWhenPaused = false;
	FInputKeyBinding& UpBinding = ShockInputTraceInputComponent->BindKey(
		EKeys::LeftMouseButton, IE_Released, this,
		&AUTWeaponFix::ShockInputTracePlayerUp);
	UpBinding.bConsumeInput = false;
	UpBinding.bExecuteWhenPaused = false;
	PC->PushInputComponent(ShockInputTraceInputComponent);

	FInputActionBinding& StartObserver = ShockInputTraceActionComponent->BindAction(
		TEXT("StartFire"), IE_Pressed, this,
		&AUTWeaponFix::ShockInputTraceActionStart);
	StartObserver.bConsumeInput = false;
	StartObserver.bExecuteWhenPaused = false;
	ShockInputTraceStartBindingHandle = StartObserver.ActionDelegate.GetDelegateWithKeyForManualSet().GetHandle();
	FInputActionBinding& StopObserver = ShockInputTraceActionComponent->BindAction(
		TEXT("StopFire"), IE_Released, this,
		&AUTWeaponFix::ShockInputTraceActionStop);
	StopObserver.bConsumeInput = false;
	StopObserver.bExecuteWhenPaused = false;
	ShockInputTraceStopBindingHandle = StopObserver.ActionDelegate.GetDelegateWithKeyForManualSet().GetHandle();

	NCShockInputTrace::Start(this);
}

void AUTWeaponFix::StopShockInputTrace()
{
	if (ShockInputTraceInputComponent == nullptr
		&& ShockInputTraceController == nullptr
		&& ShockInputTraceActionComponent == nullptr)
	{
		return;
	}

	NCShockInputTrace::Stop(this);
	AUTPlayerController* PC = ShockInputTraceController;
	UInputComponent* ActionComponent = ShockInputTraceActionComponent;
	if (ActionComponent != nullptr)
	{
		// Remove only the two observers installed above. Reverse traversal keeps
		// indices valid and UE4.15's paired-action bookkeeping intact.
		for (int32 Index = ActionComponent->GetNumActionBindings() - 1;
			Index >= 0; --Index)
		{
			const FInputActionBinding& Binding =
				ActionComponent->GetActionBinding(Index);
			// UE4.15 exposes only a mutable delegate accessor. Inspect a copy so
			// we never unbind another weapon-owned action while identifying ours.
			FInputActionUnifiedDelegate DelegateCopy = Binding.ActionDelegate;
			const FDelegateHandle Handle = DelegateCopy.GetDelegateWithKeyForManualSet().GetHandle();
			const bool bOurAction = (Binding.ActionName == FName(TEXT("StartFire"))
					&& Binding.KeyEvent == IE_Pressed
					&& ShockInputTraceStartBindingHandle.IsValid() && Handle == ShockInputTraceStartBindingHandle)
				|| (Binding.ActionName == FName(TEXT("StopFire"))
					&& Binding.KeyEvent == IE_Released
					&& ShockInputTraceStopBindingHandle.IsValid() && Handle == ShockInputTraceStopBindingHandle);
			if (bOurAction && Binding.ActionDelegate.IsBoundToObject(this))
			{
				ActionComponent->RemoveActionBinding(Index);
			}
		}
	}
	if (PC != nullptr && ShockInputTraceInputComponent != nullptr)
	{
		PC->PopInputComponent(ShockInputTraceInputComponent);
	}
	if (ShockInputTraceInputComponent != nullptr)
	{
		ShockInputTraceInputComponent->DestroyComponent();
	}
	ShockInputTraceInputComponent = nullptr;
	ShockInputTraceController = nullptr;
	ShockInputTraceActionComponent = nullptr;
	ShockInputTraceStartBindingHandle.Reset();
	ShockInputTraceStopBindingHandle.Reset();
	bShockInputTraceDeferredSnapshotValid = false;
	bShockInputTraceHadDeferredStartBeforeDown = false;
}

void AUTWeaponFix::ShockInputTracePlayerDown()
{
	// This component has MAX_int32 priority and does not consume the key, so this
	// snapshot runs before AUTPlayerController::OnFire appends its queue entry.
	bShockInputTraceDeferredSnapshotValid = ShockInputTraceController != nullptr;
	bShockInputTraceHadDeferredStartBeforeDown = ShockInputTraceController
		&& ShockInputTraceController->HasDeferredFireInputs();
	NCShockInputTrace::RecordPlayerInput(this, true);
}

void AUTWeaponFix::ShockInputTracePlayerUp()
{
	NCShockInputTrace::RecordPlayerInput(this, false);
	bShockInputTraceDeferredSnapshotValid = false;
}

void AUTWeaponFix::ShockInputTraceActionStart(FKey Key)
{
	if (Key != EKeys::LeftMouseButton || ShockInputTraceController == nullptr)
	{
		return;
	}
	// The queue itself is protected in UE4.15. Comparing the public before/after
	// predicate proves this click introduced a start only when the queue did not
	// already contain one. A pre-existing start makes the evidence ambiguous; do
	// not turn that ambiguity into either a match or a chain-gap accusation.
	const bool bHasDeferredStartAfter =
		ShockInputTraceController->HasDeferredFireInputs();
	const bool bQueueEvidenceConclusive =
		bShockInputTraceDeferredSnapshotValid
		&& !bShockInputTraceHadDeferredStartBeforeDown;
	const bool bMatched = bQueueEvidenceConclusive && bHasDeferredStartAfter;
	NCShockInputTrace::RecordAction(this, true, bMatched,
		bQueueEvidenceConclusive, -1);
	bShockInputTraceDeferredSnapshotValid = false;
}

void AUTWeaponFix::ShockInputTraceActionStop(FKey Key)
{
	if (Key != EKeys::LeftMouseButton || ShockInputTraceController == nullptr)
	{
		return;
	}
	// There is no public UE4.15 query for a queued StopFire entry. Record the
	// post-stock action boundary without pretending the protected tail was read;
	// the diagnostic's loss classification is intentionally based on StartFire.
	NCShockInputTrace::RecordAction(this, false, false, false, -1);
}

bool AUTWeaponFix::ShouldDrawFFIndicator(APlayerController* Viewer,
    AUTPlayerState*& HitPlayerState) const
{
    bool bDrawIndicator = false;
    if (FriendlyTargetProbeCache.TryReuse(Viewer, UTOwner, HitPlayerState,
        bDrawIndicator))
    {
        return bDrawIndicator;
    }

    bDrawIndicator = Super::ShouldDrawFFIndicator(Viewer, HitPlayerState);
    FriendlyTargetProbeCache.Store(Viewer, UTOwner, HitPlayerState, bDrawIndicator);
    return bDrawIndicator;
}

void AUTWeaponFix::DrawWeaponCrosshair_Implementation(UUTHUDWidget* WeaponHudWidget, float RenderDelta)
{
    if (NCPlusDisplaySettings::GetHideFriendlyCrosshairSign())
    {
        NCPlusWeaponPresentation::DrawWeaponCrosshairWithoutFriendlySign(this, WeaponHudWidget, RenderDelta);
        return;
    }
    Super::DrawWeaponCrosshair_Implementation(WeaponHudWidget, RenderDelta);
}



void AUTWeaponFix::PostInitProperties()
{
    Super::PostInitProperties();
    /*
    // SWAP THE STATES
    // Replace standard Firing States with our Transactional State.
    // We do this in PostInit to override Blueprint defaults safely.
    if (FiringState.Num() > 0)
    {
        for (int32 i = 0; i < FiringState.Num(); i++)
        {
            // Construct the new state object
            UUTWeaponStateFiring_Transactional* NewState = NewObject<UUTWeaponStateFiring_Transactional>(this, UUTWeaponStateFiring_Transactional::StaticClass());
            if (NewState)
            {
                FiringState[i] = NewState;
            }
        }
    }
    */
}


void AUTWeaponFix::BeginPlay()
{
    Super::BeginPlay();
    if (GetNetMode()==NM_Client && ((NCFrameShot::Enabled() && IsDrawnViewRifle(this,0)) ||
        NCProjectileViewWeapon(this)))
        NCFrameView::Start();

    ClearDeferredEquipFireContext();

    // Lazily ensure the world's clock-sync beacon (server only). Weapons exist
    // in every hub mode from warmup onward — including stock TDM, where no
    // NetcodePlus game-mode code ever runs — so this is the one hook that
    // covers them all.
    if (Role == ROLE_Authority)
    {
        ANCPClockSync::Ensure(GetWorld());
    }

    // Clear any residual state
    CurrentlyFiringMode = 255;
    for (int32 i = 0; i < FireModeActiveState.Num(); i++)
    {
        FireModeActiveState[i] = 0;
    }

    // One-shot per weapon class (server-side): name each fire mode's ACTUAL FiringState
    // class. The companion-pak BPs override the native constructors' states (production
    // shock ran UTWeaponStateFiring_Transactional in the 2026-07-24 hub logs while the C++
    // layout is stock), and the stock-vs-transactional split decides server-side refire
    // behavior — so settle the deployed layout from any hub log instead of re-deriving it
    // from native code every audit.
    if (Role == ROLE_Authority)
    {
        static TSet<FName> LoggedStateLayouts;
        const FName LayoutClassName = GetClass()->GetFName();
        if (!LoggedStateLayouts.Contains(LayoutClassName))
        {
            LoggedStateLayouts.Add(LayoutClassName);
            FString Layout;
            for (int32 i = 0; i < FiringState.Num(); i++)
            {
                Layout += FString::Printf(TEXT("%smode%d=%s"), (i > 0) ? TEXT(" ") : TEXT(""), i,
                    FiringState[i] ? *FiringState[i]->GetClass()->GetName() : TEXT("null"));
            }
            UE_LOG(LogUTWeaponFix, Warning, TEXT("[StateLayout] %s: %s firingBuild=%s compiled=%s %s"), *LayoutClassName.ToString(), *Layout,
                FireReconciliationBuild, ANSI_TO_TCHAR(__DATE__), ANSI_TO_TCHAR(__TIME__));
        }
    }
}

void AUTWeaponFix::OnRetryTimer(uint8 FireModeNum)
{
    
    bHandlingRetry = true;
	if (RocketPrimaryDiagFor(this, FireModeNum))
	{
		const float Now = GetWorld() ? GetWorld()->GetTimeSeconds() : -1.f;
		UE_LOG(LogUTWeaponFix, Warning,
			TEXT("[RocketM1Diag] RETRY_CALLBACK frame=%u t=%.4f role=%d net=%d local=%d mode=%d state=%s tracker=%d pending0=%d retryRemain=%.4f deferredRemain=%.4f lft0=%.4f earliest=%.4f"),
			(uint32)GFrameCounter, Now, (int32)Role, (int32)GetNetMode(),
			(UTOwner && UTOwner->IsLocallyControlled()) ? 1 : 0, FireModeNum,
			GetCurrentState() ? *GetCurrentState()->GetClass()->GetName() : TEXT("null"),
			CurrentlyFiringMode, (UTOwner && UTOwner->IsPendingFire(0)) ? 1 : 0,
			FireModeNum < 2 ? GetWorldTimerManager().GetTimerRemaining(RetryFireHandle[FireModeNum]) : -1.f,
			GetWorldTimerManager().GetTimerRemaining(DeferredActiveStateHandle),
			LastFireTime.IsValidIndex(0) ? LastFireTime[0] : -1.f, EarliestFireTime);
	}
    UE_LOG(LogUTWeaponFix, Verbose, TEXT("[OnRetryTimer] Mode %d: Retry firing — calling StartFire"), FireModeNum);
    if (FireDbg()) UE_LOG(LogUTWeaponFix, Warning, TEXT("[FireDbg] OnRetryTimer mode=%d -> StartFire"), FireModeNum);
    StartFire(FireModeNum);
    bHandlingRetry = false;
}


void AUTWeaponFix::OnBufferedClickRetryTimer(uint8 FireModeNum, FRotator ReleaseAim, float ReleaseTime)
{
    UWorld* World = GetWorld();
    const float BufferWindow = GetClickBufferWindowSeconds();
    const float Now = World ? World->GetTimeSeconds() : -1.0f;
    const float SnapshotAge = (Now >= 0.0f && ReleaseTime >= 0.0f) ? (Now - ReleaseTime) : BIG_NUMBER;

    // A cancelled/replaced delegate must not clear the PendingFire belonging to
    // newer input. Only the callback that still owns the buffered flag may
    // mutate player or retry state.
    if (FireModeNum >= 2 || !bBufferedClickPending[FireModeNum]
        || !IsShockPrimaryClickBuffer(this, FireModeNum))
    {
        if (FireDbg())
        {
            UE_LOG(LogUTWeaponFix, Warning,
                TEXT("[FireDbg] BufferedShock IGNORE mode=%d reason=payload_no_longer_owned"),
                FireModeNum);
        }
        return;
    }

    const bool bOwnerStillValid = UTOwner != nullptr
        && !UTOwner->IsPendingKillPending()
        && !UTOwner->IsDead()
        && !UTOwner->IsFiringDisabled()
        && UTOwner->GetWeapon() == this
        && UTOwner->GetPendingWeapon() == nullptr;
    const bool bSnapshotStillFresh = SnapshotAge >= 0.0f
        && SnapshotAge <= FMath::Min(MaxBufferedAimAgeSeconds,
            BufferWindow + ClickBufferDispatchSlackSeconds);

    if (World == nullptr || BufferWindow <= 0.0f
        || ReleaseAim.ContainsNaN() || !bOwnerStillValid || !bSnapshotStillFresh)
    {
        if (World != nullptr && FireModeNum < 2)
        {
            GetWorldTimerManager().ClearTimer(RetryFireHandle[FireModeNum]);
        }
        if (FireModeNum < 2)
        {
            bBufferedClickPending[FireModeNum] = false;
        }
        if (UTOwner != nullptr && UTOwner->GetWeapon() == this
            && UTOwner->GetPendingWeapon() == nullptr && FireModeNum < 2)
        {
            UTOwner->SetPendingFire(FireModeNum, false);
        }
        if (FireDbg())
        {
            UE_LOG(LogUTWeaponFix, Warning,
                TEXT("[FireDbg] BufferedShock CANCEL mode=%d ageMs=%.2f ownerValid=%d fresh=%d windowMs=%.2f"),
                FireModeNum, SnapshotAge * 1000.0f, bOwnerStillValid ? 1 : 0,
                bSnapshotStillFresh ? 1 : 0, BufferWindow * 1000.0f);
        }
        return;
    }

    ReleaseAim.Normalize();
    const FRotator CurrentAim = UTOwner->GetViewRotation();
    const float AimDot = FVector::DotProduct(ReleaseAim.Vector(), CurrentAim.Vector());
    const float AimDeltaDegrees = FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(AimDot, -1.0f, 1.0f)));
    if (FireDbg())
    {
        UE_LOG(LogUTWeaponFix, Warning,
            TEXT("[FireDbg] BufferedShock DISPATCH mode=%d ageMs=%.2f aimDeltaDeg=%.3f releaseAim=%s"),
            FireModeNum, SnapshotAge * 1000.0f, AimDeltaDegrees, *ReleaseAim.ToString());
    }

    // Stage the release direction only for this synchronous logical shot. The
    // timestamp, muzzle, target geometry, and hit claim are still computed now.
    bHandlingRetry = true;
    CachedTransactionalRotation = ReleaseAim;
    ScopedTransactionalAimWeapons.Add(this);
    StartFire(FireModeNum);
    ScopedTransactionalAimWeapons.Remove(this);
    CachedTransactionalRotation = FRotator::ZeroRotator;

    if (!bBufferedClickPending[FireModeNum])
    {
        // FireShot marked the queued click committed. The physical button is
        // already up, so end the sequence without turning this synthetic stop
        // into a new release or another buffered click.
        if (UTOwner != nullptr && UTOwner->GetWeapon() == this
            && UTOwner->GetPendingWeapon() == nullptr)
        {
            StopFireInternal(FireModeNum);
        }
        bHandlingRetry = false;
        if (FireDbg())
        {
            UE_LOG(LogUTWeaponFix, Warning,
                TEXT("[FireDbg] BufferedShock COMMIT mode=%d ageMs=%.2f"),
                FireModeNum, SnapshotAge * 1000.0f);
        }
        return;
    }

    if (GetWorldTimerManager().IsTimerActive(RetryFireHandle[FireModeNum]))
    {
        if (UTOwner == nullptr || UTOwner->IsPendingKillPending() || UTOwner->IsDead()
            || UTOwner->GetWeapon() != this || UTOwner->GetPendingWeapon() != nullptr)
        {
            GetWorldTimerManager().ClearTimer(RetryFireHandle[FireModeNum]);
            bBufferedClickPending[FireModeNum] = false;
            bHandlingRetry = false;
            if (FireDbg())
            {
                UE_LOG(LogUTWeaponFix, Warning,
                    TEXT("[FireDbg] BufferedShock CANCEL mode=%d reason=owner_changed_during_dispatch"),
                    FireModeNum);
            }
            return;
        }

        // A float-boundary check re-armed the generic retry. Preserve the
        // original physical release payload instead of sampling newer aim.
        const float Remaining = GetWorldTimerManager().GetTimerRemaining(RetryFireHandle[FireModeNum]);
        FTimerDelegate BufferedRetry;
        BufferedRetry.BindUObject(this, &AUTWeaponFix::OnBufferedClickRetryTimer,
            FireModeNum, ReleaseAim, ReleaseTime);
        GetWorldTimerManager().ClearTimer(RetryFireHandle[FireModeNum]);
        GetWorldTimerManager().SetTimer(RetryFireHandle[FireModeNum], BufferedRetry,
            (Remaining > 0.0f) ? Remaining : 0.001f, false);
        UTOwner->SetPendingFire(FireModeNum, false);
        bHandlingRetry = false;
        if (FireDbg())
        {
            UE_LOG(LogUTWeaponFix, Warning,
                TEXT("[FireDbg] BufferedShock REARM mode=%d remainingMs=%.2f originalAgeMs=%.2f"),
                FireModeNum, Remaining * 1000.0f, SnapshotAge * 1000.0f);
        }
        return;
    }

    // StartFire returned without committing and without a legal retry path.
    bBufferedClickPending[FireModeNum] = false;
    if (UTOwner != nullptr && UTOwner->GetWeapon() == this
        && UTOwner->GetPendingWeapon() == nullptr)
    {
        UTOwner->SetPendingFire(FireModeNum, false);
    }
    bHandlingRetry = false;
    if (FireDbg())
    {
        UE_LOG(LogUTWeaponFix, Warning,
            TEXT("[FireDbg] BufferedShock CANCEL mode=%d reason=no_commit_no_retry ageMs=%.2f"),
            FireModeNum, SnapshotAge * 1000.0f);
    }
}









bool AUTWeaponFix::TryPreserveInstagibHeldFire(uint8 FireModeNum)
{
    if (CVarInstagibSharedHold.GetValueOnGameThread() <= 0 || FireModeNum >= 2
        || UTOwner == nullptr || !UTOwner->IsLocallyControlled() || !UTOwner->IsPlayerControlled()
        || UTOwner->IsDead() || UTOwner->GetWeapon() != this || UTOwner->GetPendingWeapon() != nullptr
        || bBufferedClickPending[FireModeNum])
    {
        return false;
    }
    UWorld* World = GetWorld();
    if (World == nullptr || (World->DemoNetDriver && World->DemoNetDriver->IsPlaying()))
    {
        return false;
    }
    const uint8 OtherMode = FireModeNum ^ 1;
    if (GetCurrentFireMode() != OtherMode || !FiringState.IsValidIndex(OtherMode)
        || CurrentState != FiringState[OtherMode] || !UTOwner->IsPendingFire(OtherMode))
    {
        return false;
    }
    AUTPlusShockRifle* Shock = Cast<AUTPlusShockRifle>(this);
    if (Shock == nullptr || !Shock->HasSharedInstagibFireModes())
    {
        return false;
    }

    // One beam is already held. Retain this button independently, without
    // StopFireInternal(other) or a competing retry timer. The current mode's
    // refire timer keeps the existing cadence. If it is released first, the
    // normal deferred Active transition sees this still-held pending mode.
    GetWorldTimerManager().ClearTimer(RetryFireHandle[FireModeNum]);
    bCrossModeRetryArmed[FireModeNum] = false;
    UTOwner->SetPendingFire(FireModeNum, true);
    if (FireDbg()) UE_LOG(LogUTWeaponFix, Warning,
        TEXT("[FireDbg] InstagibSharedHold mode=%d retained currentMode=%d; existing refire owns cadence"),
        FireModeNum, OtherMode);
    return true;
}

void AUTWeaponFix::StartFire(uint8 FireModeNum)
{
    NCFireDiagnostics::FInputScope TraceInput(this, FireModeNum, true);
    NCFireDiagnostics::Record(this, TEXT("INPUT_PRESS"), FireModeNum);
	if (FireModeNum == 0 && ShockInputTraceInputComponent != nullptr
		&& Cast<AUTPlusShockRifle>(this) != nullptr)
	{
		UWorld* TraceWorld = GetWorld();
		const float Now = TraceWorld ? TraceWorld->GetTimeSeconds() : 0.f;
		float ReadyAt = EarliestFireTime;
		for (int32 Mode = 0; Mode < LastFireTime.Num(); ++Mode)
		{
			if (LastFireTime[Mode] > 0.f)
			{
                ReadyAt = FMath::Max(ReadyAt, Now + NCClientFireTiming::Remaining(this, uint8(Mode)));
			}
		}
		const float ReadyInMs = FMath::Max(0.f, (ReadyAt - Now) * 1000.f);
		float TraceDebounceWindow = MouseDebounceWindow;
		const float TraceDebounceCap = CVarMouseDebounceCap.GetValueOnGameThread();
		if (TraceDebounceCap >= 0.f)
		{
			TraceDebounceWindow = FMath::Min(TraceDebounceWindow,
				TraceDebounceCap);
		}
		const float SinceRelease = LastReleaseTime.IsValidIndex(0)
			&& LastReleaseTime[0] > 0.f ? Now - LastReleaseTime[0] : -1.f;
		const bool bDebounceWillQueue = !bHandlingRetry
            && FMath::Max(EarliestFireTime - Now, NCClientFireTiming::Remaining(this, FireModeNum)) > SMALL_NUMBER
            && TraceDebounceWindow > 0.f && SinceRelease >= 0.f
			&& SinceRelease < TraceDebounceWindow;
		AUTGameState* TraceGS = TraceWorld
			? TraceWorld->GetGameState<AUTGameState>() : nullptr;
		const bool bMovementBlocks = UTOwner && bRootWhileFiring
			&& UTOwner->GetCharacterMovement()
			&& UTOwner->GetCharacterMovement()->MovementMode == MOVE_Falling;
		const bool bExpectedImmediateShot = UTOwner != nullptr
			&& !UTOwner->IsPendingKillPending()
			&& UTOwner->GetWeapon() == this
			&& UTOwner->GetPendingWeapon() == nullptr
			&& HasAmmo(0)
			&& FiringState.IsValidIndex(0) && FiringState[0] != nullptr
			&& CurrentState == ActiveState
			&& !UTOwner->IsFiringDisabled()
			&& !bMovementBlocks
			&& (TraceGS == nullptr || !TraceGS->PreventWeaponFire())
			&& !bDebounceWillQueue
			&& ReadyInMs <= 1.f;
		NCShockInputTrace::RecordWeaponStart(this, bHandlingRetry,
			bExpectedImmediateShot, ReadyInMs,
			GetCurrentState() ? GetCurrentState()->GetFName() : NAME_None);
	}

	if (RocketPrimaryDiagFor(this, FireModeNum))
	{
		const float Now = GetWorld() ? GetWorld()->GetTimeSeconds() : -1.f;
		UE_LOG(LogUTWeaponFix, Warning,
			TEXT("[RocketM1Diag] START_INPUT frame=%u t=%.4f role=%d net=%d local=%d mode=%d retry=%d state=%s tracker=%d active0=%d pending0=%d pending1=%d lft0=%.4f refire=%.4f earliest=%.4f retryRemain=%.4f deferredRemain=%.4f"),
			(uint32)GFrameCounter, Now, (int32)Role, (int32)GetNetMode(),
			(UTOwner && UTOwner->IsLocallyControlled()) ? 1 : 0, FireModeNum, bHandlingRetry ? 1 : 0,
			GetCurrentState() ? *GetCurrentState()->GetClass()->GetName() : TEXT("null"),
			CurrentlyFiringMode, FireModeActiveState.IsValidIndex(0) ? FireModeActiveState[0] : 255,
			(UTOwner && UTOwner->IsPendingFire(0)) ? 1 : 0,
			(UTOwner && UTOwner->IsPendingFire(1)) ? 1 : 0,
			LastFireTime.IsValidIndex(0) ? LastFireTime[0] : -1.f, GetRefireTime(0), EarliestFireTime,
			GetWorldTimerManager().GetTimerRemaining(RetryFireHandle[0]),
			GetWorldTimerManager().GetTimerRemaining(DeferredActiveStateHandle));
	}

    if (FireDbg())
    {
        UE_LOG(LogUTWeaponFix, Warning, TEXT("[FireDbg] StartFire mode=%d curFiring=%d state=%s"),
            FireModeNum, CurrentlyFiringMode,
            GetCurrentState() ? *GetCurrentState()->GetName() : TEXT("null"));
    }

    // Any fresh physical press supersedes a previously released buffered click,
    // including a new secondary press while primary was queued. Do this before
    // debounce: otherwise debounce can clear the flag but leave the old payload
    // delegate alive, which later consumes the newly held intent.
    if (!bHandlingRetry && UTOwner && UTOwner->IsLocallyControlled())
    {
        for (int32 BufferedMode = 0; BufferedMode < 2; ++BufferedMode)
        {
            if (bBufferedClickPending[BufferedMode])
            {
                GetWorldTimerManager().ClearTimer(RetryFireHandle[BufferedMode]);
                bBufferedClickPending[BufferedMode] = false;
                if (FireDbg())
                {
                    UE_LOG(LogUTWeaponFix, Warning,
                        TEXT("[FireDbg] BufferedShock CANCEL mode=%d reason=fresh_press newMode=%d"),
                        BufferedMode, FireModeNum);
                }
            }
        }
    }

	// Equip-lifetime ownership must be resolved before zoom, debounce, or charged
	// weapon special cases. Those paths return early and previously let input
	// mutate the outgoing sniper/rocket after a switch had already begun.
	if (!UTOwner || UTOwner->IsPendingKillPending() || UTOwner->GetWeapon() != this
		|| CurrentState == nullptr || CurrentState == InactiveState)
	{
		return;
	}

	AUTWeapon* PendingWeapon = UTOwner->GetPendingWeapon();
	const bool bIsSwitchingAway = CurrentState == UnequippingState
		|| (PendingWeapon != nullptr && PendingWeapon != this);
	if (bIsSwitchingAway)
	{
		// A cooldown/buffer retry belongs to this weapon's old equip lifetime. It
		// must not manufacture held input for the incoming weapon.
		if (bHandlingRetry)
		{
			UE_LOG(LogUTWeaponFix, Verbose,
				TEXT("Discarding stale fire retry during weapon swap (mode %d)"), FireModeNum);
			return;
		}

		// This branch latches input without calling Super::StartFire, so retain
		// stock's preflight restrictions before handing the physical press across.
		if (UTOwner->IsFiringDisabled())
		{
			return;
		}
		if (bRootWhileFiring && UTOwner->GetCharacterMovement()
			&& UTOwner->GetCharacterMovement()->MovementMode == MOVE_Falling)
		{
			return;
		}
		AUTGameState* SwitchGS = GetWorld() ? GetWorld()->GetGameState<AUTGameState>() : nullptr;
		if (SwitchGS && SwitchGS->PreventWeaponFire())
		{
			return;
		}

		if (GhostFix() && FireModeNum < 2 && UTOwner->IsLocallyControlled())
		{
			bFireHeldByPlayer[FireModeNum] = true;
		}
		UTOwner->SetPendingFire(FireModeNum, true);
		UE_LOG(LogUTWeaponFix, Verbose,
			TEXT("Deferring physical fire input across weapon swap (mode %d)"), FireModeNum);
		return;
	}

    // ---------------------------------------------------------
	// ZOOM BYPASS (BEFORE COOLDOWN, AFTER EQUIP OWNERSHIP)
    // ---------------------------------------------------------
    // STOCK CODE CONFIRMATION: UTWeaponStateZooming.cpp shows that Zooming
    // does not fire a shot (BeginFiringSequence returns false).
    // Therefore, it should NOT be gated by the weapon's Refire Time.
    if (FiringState.IsValidIndex(FireModeNum) && FiringState[FireModeNum])
    {
        // Check 1: Is it a child of the Zooming Class?
        // Check 2: Does the name contain "Zoom"? (Safety for BPs)
        if (FiringState[FireModeNum]->IsA(UUTWeaponStateZooming::StaticClass()) ||
            FiringState[FireModeNum]->GetName().Contains(TEXT("Zoom")))
        {
            // Hand off to standard UT Zoom logic immediately
            Super::StartFire(FireModeNum);
            return;
        }
    }

    // ---------------------------------------------------------
    // MOUSE-BOUNCE / SCROLL-WHEEL DEBOUNCE
    // ---------------------------------------------------------
    // Coalesce rapid release+press pairs into held intent (PendingFire stays
    // true, no new fire event). 2026-07-17 REFRAME: the original 30ms BP default
    // was tuned against a "hardware bounce ceiling" that modern mice don't have —
    // optical switches (Viper V3 / DeathAdder V3 class) cannot bounce, and
    // mechanical gaming mice debounce in firmware (4-8ms) before the OS sees an
    // event. Meanwhile the window keys on the RELEASE->press gap, not the full
    // double-click cycle: a fast tap-firer at high duty cycle produces legit
    // gaps under 30ms, and at high fps the frame-quantized timestamps stop
    // padding tiny gaps upward — which is exactly why high-fps players on
    // optical mice reported eaten clicks ("weapon didn't fire"). The failure
    // cost is asymmetric: a rare genuine double-event that slips through is
    // absorbed by the server ROF gate; an eaten real click is the worst feel in
    // the game. So the effective window is CAPPED by ncp.MouseDebounceCap
    // (default 0.01) rather than trusting the per-weapon BP 0.03. Cap semantics:
    // min(BP, cap); cap 0 = debounce off; cap -1 = pure BP (legacy kill-switch).
    float EffectiveDebounce = MouseDebounceWindow;
    {
        const float Cap = CVarMouseDebounceCap.GetValueOnGameThread();
        if (Cap >= 0.f)
        {
            EffectiveDebounce = FMath::Min(MouseDebounceWindow, Cap);
        }
    }
    // Ready presses must reach normal preflight immediately. Deferring one to
    // a generic retry lets a following release erase it before the timer tick.
    const float DebounceReadyDelay = FMath::Max(EarliestFireTime - GetWorld()->GetTimeSeconds(),
        NCClientFireTiming::Remaining(this, FireModeNum));
    if (!bHandlingRetry && UTOwner && UTOwner->IsLocallyControlled() &&
        DebounceReadyDelay > SMALL_NUMBER && EffectiveDebounce > 0.f &&
        LastReleaseTime.IsValidIndex(FireModeNum) &&
        LastReleaseTime[FireModeNum] > 0.0f)
    {
        const float SinceRelease = GetWorld()->GetTimeSeconds() - LastReleaseTime[FireModeNum];
        if (SinceRelease >= 0.f && SinceRelease < EffectiveDebounce)
        {
            // Verbose log so testers can confirm the debounce is engaging
            // when investigating low-debounce-mouse complaints. Off by default.
            UE_LOG(LogUTWeaponFix, Verbose, TEXT("[NCFire.Debounce] mode=%d sinceRelease=%.4f window=%.4f (bp=%.4f)"),
                FireModeNum, SinceRelease, EffectiveDebounce, MouseDebounceWindow);
            UTOwner->SetPendingFire(FireModeNum, true);
            // R4 (2026-08-06): queue the press instead of eating it. The bare
            // early-return relied on the pending flag being honoured later, but
            // DeferredGotoActiveState deliberately clears it — a chatter pair
            // mid-hold left the gun silent until a fresh physical click. Arm the
            // same retry the cooldown path arms so this press fires at the next
            // legal time; a genuine release cancels it (or converts it to a
            // buffered click) in StopFire exactly like any queued press.
            if (FireModeNum < 2)
            {
                // GhostFix held-intent: this early return consumes the press, so
                // record the physical hold HERE — a weapon switch during the
                // debounce window otherwise graduates a stale false flag in
                // PutDown. A genuine release still clears it in StopFire.
                if (GhostFix())
                {
                    bFireHeldByPlayer[FireModeNum] = true;
                }
                bBufferedClickPending[FireModeNum] = false;   // this press owns the timer now
                if (!GetWorldTimerManager().IsTimerActive(RetryFireHandle[FireModeNum]))
                {
                    const float Delay = DebounceReadyDelay;
                    FTimerDelegate RetryDel;
                    RetryDel.BindUObject(this, &AUTWeaponFix::OnRetryTimer, FireModeNum);
                    // Exact delay, no slack — timers never fire early; a tiny
                    // handle-bound rate (not SetTimerForNextTick) keeps the
                    // due-now case cancellable by StopFire.
                    GetWorldTimerManager().SetTimer(RetryFireHandle[FireModeNum], RetryDel,
                        (Delay > 0.f) ? Delay : 0.001f, false);
                    bCrossModeRetryArmed[FireModeNum] = false;
                }
            }
            return;
        }
    }

	if (GetCurrentState() &&
		(GetCurrentState()->IsA(UUTWeaponStateFiringChargedRocket_Transactional::StaticClass())))
	{
		if (FireModeNum != CurrentFireMode)
		{
			UUTWeaponStateFiringChargedRocket_Transactional* TransState =
				Cast<UUTWeaponStateFiringChargedRocket_Transactional>(GetCurrentState());

			if (TransState && !TransState->bCharging)
			{
				// BURSTING: Buffer M1 input for after burst completes
				if (UTOwner)
				{
					UTOwner->SetPendingFire(FireModeNum, true);
				}
				return;
			}

			// LOADING: Cycle rocket mode
			if (FireModeNum < 2)
			{
				GetWorldTimerManager().ClearTimer(RetryFireHandle[FireModeNum]);
			}

            if (UTOwner)
            {
                // [FIX] Set to false to consume the "Click" immediately.
                // This prevents the engine from re-running StartFire on the next frame.
                UTOwner->SetPendingFire(FireModeNum, false);
                // Mode-cycle only on the PHYSICAL press — a retry re-entry landing
                // during loading must not phantom-cycle the rocket type (mirrors
                // the cross-mode block's bHandlingRetry guard).
                if (!bHandlingRetry)
                {
                    OnMultiPress(FireModeNum);
                }
                return;
            }
			return;
		}

		// Same mode - register intent so RefireCheckTimer sees it
		if (UTOwner)
		{
			UTOwner->SetPendingFire(FireModeNum, true);
		}
		return;
	}


	// If the weapon is in Active (Idle) state, it cannot possibly be firing.
	// Any "CurrentlyFiring" flags here are bugs from the Auto-Fire/GraceTimer path.
	// We clear them immediately so they don't block your new input.
	if (GetCurrentState() == ActiveState)
	{
		CurrentlyFiringMode = 255;
		if (FireModeActiveState.IsValidIndex(0)) FireModeActiveState[0] = 0;
		if (FireModeActiveState.IsValidIndex(1)) FireModeActiveState[1] = 0;
	}
    
    // ---------------------------------------------------------
    // 1. SAFETY CHECKS
    // ---------------------------------------------------------
    if (UTOwner && UTOwner->IsFiringDisabled())
    {
        return;
    }

    AUTGameState* GS = GetWorld()->GetGameState<AUTGameState>();
    if (GS && GS->PreventWeaponFire())
    {
        return;
    }

	// GHOST FIX (ncp.GhostFix): record a GENUINE held press. We are past the zoom,
	// mouse-bounce, and charged-rocket-buffer early-returns, so this only sets for a
	// real new input press — not a retry (bHandlingRetry) nor a buffered re-entry.
	// Set even when the press is deferred by cooldown, so a held-during-cooldown switch
	// still carries. Cleared on a genuine release in StopFire; read in PutDown.
	// A fresh physical press owns the input from here — a previously buffered
	// (released) click must not double-fire behind it.
	if (!bHandlingRetry && FireModeNum < 2)
	{
		bBufferedClickPending[FireModeNum] = false;
	}

	if (GhostFix() && !bHandlingRetry && FireModeNum < 2 && UTOwner && UTOwner->IsLocallyControlled())
	{
		bFireHeldByPlayer[FireModeNum] = true;
	}

    // Handle equivalent Instagib holds before either cooldown path can arm a
    // competing mode retry. Input/ownership and gameplay preflight above still
    // apply. Normal Shock retains the core -> primary combo path below.
    if (TryPreserveInstagibHeldFire(FireModeNum))
    {
        return;
    }

    // ---------------------------------------------------------
    // 2. COOLDOWN VALIDATION (MOVED TO TOP)
    // ---------------------------------------------------------
    // We check this FIRST to prevent any "Bypass" logic (like Charged States)
    // from entering a new firing sequence illegally.

    float CurrentTime = GetWorld()->GetTimeSeconds();

    bool bIsSwitchingModes = false;

    // Are we currently in a Charged State?
    if (CurrentState && (CurrentState->IsA(UUTWeaponStateFiringChargedRocket_Transactional::StaticClass()) ||
        CurrentState->GetName().Contains(TEXT("Charged"))))
    {
        // Only allow bypassing cooldowns if we are ACTIVELY CHARGING (holding the load).
        // If we are unloading/firing (bCharging == false), we must respect the rate of fire.
        bool bIsActivelyCharging = false;

        UUTWeaponStateFiringChargedRocket_Transactional* TransState =
            Cast<UUTWeaponStateFiringChargedRocket_Transactional>(CurrentState);

        if (TransState)
        {
            bIsActivelyCharging = TransState->bCharging;
        }

        // Only flag as a "Mode Switch" if we are holding the charge.
        // If we fired, bIsActivelyCharging is false, so this block is skipped,
        // and the Cooldown Check below will correctly block the rapid-fire attempt.
        if (bIsActivelyCharging && FireModeNum != CurrentFireMode)
        {
            bIsSwitchingModes = true;
        }
    }


    if (!bIsSwitchingModes &&  IsFireModeOnCooldown(FireModeNum, CurrentTime))
    {
		if (RocketPrimaryDiagFor(this, FireModeNum))
		{
			const float Lft = LastFireTime.IsValidIndex(0) ? LastFireTime[0] : -1.f;
			UE_LOG(LogUTWeaponFix, Warning,
				TEXT("[RocketM1Diag] START_COOLDOWN frame=%u t=%.4f role=%d local=%d state=%s ownsState=%d pending0=%d lft0=%.4f since=%.4f refire=%.4f earliestRemain=%.4f deferredRemain=%.4f"),
				(uint32)GFrameCounter, CurrentTime, (int32)Role,
				(UTOwner && UTOwner->IsLocallyControlled()) ? 1 : 0,
				GetCurrentState() ? *GetCurrentState()->GetClass()->GetName() : TEXT("null"),
				(FiringState.IsValidIndex(0) && GetCurrentState() == FiringState[0]) ? 1 : 0,
				(UTOwner && UTOwner->IsPendingFire(0)) ? 1 : 0, Lft,
				Lft > 0.f ? CurrentTime - Lft : -1.f, GetRefireTime(0), EarliestFireTime - CurrentTime,
				GetWorldTimerManager().GetTimerRemaining(DeferredActiveStateHandle));
		}

        // If we are in FiringState for this mode with a deferred GotoActiveState
        // timer active, the user tapped and is re-pressing during cooldown.
        // Do NOT return early — fall through to the retry logic below so a
        // retry timer is scheduled. Without this, the input is silently eaten
        // because PendingFire never gets set and no retry is scheduled.
        if (GetCurrentState() == FiringState[FireModeNum]
            && GetWorldTimerManager().IsTimerActive(DeferredActiveStateHandle))
        {
            // Set PendingFire so the retry/auto-fire path will pick it up
            if (UTOwner)
            {
                UTOwner->SetPendingFire(FireModeNum, true);
            }
            // Fall through to retry logic at line ~294
        }
        // If we are actively in the firing state (no deferred timer — genuinely
        // mid-fire-sequence), let the state run its course.
        else if (GetCurrentState() == FiringState[FireModeNum])
        {
			if (UTOwner &&
				(FiringState[FireModeNum]->IsA(UUTWeaponStateFiringChargedRocket_Transactional::StaticClass())))
			{
				UTOwner->SetPendingFire(FireModeNum, true);
			}

			if (FireModeNum < 2)
            {
                GetWorldTimerManager().ClearTimer(RetryFireHandle[FireModeNum]);
            }
            return;
        }

        // RETRY LOGIC (Smart Wait for Locally Controlled Player)
        // Previously gated on Role < ROLE_Authority. That broke held-fire after a
        // rapid-reclick in standalone PIE / listen server: DeferredGotoActiveState
        // clears PendingFire on cooldown end, and without a retry queued the held
        // shot was lost. Locally controlled is the right gate — dedicated server
        // pawns aren't locally controlled so this still skips correctly there.
        if (UTOwner && UTOwner->IsLocallyControlled())
        {
            const float Delay = NCClientFireTiming::MaxRemaining(this);

            // Exact-delay arm (2026-08-06): timers never fire early, so the old
            // +10ms slack only made every rescued click land 1-2 frames late at
            // high fps. If float-boundary timing re-blocks the shot, StartFire
            // re-arms through this same path and costs one frame, not 10ms. The
            // due-now case uses a tiny handle-bound rate (not SetTimerForNextTick)
            // so a release can still cancel it.
            FTimerDelegate RetryDel;
            RetryDel.BindUObject(this, &AUTWeaponFix::OnRetryTimer, FireModeNum);
            GetWorldTimerManager().SetTimer(RetryFireHandle[FireModeNum], RetryDel,
                (Delay > 0.f) ? Delay : 0.001f, false);
            if (FireModeNum < 2) { bCrossModeRetryArmed[FireModeNum] = false; }   // same-mode arm owns the handle now
			if (RocketPrimaryDiagFor(this, FireModeNum))
			{
				UE_LOG(LogUTWeaponFix, Warning,
					TEXT("[RocketM1Diag] START_RETRY_ARMED frame=%u t=%.4f mode=%d computedDelay=%.4f timerRate=%.4f timerRemain=%.4f pending0=%d"),
					(uint32)GFrameCounter, CurrentTime, FireModeNum, Delay,
					GetWorldTimerManager().GetTimerRate(RetryFireHandle[FireModeNum]),
					GetWorldTimerManager().GetTimerRemaining(RetryFireHandle[FireModeNum]),
					(UTOwner && UTOwner->IsPendingFire(0)) ? 1 : 0);
			}
            if (FireDbg()) UE_LOG(LogUTWeaponFix, Warning, TEXT("[FireDbg] mode=%d ON-COOLDOWN -> retry scheduled (delay=%.3f)"), FireModeNum, Delay);
        }
        return;
    }

    // If we passed cooldown check, clear any pending retries
    if (FireModeNum < 2)
    {
        GetWorldTimerManager().ClearTimer(RetryFireHandle[FireModeNum]);
    }


	if (CurrentlyFiringMode != 255 && CurrentlyFiringMode != FireModeNum)
	{
		// 1. IDENTIFY STATE
		UUTWeaponStateFiringChargedRocket_Transactional* TransState =
			Cast<UUTWeaponStateFiringChargedRocket_Transactional>(CurrentState);

		// Generic check for compatibility/safety
		bool bIsChargedState = (TransState != nullptr) ||
			(CurrentState && CurrentState->GetName().Contains(TEXT("Charged")));

		// 2. HANDLE MODE SWITCH FOR STANDARD WEAPONS
		// On the server, the Mode 1 Start RPC can arrive before Mode 0 Stop is
		// processed (RPC timing). Instead of silently dropping Mode 1 (which causes
		// the "fake core with no auth" bug), stop the current mode and proceed.
		// This mirrors what the client does: release primary → StopFire → then StartFire secondary.
		if (!bIsChargedState)
		{
			UE_LOG(LogUTWeaponFix, Verbose, TEXT("[StartFire] Mode %d: Cross-mode switch from Mode %d — stopping current mode first"), FireModeNum, CurrentlyFiringMode);
			StopFireInternal(CurrentlyFiringMode);
			// CurrentlyFiringMode is now 255, fall through to fire the new mode
		}

		// 3. HANDLE ROCKET LAUNCHER LOGIC
		// We know we are in a Charged State. Now we decide: Cycle Mode or Queue Shot?

		// A) Transactional State Logic (The Fix)
		if (TransState)
		{
			if (TransState->bCharging)
			{
				// LOADING: User input cycles the rocket mode (Spread -> Grenade -> Spiral)
				if (CurrentState->IsFiring())
				{
					// Clear flag to prevent "Ghost Fire" on release
					if (UTOwner) UTOwner->SetPendingFire(FireModeNum, false);
					//OnMultiPress(FireModeNum);
				}
				return; // Consumed input
			}
			else
			{
				// BURSTING: User released load and is unloading rockets.
				// Input intent is to fire Primary immediately after burst.
				// We Buffer the input and Return to prevent Double Drawing.
				if (UTOwner)
				{
					UTOwner->SetPendingFire(FireModeNum, true);
				}
				return; // Consumed input
			}
		}

		// B) Legacy/Fallback Logic (Standard UT behavior)
		if (CurrentState->IsFiring())
		{
			// Stall fix (ncp.CrossModeRetry): the StopFire(CurrentlyFiringMode) above does NOT
			// exit the transactional firing state (the cycle runs out on its own timer), so a
			// press landing in the refire tail still reaches here. Stock keeps PendingFire set
			// and the Active-state pending check fires it at cycle end — but our
			// DeferredGotoActiveState clears PendingFire on cooldown end (see the RETRY LOGIC
			// comment above), so mirror the same-mode ON-COOLDOWN path instead: queue a retry
			// for the moment every mode's refire has elapsed. A release before then cancels it
			// (StopFire clears RetryFireHandle unconditionally) — tap behaves like stock too.
			if (CrossModeRetry() && FireModeNum < 2 && UTOwner && UTOwner->IsLocallyControlled())
			{
                const float Delay = NCClientFireTiming::MaxRemaining(this) + 0.01f;
				FTimerDelegate RetryDel;
				RetryDel.BindUObject(this, &AUTWeaponFix::OnRetryTimer, FireModeNum);
				GetWorldTimerManager().SetTimer(RetryFireHandle[FireModeNum], RetryDel, Delay, false);
				bCrossModeRetryArmed[FireModeNum] = true;   // legacy PutDown graduation must skip this arm
				if (FireDbg()) UE_LOG(LogUTWeaponFix, Warning, TEXT("[FireDbg] mode=%d CROSS-MODE IsFiring -> retry queued in %.3fs (stall fix)"), FireModeNum, Delay);
				// OnMultiPress only on the PHYSICAL press — a retry re-entry that lands while
				// the state is still firing re-arms above but must not re-trigger the hook
				// (stock fires it once per press; a re-triggering retry would mode-cycle/spam
				// any weapon whose OnMultiPress does work, e.g. RL-style charged states).
				if (!bHandlingRetry)
				{
					OnMultiPress(FireModeNum);
				}
				return;
			}
			if (FireDbg()) UE_LOG(LogUTWeaponFix, Warning, TEXT("[FireDbg] mode=%d CROSS-MODE IsFiring -> clear PendingFire + OnMultiPress + RETURN (no fire, NO retry queued)"), FireModeNum);
			if (UTOwner) UTOwner->SetPendingFire(FireModeNum, false);
			OnMultiPress(FireModeNum);
			return;
		}
	}

    // ---------------------------------------------------------
    // 5. CHARGED STATE ENTRY
    // ---------------------------------------------------------
    // Safe to run now because we validated cooldowns at the top.
    if (FiringState.IsValidIndex(FireModeNum) && FiringState[FireModeNum])
    {
        if (FiringState[FireModeNum]->IsA(UUTWeaponStateFiringChargedRocket_Transactional::StaticClass()) ||
            FiringState[FireModeNum]->GetName().Contains(TEXT("Charged")))
        {

            FireModeActiveState[FireModeNum] = 1;
            CurrentlyFiringMode = FireModeNum;
            Super::StartFire(FireModeNum);
            return;
        }
    }

    // ---------------------------------------------------------
    // 6. STANDARD FIRING LOGIC
    // ---------------------------------------------------------

    // Clean up stale flags
    if (EarliestFireTime > CurrentTime)
    {
        // DIAGNOSTIC (net-safe, survives Shipping): a normal weapon-switch / put-down penalty is
        // sub-second. An EarliestFireTime block of >1s is the silent rocket no-reg pathology — this
        // path returns with NO other log, so surface it server-side to name the gate + value on a repro.
        if (Role == ROLE_Authority && (EarliestFireTime - CurrentTime) > 1.0f)
        {
            UE_LOG(LogUTWeaponFix, Warning, TEXT("[FireBlock] %s StartFire mode %d blocked %.2fs by EarliestFireTime=%.2f (now=%.2f)"),
                *GetName(), FireModeNum, EarliestFireTime - CurrentTime, EarliestFireTime, CurrentTime);
        }

        // 1. Preserve the user's input so they don't have to click again
        if (UTOwner)
        {
            UTOwner->SetPendingFire(FireModeNum, true);
        }

        // 2. Schedule a retry timer for exactly when the penalty expires
        if (FireModeNum < 2)
        {
            float Delay = EarliestFireTime - CurrentTime;

            // Only set the timer if one isn't already running
            if (Delay > 0.f && !GetWorldTimerManager().IsTimerActive(RetryFireHandle[FireModeNum]))
            {
                FTimerDelegate RetryDel;
                RetryDel.BindUObject(this, &AUTWeaponFix::OnRetryTimer, FireModeNum);
                // Add a tiny buffer (0.01s) to ensure the next frame's check passes
                GetWorldTimerManager().SetTimer(RetryFireHandle[FireModeNum], RetryDel, Delay + 0.01f, false);
                bCrossModeRetryArmed[FireModeNum] = false;   // same-mode arm owns the handle now
            }
        }

        // 3. Block this immediate attempt
        return;
    }

    if (GetCurrentState() == ActiveState && CurrentlyFiringMode != 255)
    {
        CurrentlyFiringMode = 255;
        for (int32 i = 0; i < FireModeActiveState.Num(); i++)
        {
            FireModeActiveState[i] = 0;
        }
    }

    // An accepted fresh cycle from Active supersedes all previous release cleanup.
    if (GetCurrentState() == ActiveState) ClearDeferredActiveState();

    // Prevent re-entry if already firing this mode.
    // BUT: if we're in FiringState with a deferred GotoActiveState timer running,
    // the player tapped and is now re-pressing. Cancel the deferred timer,
    // transition to ActiveState, then fall through to start the new fire sequence.
    if (FiringState.IsValidIndex(FireModeNum) && CurrentState == FiringState[FireModeNum])
    {
        if (GetWorldTimerManager().IsTimerActive(DeferredActiveStateHandle))
        {
            UE_LOG(LogUTWeaponFix, Verbose, TEXT("[StartFire] Mode %d: Re-fire during deferred cooldown — cancelling timer, transitioning to ActiveState"), FireModeNum);
            ClearDeferredActiveState();
            GotoActiveState();
            // Fall through — ActiveState will now allow BeginFiringSequence below
        }
        else
        {
			if (RocketPrimaryDiagFor(this, FireModeNum))
			{
				UE_LOG(LogUTWeaponFix, Warning,
					TEXT("[RocketM1Diag] START_ALREADY_FIRING_RETURN frame=%u t=%.4f mode=%d state=%s pending0=%d deferredActive=0"),
					(uint32)GFrameCounter, CurrentTime, FireModeNum,
					GetCurrentState() ? *GetCurrentState()->GetClass()->GetName() : TEXT("null"),
					(UTOwner && UTOwner->IsPendingFire(0)) ? 1 : 0);
			}
            return;
        }
    }

    // Set Active State Flags
    if (FireModeActiveState.IsValidIndex(FireModeNum))
    {
        FireModeActiveState[FireModeNum] = 1;
        CurrentlyFiringMode = FireModeNum;
    }

    // Set Input Flag
    if (UTOwner)
    {
      UTOwner->SetPendingFire(FireModeNum, true);
    }

	// --- FIX: AUTHORIZE LOGICAL SHOTS ---
		// If the server calls StartFire (e.g. from Equipping State finishing),
		// we must flag it as Transactional so the Gatekeeper lets it through.
	if (Role == ROLE_Authority)
	{
		bIsTransactionalFire = true;
	}

	if (RocketPrimaryDiagFor(this, FireModeNum))
	{
		UE_LOG(LogUTWeaponFix, Warning,
			TEXT("[RocketM1Diag] START_DISPATCH frame=%u t=%.4f role=%d net=%d mode=%d state=%s tracker=%d active0=%d pending0=%d trans=%d"),
			(uint32)GFrameCounter, GetWorld() ? GetWorld()->GetTimeSeconds() : -1.f,
			(int32)Role, (int32)GetNetMode(), FireModeNum,
			GetCurrentState() ? *GetCurrentState()->GetClass()->GetName() : TEXT("null"),
			CurrentlyFiringMode, FireModeActiveState.IsValidIndex(0) ? FireModeActiveState[0] : 255,
			(UTOwner && UTOwner->IsPendingFire(0)) ? 1 : 0, bIsTransactionalFire ? 1 : 0);
	}
	BeginFiringSequence(FireModeNum, false);

	if (Role == ROLE_Authority)
	{
		bIsTransactionalFire = false;
	}
}


bool AUTWeaponFix::RequiresTransactionalRequest() const
{
    const UWorld* World = GetWorld();
    if (Role != ROLE_Authority || GetNetMode() == NM_Standalone
        || (World && World->DemoNetDriver && World->DemoNetDriver->IsPlaying()))
    {
        return false;
    }
    // Remote human players are not bots. A temporarily unpossessed remote pawn
    // also cannot manufacture requests from held bits.
    return !UTOwner || (!UTOwner->IsLocallyControlled()
        && Cast<AUTBot>(UTOwner->Controller) == nullptr);
}

bool AUTWeaponFix::HasAcceptedTransactionalRequest(uint8 FireModeNum) const
{
    const TWeakObjectPtr<AUTWeaponFix> Key(const_cast<AUTWeaponFix*>(this));
    const FDeferredEquipFireContext* Context = DeferredEquipFireContexts.Find(Key);
    const uint32* Generation = DeferredEquipFireGenerations.Find(Key);
    return Context && Generation && Context->Generation == *Generation
        && !Context->bShotDispatched && Context->FireMode == FireModeNum
        && UTOwner && !UTOwner->IsDead() && !UTOwner->IsPendingKillPending()
        && Context->Owner.Get() == UTOwner && UTOwner->GetWeapon() == this
        && (!UTOwner->GetPendingWeapon() || UTOwner->GetPendingWeapon() == this)
        && !IsPendingKillPending() && FiringState.IsValidIndex(FireModeNum)
        && Context->ExpectedFiringState.Get() == FiringState[FireModeNum]
        && (Context->bDispatchReady
            || (Context->bDeferredEquip && EquippingState
                && Context->WaitingState.Get() == EquippingState
                && EquippingState->PendingFireSequence == FireModeNum));
}

void AUTWeaponFix::GotoState(UUTWeaponState* NewState)
{
    NCFireDiagnostics::FStateScope TraceState(this, NewState);
    // Equip completion, stock spin-down and charged/watchdog exits use
    // GotoActiveState. Commit the exact retained request before scanning held bits:
    // another mode's latch must not steal an accepted shot after its release.
    if (NewState == ActiveState && CompleteAcceptedDeferredFire(CurrentState)) return;
    // Stock ActiveState enters FiringState directly, bypassing BeginFiringSequence.
    // Denying entry here leaves ActiveState usable and never edits pawn input.
    if (RequiresTransactionalRequest()
        && Cast<UUTWeaponStateFiring_Transactional>(NewState)
        && (!FiringState.IsValidIndex(CurrentFireMode)
            || FiringState[CurrentFireMode] != NewState
            || !HasAcceptedTransactionalRequest(CurrentFireMode)))
    {
        if (FireProvenance())
        {
            UE_LOG(LogUTWeaponFix, Warning,
                TEXT("[NCFireAuth] BLOCK_ENTRY source=%s weapon=%s mode=%d state=%s pending0=%d pending1=%d"),
                StockSyncWeapons.Contains(this) ? TEXT("StockSync") : TEXT("StateAutoNoContext"),
                *GetName(), CurrentFireMode, *NewState->GetClass()->GetName(),
                UTOwner && UTOwner->IsPendingFire(0), UTOwner && UTOwner->IsPendingFire(1));
        }
        // ActiveState returns after its first attempted transition. Continue its
        // bounded pending-mode scan so a stale transactional bit cannot starve
        // charged fire, zoom, spin-up or another legitimate accepted mode.
        if (CurrentState == ActiveState && UTOwner && UTOwner->GetWeapon() == this)
        {
            const int32 NumModes = FMath::Min(int32(GetNumFireModes()), FiringState.Num());
            for (int32 Mode = 0; Mode < NumModes; ++Mode)
            {
                UUTWeaponState* Candidate = FiringState[Mode];
                if (Candidate && Candidate != NewState && UTOwner->IsPendingFire(Mode)
                    && HasAmmo(Mode) && (!Cast<UUTWeaponStateFiring_Transactional>(Candidate)
                        || HasAcceptedTransactionalRequest(Mode)))
                {
                    CurrentFireMode = Mode;
                    ClearDeferredActiveState();
                    Super::GotoState(Candidate);
                    break;
                }
            }
        }
        return;
    }
    const FDeferredEquipFireContext* Waiting = DeferredEquipFireContexts.Find(TWeakObjectPtr<AUTWeaponFix>(this));
    const bool bLeavingReservation = Waiting && Waiting->bDeferredState
        && !Waiting->bShotDispatched && CurrentState == Waiting->WaitingState.Get()
        && NewState != CurrentState && NewState != Waiting->ExpectedFiringState.Get()
        && !(NewState == ActiveState && Waiting->bDispatchReady);
    const bool bLeavingRateReservation = Waiting && Waiting->bDeferredRate && !Waiting->bShotDispatched
        && NewState != CurrentState && NewState != ActiveState
        && NewState != Waiting->ExpectedFiringState.Get();
    if (NewState == InactiveState || NewState == UnequippingState || bLeavingReservation || bLeavingRateReservation)
    {
        ClearDeferredEquipFireContext(true, NewState == UnequippingState ? TEXT("switch_before_commit")
            : NewState == InactiveState ? TEXT("inactive") : TEXT("waiting_state_left"));
    }
    if (NewState != CurrentState) ClearDeferredActiveState();
    Super::GotoState(NewState);
}

void AUTWeaponFix::RecoverUnauthorizedTransactionalEntry()
{
    if (!UTOwner || !Cast<UUTWeaponStateFiring_Transactional>(CurrentState)) return;
    const TWeakObjectPtr<AUTWeaponFix> Key(this);
    // Allocate an ownership token even for a state entered without an RPC. A new
    // accepted request or lifecycle cleanup invalidates this next-tick rollback.
    uint32* ExistingGeneration = DeferredEquipFireGenerations.Find(Key);
    const uint32 Generation = ExistingGeneration ? *ExistingGeneration : AllocateDeferredEquipFireGeneration();
    DeferredEquipFireGenerations.Add(Key, Generation);
    const TWeakObjectPtr<AUTCharacter> ExpectedOwner(UTOwner);
    const TWeakObjectPtr<UUTWeaponState> ExpectedState(CurrentState);
    const uint8 ExpectedMode = CurrentFireMode;
    GetWorldTimerManager().SetTimerForNextTick(FTimerDelegate::CreateLambda(
        [Key, ExpectedOwner, ExpectedState, ExpectedMode, Generation]()
        {
            AUTWeaponFix* Weapon = Key.Get();
            AUTCharacter* Owner = ExpectedOwner.Get();
            const uint32* LiveGeneration = DeferredEquipFireGenerations.Find(Key);
            const FDeferredEquipFireContext* Context = DeferredEquipFireContexts.Find(Key);
            if (!Weapon || !Owner || Owner->IsDead() || !LiveGeneration
                || *LiveGeneration != Generation || Context
                || Weapon->GetUTOwner() != Owner || Owner->GetWeapon() != Weapon
                || Weapon->GetCurrentState() != ExpectedState.Get()
                || Weapon->GetCurrentFireMode() != ExpectedMode) return;
            Weapon->ForceResetTransactionalState(ExpectedMode);
            // GotoState filters unauthorized auto-entry during ActiveState's scan.
            // Do not clear a pending bit that might represent newer held input.
            Weapon->GotoActiveState();
        }));
}

bool AUTWeaponFix::CompleteAcceptedDeferredFire(UUTWeaponState* CompletingState)
{
    if (!RequiresTransactionalRequest() || CurrentState != CompletingState) return false;
    const TWeakObjectPtr<AUTWeaponFix> Key(this);
    FDeferredEquipFireContext* Context = DeferredEquipFireContexts.Find(Key);
    const uint32* Generation = DeferredEquipFireGenerations.Find(Key);
    UUTWeaponStateFiringChargedRocket_Transactional* Charged =
        Cast<UUTWeaponStateFiringChargedRocket_Transactional>(CompletingState);
    AUTPlusWeap_RocketLauncher* Rocket = Cast<AUTPlusWeap_RocketLauncher>(this);
    if (!Context || !Generation || Context->Generation != *Generation
        || Context->bShotDispatched
        || Context->WaitingState.Get() != CompletingState
        || !UTOwner || Context->Owner.Get() != UTOwner || UTOwner->IsDead()
        || UTOwner->GetWeapon() != this || UTOwner->GetPendingWeapon()) return false;
    const bool bCompletingEquip = Context->bDeferredEquip
        && CompletingState == EquippingState && EquippingState
        && EquippingState->PendingFireSequence == Context->FireMode
        && Cast<UUTWeaponStateFiring_Transactional>(Context->ExpectedFiringState.Get()) != nullptr;
    if (!Context->bDeferredState && !bCompletingEquip) return false;
    // BringUpFinished scans ActiveState before replaying its queued mode. A Stop
    // can clear that mode's pawn bit while charged/zoom remains held, so commit
    // the accepted transactional equip request here regardless of those bits.
    // Clearing its context below also clears stock's queue to prevent a replay.
    // Charged completion must not discard load/burst work. Other stock states
    // reach this helper only when they themselves request ActiveState.
    if (Charged && (!Rocket || Rocket->NumLoadedRockets > 0
        || GetWorldTimerManager().IsTimerActive(Charged->GraceTimerHandle)
        || GetWorldTimerManager().IsTimerActive(Charged->LoadTimerHandle)
        || GetWorldTimerManager().IsTimerActive(Charged->FireLoadedRocketHandle)
        || GetWorldTimerManager().IsTimerActive(Charged->RefireCheckHandle))) return false;

    const uint8 Mode = Context->FireMode;
    AUTGameState* GameState = GetWorld()->GetGameState<AUTGameState>();
    if (!HasAmmo(Mode) || UTOwner->IsFiringDisabled() || !AllowServerFireMode(Mode)
        || (GameState && GameState->PreventWeaponFire()))
    {
        ClearDeferredEquipFireContext(true, TEXT("commit_policy"));
        return false;
    }
    Context->bDispatchReady = true;
    if (!HasAcceptedTransactionalRequest(Mode)) return false;
    // Synchronous recovery inside the accepting RPC must leave consumption and
    // cleanup to that RPC. Mark the context ready for its ordinary dispatch.
    if (HasScopedTransactionalAim(this)) return false;
    const uint32 CommitGeneration = Context->Generation;
    const int32 Event = Context->FireEventIndex;
    const TWeakObjectPtr<AUTCharacter> Owner(Context->Owner);
    UUTWeaponState* Target = Context->ExpectedFiringState.Get();
    CurrentFireMode = Mode;
    CurrentlyFiringMode = Mode;
    if (FireModeActiveState.IsValidIndex(Mode)) FireModeActiveState[Mode] = 1;
    // A false-pending equip request previously fired in stock's explicit replay,
    // which uses delayed-shot position on dedicated servers. Preserve that
    // timing input without treating it as authorization for this dispatch.
    const bool bUseEquipReplayTiming = bCompletingEquip && !UTOwner->IsPendingFire(Mode);
    const bool bPreviousNetDelayedShot = bNetDelayedShot;
    if (bUseEquipReplayTiming) bNetDelayedShot = GetNetMode() == NM_DedicatedServer;
    // Enter the accepted target after stock completion, even after its Stop.
    // No generic StartFire, synthetic input, or new request/event is created.
    GotoState(Target);

    Context = DeferredEquipFireContexts.Find(Key);
    Generation = DeferredEquipFireGenerations.Find(Key);
    if (Context && Generation && *Generation == CommitGeneration
        && Context->Generation == CommitGeneration && UTOwner == Owner.Get())
    {
        if (bUseEquipReplayTiming && UTOwner && UTOwner->GetWeapon() == this
            && CurrentState == Target && !IsPendingKillPending())
        {
            bNetDelayedShot = bPreviousNetDelayedShot;
        }
        const bool bShot = Context->bShotDispatched;
        const bool bReleased = Context->bReleaseSeen;
        ClearDeferredEquipFireContext(false, TEXT("dispatch_failed"));
        if (bReleased && UTOwner && UTOwner->GetWeapon() == this && CurrentState == Target)
        {
            UTOwner->SetPendingFire(Mode, false);
            if (bShot)
            {
                FTimerDelegate Release;
                Release.BindUObject(this, &AUTWeaponFix::ReconcileDeferredEquipRelease,
                    Mode, Event, CommitGeneration, Owner);
                GetWorldTimerManager().SetTimerForNextTick(Release);
            }
        }
    }
    return true;
}


void AUTWeaponFix::CompleteAcceptedRateFire(uint8 FireModeNum, uint32 ContextGeneration)
{
    const TWeakObjectPtr<AUTWeaponFix> Key(this);
    FDeferredEquipFireContext* Context = DeferredEquipFireContexts.Find(Key);
    const uint32* Generation = DeferredEquipFireGenerations.Find(Key);
    if (!Context || !Generation || *Generation != ContextGeneration
        || Context->Generation != ContextGeneration || !Context->bDeferredRate
        || Context->bShotDispatched || Context->FireMode != FireModeNum) return;
    UWorld* World = GetWorld();
    AUTGameState* GS = World ? World->GetGameState<AUTGameState>() : nullptr;
    UUTWeaponState* Target = Context->ExpectedFiringState.Get();
    const float Now = World ? World->GetTimeSeconds() : -1.f;
    const bool bLeavingZoom = Cast<UUTWeaponStateZooming>(CurrentState) != nullptr;
    const bool bStateAllowed = CurrentState == ActiveState || bLeavingZoom
        || Cast<UUTWeaponStateFiring_Transactional>(CurrentState) != nullptr;
    if (!World || !RequiresTransactionalRequest() || !UTOwner || UTOwner->IsDead()
        || UTOwner->IsPendingKillPending() || IsPendingKillPending()
        || Context->Owner.Get() != UTOwner || UTOwner->GetWeapon() != this
        || UTOwner->GetPendingWeapon() || !FiringState.IsValidIndex(FireModeNum)
        || FiringState[FireModeNum] != Target || !Cast<UUTWeaponStateFiring_Transactional>(Target)
        || !bStateAllowed || !HasAmmo(FireModeNum) || UTOwner->IsFiringDisabled()
        || !AllowServerFireMode(FireModeNum) || (GS && GS->PreventWeaponFire())
        || Context->RateFireOrigin.ContainsNaN()
        || Now < Context->ServerAcceptTime || Now - Context->ServerAcceptTime > Context->RateMaxAge)
    {
        ClearDeferredEquipFireContext(true, TEXT("rate_commit_lifetime_policy_or_age"));
        return;
    }
    const bool bProjectile = ProjClass.IsValidIndex(FireModeNum) && ProjClass[FireModeNum] != nullptr;
    const float Age = Now - Context->ServerAcceptTime;
    const float RequiredRewind = bProjectile
        ? Context->RateObservedRTTMs * 0.0005f + Age : Context->RatePredictionTime + Age;
    const float RewindCap = FMath::Max(0.f, bProjectile ? ProjectilePredictionCapMs : MaxRewindMs) * 0.0005f;
    if (RequiredRewind > RewindCap + SMALL_NUMBER)
    {
        ClearDeferredEquipFireContext(true, TEXT("rate_history_budget_exceeded"));
        return;
    }
    for (const FSavedPosition& Position : UTOwner->SavedPositions)
    {
        if (Position.bTeleported && Position.Time >= Context->ServerAcceptTime)
        {
            ClearDeferredEquipFireContext(true, TEXT("rate_owner_teleported"));
            return;
        }
    }
    const TArray<float>* ActualTimes = ServerActualFireTimes.Find(Key);
    const float LastActual = ActualTimes && ActualTimes->IsValidIndex(FireModeNum)
        ? (*ActualTimes)[FireModeNum] : 0.f;
    const float Refire = GetRefireTime(FireModeNum);
    const float LegalTime = FMath::Max(Context->RateDueTime, LastActual + Refire);
    if (!FMath::IsFinite(Refire) || Refire <= 0.f || LegalTime > Context->ServerAcceptTime + Context->RateMaxAge)
    {
        ClearDeferredEquipFireContext(true, TEXT("rate_cadence_changed"));
        return;
    }
    if (Now + SMALL_NUMBER < LegalTime)
    {
        FTimerDelegate Retry;
        Retry.BindUObject(this, &AUTWeaponFix::CompleteAcceptedRateFire, FireModeNum, ContextGeneration);
        GetWorldTimerManager().SetTimer(Context->RateTimer, Retry, FMath::Max(0.001f, LegalTime - Now), false);
        return;
    }
    Context->bDispatchReady = true;
    const bool bReleased = Context->bReleaseSeen || !UTOwner->IsPendingFire(FireModeNum);
    const TWeakObjectPtr<AUTCharacter> ExpectedOwner(UTOwner);
    const int32 Event = Context->FireEventIndex;
    ClearDeferredActiveState();
    // Zoom has no firing tail to cancel. Keep its held input, as the ordinary
    // stock zoom-to-primary handoff does, while dispatching this accepted shot.
    if (CurrentState != ActiveState && CurrentState != Target && !bLeavingZoom)
        UTOwner->SetPendingFire(CurrentFireMode, false);
    CurrentFireMode = FireModeNum;
    CurrentlyFiringMode = FireModeNum;
    for (int32 Mode = 0; Mode < FireModeActiveState.Num(); ++Mode)
        FireModeActiveState[Mode] = Mode == FireModeNum ? 1 : 0;
    // The reservation owns exactly one dispatch even after release. Re-latch
    // only synchronously for the stock continuation gate, then restore release.
    UTOwner->SetPendingFire(FireModeNum, true);
    NCFireDiagnostics::FRequestScope Trace(this, FireModeNum, Event, ContextGeneration);
    if (CurrentState == Target)
        Cast<UUTWeaponStateFiring_Transactional>(Target)->TransactionalFire();
    else
        GotoState(Target);
    Context = DeferredEquipFireContexts.Find(Key);
    Generation = DeferredEquipFireGenerations.Find(Key);
    if (!Context || !Generation || *Generation != ContextGeneration
        || Context->Generation != ContextGeneration || UTOwner != ExpectedOwner.Get()) return;
    const bool bShot = Context->bShotDispatched;
    ClearDeferredEquipFireContext(false, TEXT("rate_dispatch_failed"));
    if (bShot && UTOwner)
    {
        NCFireDiagnostics::Record(this, TEXT("ACK_SENT"), FireModeNum, Event, ContextGeneration);
        ClientConfirmFireEvent(FireModeNum, Event);
    }
    if (bReleased && UTOwner && UTOwner->GetWeapon() == this && CurrentState == Target)
    {
        UTOwner->SetPendingFire(FireModeNum, false);
        if (bShot)
        {
            FTimerDelegate Release;
            Release.BindUObject(this, &AUTWeaponFix::ReconcileDeferredEquipRelease,
                FireModeNum, Event, ContextGeneration, ExpectedOwner);
            GetWorldTimerManager().SetTimerForNextTick(Release);
        }
    }
    PromoteFollowingRateFire();
}

void AUTWeaponFix::PromoteFollowingRateFire()
{
    const TWeakObjectPtr<AUTWeaponFix> Key(this);
    const FDeferredEquipFireContext* Following = FollowingRateFireContexts.Find(Key);
    if (!Following || DeferredEquipFireContexts.Contains(Key)) return;
    const FDeferredEquipFireContext Copy = *Following;
    FollowingRateFireContexts.Remove(Key);
    DeferredEquipFireContexts.Add(Key, Copy);
    DeferredEquipFireGenerations.Add(Key, Copy.Generation);
    FDeferredEquipFireContext* Live = DeferredEquipFireContexts.Find(Key);
    FTimerDelegate Commit;
    Commit.BindUObject(this, &AUTWeaponFix::CompleteAcceptedRateFire, Copy.FireMode, Copy.Generation);
    const float Delay = FMath::Max(0.001f, Copy.RateDueTime - GetWorld()->GetTimeSeconds());
    GetWorldTimerManager().SetTimer(Live->RateTimer, Commit, Delay, false);
}

void AUTWeaponFix::ClearDeferredEquipFireContext(bool bInvalidateGeneration, const TCHAR* Reason)
{
	// Clearing the stock one-slot queue is correct only when the matching
	// NetcodePlus context is being superseded or its equip lifetime is ending.
	// A physical Stop merely marks bReleaseSeen and deliberately does not call here.
	const TWeakObjectPtr<AUTWeaponFix> WeaponKey(this);
	FDeferredEquipFireContext* const Context = DeferredEquipFireContexts.Find(WeaponKey);
	if (Context != nullptr && Context->bDeferredEquip && EquippingState != nullptr
		&& EquippingState->PendingFireSequence == Context->FireMode)
	{
		EquippingState->PendingFireSequence = INDEX_NONE;
	}
    if (Context && !Context->bShotDispatched && NCFireDiagnostics::Enabled())
        NCFireDiagnostics::Record(this, TEXT("CANCEL"), Context->FireMode, Context->FireEventIndex, Context->Generation,
            FString::Printf(TEXT("reason=%s ageMs=%.3f deferredEquip=%d deferredState=%d"), Reason,
                (GetWorld()->GetTimeSeconds() - Context->ServerAcceptTime) * 1000.f, Context->bDeferredEquip, Context->bDeferredState));
    if (Context && !Context->bShotDispatched && FireProvenance())
    {
        UE_LOG(LogUTWeaponFix, Warning,
            TEXT("[NCFireAuth] CANCEL weapon=%s mode=%d event=%d generation=%u reason=%s"),
            *GetName(), Context->FireMode, Context->FireEventIndex, Context->Generation, Reason);
    }
    if (Context && bInvalidateGeneration)
    {
        bIsTransactionalFire = false;
        CachedTransactionalRotation = FRotator::ZeroRotator;
        ScopedTransactionalAimWeapons.Remove(this);
    }
    if (Context && Context->bDeferredRate)
        GetWorldTimerManager().ClearTimer(Context->RateTimer);
    if (bInvalidateGeneration)
    {
        const FDeferredEquipFireContext* Following = FollowingRateFireContexts.Find(WeaponKey);
        if (Following && NCFireDiagnostics::Enabled())
            NCFireDiagnostics::Record(this, TEXT("CANCEL"), Following->FireMode,
                Following->FireEventIndex, Following->Generation,
                FString::Printf(TEXT("reason=rate_following_%s"), Reason));
        FollowingRateFireContexts.Remove(WeaponKey);
    }
	DeferredEquipFireContexts.Remove(WeaponKey);
	if (bInvalidateGeneration)
	{
		DeferredEquipFireGenerations.Remove(WeaponKey);
	}
}


void AUTWeaponFix::ReconcileDeferredEquipRelease(uint8 FireModeNum,
	int32 InFireEventIndex, uint32 ContextGeneration,
	TWeakObjectPtr<AUTCharacter> ExpectedOwner)
{
	AUTCharacter* const Owner = ExpectedOwner.Get();
	const TWeakObjectPtr<AUTWeaponFix> WeaponKey(this);
	const uint32* const ActiveGeneration = DeferredEquipFireGenerations.Find(WeaponKey);
	const bool bStillOwnsCommittedShot = Role == ROLE_Authority
		&& ActiveGeneration != nullptr
		&& *ActiveGeneration == ContextGeneration
		&& Owner != nullptr
		&& UTOwner == Owner
		&& Owner->GetWeapon() == this
		&& FiringState.IsValidIndex(FireModeNum)
		&& FiringState[FireModeNum] != nullptr
		&& GetCurrentState() == FiringState[FireModeNum]
		&& LastProcessedStopEventIndex.IsValidIndex(FireModeNum)
		&& LastProcessedStopEventIndex[FireModeNum] >= InFireEventIndex;

	if (!bStillOwnsCommittedShot)
	{
		// Do not leave the external generation table holding this weapon forever
		// when the callback loses its firing-state/owner race. Never remove a newer
		// generation that superseded this callback.
		if (ActiveGeneration != nullptr && *ActiveGeneration == ContextGeneration)
		{
			DeferredEquipFireGenerations.Remove(WeaponKey);
		}
		UE_LOG(LogUTWeaponFix, Verbose,
			TEXT("[DeferredEquipFire] POST_COMMIT_STOP stale mode=%d event=%d generation=%u state=%s"),
			FireModeNum, InFireEventIndex, ContextGeneration,
			GetCurrentState() ? *GetCurrentState()->GetName() : TEXT("null"));
		return;
	}

	DeferredEquipFireGenerations.Remove(WeaponKey);
	UE_LOG(LogUTWeaponFix, Verbose,
		TEXT("[DeferredEquipFire] POST_COMMIT_STOP mode=%d event=%d generation=%u"),
		FireModeNum, InFireEventIndex, ContextGeneration);
	StopFireInternal(FireModeNum);
}


bool AUTWeaponFix::BeginFiringSequence(uint8 FireModeNum, bool bClientFired)
{
	// BringUpFinished calls GotoActiveState() first, which can synchronously enter
	// FiringState and call FireShot, then calls BeginFiringSequence while the stock
	// EquippingState::PendingFireSequence is still live. That narrow window is the
	// replay boundary for the payload accepted by ServerStartFireFixed.
	const TWeakObjectPtr<AUTWeaponFix> WeaponKey(this);
	FDeferredEquipFireContext* DeferredContext = DeferredEquipFireContexts.Find(WeaponKey);
	const uint32* ActiveGeneration = DeferredEquipFireGenerations.Find(WeaponKey);
	const bool bDeferredReplayBoundary = Role == ROLE_Authority
		&& bClientFired
		&& DeferredContext != nullptr
		&& ActiveGeneration != nullptr
		&& DeferredContext->Generation == *ActiveGeneration
		&& DeferredContext->FireMode == FireModeNum
		&& DeferredContext->Owner.Get() == UTOwner
        && DeferredContext->bDeferredEquip
		&& CurrentState != EquippingState
		&& EquippingState != nullptr
		&& EquippingState->PendingFireSequence == FireModeNum;

    const uint32 ReplayGeneration = bDeferredReplayBoundary ? DeferredContext->Generation : 0;

    NCFireDiagnostics::SequenceBegin(this, FireModeNum, true);
	const bool bResult = Super::BeginFiringSequence(FireModeNum, bClientFired);
    NCFireDiagnostics::SequenceEnd(this, FireModeNum, true, bResult);

	// Super can synchronously fire, remove, or destroy the weapon. Re-find the
	// external context instead of retaining a pointer across that call.
	DeferredContext = DeferredEquipFireContexts.Find(WeaponKey);
	ActiveGeneration = DeferredEquipFireGenerations.Find(WeaponKey);
	if (bDeferredReplayBoundary
		&& DeferredContext != nullptr
        && DeferredContext->Generation == ReplayGeneration
		&& ActiveGeneration != nullptr
		&& DeferredContext->Generation == *ActiveGeneration
		&& DeferredContext->FireMode == FireModeNum
		&& DeferredContext->Owner.Get() == UTOwner)
	{
		const bool bShotDispatched = DeferredContext->bShotDispatched;
		const bool bReleaseSeen = DeferredContext->bReleaseSeen;
		const int32 FireEvent = DeferredContext->FireEventIndex;
		const uint32 ContextGeneration = DeferredContext->Generation;
		const TWeakObjectPtr<AUTCharacter> ExpectedOwner = DeferredContext->Owner;

		UE_LOG(LogUTWeaponFix, Verbose,
			TEXT("[DeferredEquipFire] COMMIT mode=%d event=%d generation=%u shot=%d release=%d"),
			FireModeNum, FireEvent, ContextGeneration,
			bShotDispatched ? 1 : 0, bReleaseSeen ? 1 : 0);

		// Super has completed the one synchronous replay attempt. Keep the generation
		// alive for the guarded next-tick release, but make re-entry unable to consume
		// this payload a second time.
		ClearDeferredEquipFireContext(false, TEXT("dispatch_failed"));
		if (bReleaseSeen && UTOwner != nullptr && UTOwner->GetWeapon() == this)
		{
			// The stock replay re-latches PendingFire inside BeginFiringSequence.
			// Honor the already-accepted Stop immediately so a weapon switch cannot
			// carry one frame of server-only held input into the next weapon.
			UTOwner->SetPendingFire(FireModeNum, false);
		}

		if (bShotDispatched && bReleaseSeen)
		{
			FTimerDelegate ReleaseDelegate;
			ReleaseDelegate.BindUObject(this,
				&AUTWeaponFix::ReconcileDeferredEquipRelease,
				FireModeNum, FireEvent, ContextGeneration, ExpectedOwner);
			GetWorldTimerManager().SetTimerForNextTick(ReleaseDelegate);
		}
	}

	return bResult;
}






void AUTWeaponFix::FireShot()
{
	if (CurrentFireMode == 0 && ShockInputTraceInputComponent != nullptr
		&& Cast<AUTPlusShockRifle>(this) != nullptr)
	{
		NCShockInputTrace::RecordFireShot(this,
			GetCurrentState() ? GetCurrentState()->GetFName() : NAME_None);
	}

	const uint8 BufferedDispatchMode = CurrentFireMode;
	const bool bBufferedShockDispatch = BufferedDispatchMode < 2
		&& bBufferedClickPending[BufferedDispatchMode]
		&& IsShockPrimaryClickBuffer(this, BufferedDispatchMode)
		&& HasScopedTransactionalAim(this);

	if (RocketPrimaryDiagFor(this, CurrentFireMode))
	{
		UE_LOG(LogUTWeaponFix, Warning,
			TEXT("[RocketM1Diag] FIRE_SHOT_ENTER frame=%u t=%.4f role=%d net=%d local=%d currentMode=%d tracker=%d state=%s pending0=%d active0=%d trans=%d delayed=%d lft0=%.4f"),
			(uint32)GFrameCounter, GetWorld() ? GetWorld()->GetTimeSeconds() : -1.f,
			(int32)Role, (int32)GetNetMode(), (UTOwner && UTOwner->IsLocallyControlled()) ? 1 : 0,
			CurrentFireMode, CurrentlyFiringMode,
			GetCurrentState() ? *GetCurrentState()->GetClass()->GetName() : TEXT("null"),
			(UTOwner && UTOwner->IsPendingFire(0)) ? 1 : 0,
			FireModeActiveState.IsValidIndex(0) ? FireModeActiveState[0] : 255,
			bIsTransactionalFire ? 1 : 0, bNetDelayedShot ? 1 : 0,
			LastFireTime.IsValidIndex(0) ? LastFireTime[0] : -1.f);
	}

	// --- REPLAY PLAYBACK: skip all NC prediction/rewind, use stock behavior ---
	// During instant replay, there's no server to do the rewind dance with.
	// Fake projectile handoff, ServerStartFireFixed RPCs, and ClientHitChar
	// prediction all break in replay context. Stock FireShot just spawns the
	// visual projectile directly which is all replay needs.
	UWorld* ReplayWorld = GetWorld();
	if (ReplayWorld && ReplayWorld->DemoNetDriver && ReplayWorld->DemoNetDriver->IsPlaying())
	{
		Super::FireShot();
		if (bBufferedShockDispatch)
		{
			bBufferedClickPending[BufferedDispatchMode] = false;
			ScopedTransactionalAimWeapons.Remove(this);
			CachedTransactionalRotation = FRotator::ZeroRotator;
		}
		return;
	}

    if (Role == ROLE_Authority && NCClientFireTiming::IsLocal(this))
    {
        NCClientFireTiming::Record(this, CurrentFireMode, true);
    }

	// --- CLIENT SIDE ---
	if (Role < ROLE_Authority)
	{
		// (Keep existing Client Logic unchanged)
		UWorld* World = GetWorld();
		if (!World) return;

		int32 NextEventIndex = GetNextClientFireEventIndex(CurrentFireMode);
		if (ClientFireEventIndex.IsValidIndex(CurrentFireMode))
			ClientFireEventIndex[CurrentFireMode] = NextEventIndex;

        // Local cooldowns use the TimerManager clock. This legacy timestamp
        // remains a world-time observation and cannot accumulate future debt.
        NCClientFireTiming::Record(this, CurrentFireMode, true);
        if (LastFireTime.IsValidIndex(CurrentFireMode))
        {
            LastFireTime[CurrentFireMode] = World->GetTimeSeconds();
        }
		FRotator ClientRot = bBufferedShockDispatch
			? CachedTransactionalRotation
			: (GetUTOwner() ? GetUTOwner()->GetViewRotation() : FRotator::ZeroRotator);
		if (bBufferedShockDispatch)
		{
			ClientRot.Normalize();
		}

        // Share one rotation between the fake, the ordinary 329 RPC and
        // resends. Keep the swept muzzle origin and all server checks intact.
        // Charged volleys use their own release protocol. Link uses stock fire.
        const bool bLaunch = !bBufferedShockDispatch && UTOwner && bFPFireFromCenter &&
            ProjClass.IsValidIndex(CurrentFireMode) && ProjClass[CurrentFireMode] &&
            ((CurrentFireMode == 0 && IsA<AUTPlusWeap_RocketLauncher>()) ||
             (CurrentFireMode < 2 && IsA<AUTPlusFlakCannon>()) ||
             (CurrentFireMode == 1 && (IsA<AUTWeap_Minigun_Plus>() || NCRegularShock(this))));
        const FRotator DispatchAim = ClientRot;
        // Off keeps November 329's firing-time rotation. Buffered Shock already
        // supplied its saved rotation. Read the preference once per shot.
        const bool bClickFrameAim = NCPlusPerformanceSettings::GetClickFrameAim();
        const bool bUseProjectileView = bClickFrameAim && bLaunch && NCProjectileFrameAim.GetValueOnGameThread() == 1;
        const bool bProjectileFrame = bUseProjectileView && NCFrameView::SubmittedAim(this, UTOwner, ClientRot);
        if (bLaunch && NCProjectileTrace.GetValueOnGameThread())
            UE_LOG(LogUTWeaponFix,Log,TEXT("[NCProj] AIM weapon=%s mode=%d event=%d applied=%d dispatch=%.4f,%.4f selected=%.4f,%.4f reason=%s"),
                *GetName(), CurrentFireMode, NextEventIndex, int(bProjectileFrame),
                DispatchAim.Pitch, DispatchAim.Yaw, ClientRot.Pitch, ClientRot.Yaw,
                bProjectileFrame ? TEXT("ok") : bUseProjectileView ? NCFrameView::Reason() : TEXT("off"));

        NCFrameShot::FScope LocalFrame;
        TGuardValue<NCFrameShot::FScope*> FrameScope(NCFrameShot::Trace, &LocalFrame);
        NCFrameShot::FPacket Ordinary;
        // Keep the negotiated pose/ordering path available in both modes.
        // No historical offer may change the direction selected for this input.
        const bool bEligible = !bBufferedShockDispatch && UTOwner && bFPFireFromCenter &&
            NCFrameShot::Enabled() && IsDrawnViewRifle(this, CurrentFireMode) &&
            bTrackHitScanReplication && InstantHitInfo.IsValidIndex(CurrentFireMode) &&
            InstantHitInfo[CurrentFireMode].DamageType != nullptr &&
            InstantHitInfo[CurrentFireMode].ConeDotAngle <= 0.f &&
            (!ProjClass.IsValidIndex(CurrentFireMode) || !ProjClass[CurrentFireMode]);
        const bool bRiflePeer = bEligible && (!bClickFrameAim || NCFireAnchor::Mode() == 1) &&
            NCFrameShot::PeerFor(this, UTOwner);
        const bool bRifleAim = bClickFrameAim && bRiflePeer &&
            NCFrameView::SubmittedAim(this, UTOwner, ClientRot);
        if (bEligible || bLaunch)
        {
            // Scope before *both* traces, including a valid zero rotation.
            CachedTransactionalRotation = ClientRot;
            ScopedTransactionalAimWeapons.Add(this);
        }
        if (bEligible)
        {
            NCFrameHistory::Reference Ref;
            const FRotator& Aim = ClientRot;
            FVector Eye = FVector::ZeroVector;
            const float Stamp = UTOwner->GetCurrentSynchTime(false);
            const float Muzzle = bFPIgnoreInstantHitFireOffset ? 0.f : FireOffset.X;
            const TCHAR* Why = !bRiflePeer ? TEXT("peer") :
                bClickFrameAim && !bRifleAim ? NCFrameView::Reason() :
                (Stamp <= 0.f || Stamp == 1.f) ? TEXT("stamp") :
                !NCFrameView::ReadyGeometry(this, UTOwner, Eye) ? NCFrameView::Reason() :
                NCFrameHistory::Read(UTOwner, this, Stamp, Ref, Eye, Aim, Muzzle, false);
            // A fast turn can exceed the previous movement marker's angle limit.
            // Keep the ordinary claim (including its head offset) instead of
            // sending an inadmissible offer. Server checks are unchanged.
            if (!bClickFrameAim && FCString::Strcmp(Why, TEXT("ok")) == 0 &&
                (!NCFrameAxisFits(Aim.Pitch, Ref.Aim.Pitch) || !NCFrameAxisFits(Aim.Yaw, Ref.Aim.Yaw)))
                Why = TEXT("aim_delta");
            // A live core still takes the ordinary combo path. Only the historical
            // origin and targets are vetoed, never the selected camera direction.
            if (FCString::Strcmp(Why,TEXT("ok")) == 0 && NCCoreLane(this,GetFireStartLoc(),Aim.Vector(),Eye,Aim.Vector()))
                Why = TEXT("core");
            if (FCString::Strcmp(Why,TEXT("ok")) == 0)
            {
                Ordinary.Stamp = Stamp;
                Ordinary.Origin = GetFireStartLoc();
                const FVector Direction = GetAdjustedAim(Ordinary.Origin).Vector();
                const auto& Info = InstantHitInfo[CurrentFireMode];
                const FVector End = Ordinary.Origin + Direction * Info.TraceRange;
                FHitResult Check;
                AUTWeaponFix::HitScanTrace(Ordinary.Origin, End, Info.TraceHalfSize, Check, 0.f);
                AUTCharacter* Body = Cast<AUTCharacter>(Check.Actor.Get());
                FVector Delta;
                float Miss;
                if (Body && ShotIntersectsRenderedCapsule(Body, Ordinary.Origin, End,
                    Info.TraceHalfSize, Delta, Miss))
                {
                    Ordinary.Claim = Body;
                    if (IsA<AUTPlusSniper>() && Body->GetMesh())
                    {
                        const FVector Head = Body->GetMesh()->GetSocketLocation(Body->HeadBone)
                            + FVector(0.f,0.f,Body->HeadHeight);
                        if (FMath::PointDistToLine(Head,Direction,Check.Location) < Body->HeadRadius * Body->HeadScale)
                            Ordinary.Head = Head - Body->GetActorLocation();
                    }
                }
                LocalFrame.Weapon = this;
                LocalFrame.Mode = CurrentFireMode;
                LocalFrame.Start = Eye + Aim.Vector()*Muzzle;
                LocalFrame.bView = true;
            }
            if (NCFrameShot::Debug())
                UE_LOG(LogUTWeaponFix,Log,TEXT("[NCFrame] CLIENT event=%d applied=%d reason=%s submitted=%d consistent=%d"),
                    NextEventIndex,int(LocalFrame.bView),Why,int(bRifleAim),int(bClickFrameAim));
        }

        // Buffered Shock was scoped separately by its payload callback.

		uint8 ZOffset = 0;
		if (UTOwner)
		{
			const float RawOffset = UTOwner->GetPawnViewLocation().Z - UTOwner->GetActorLocation().Z;
			ZOffset = EncodeClientFireZOffset(RawOffset, UTOwner->BaseEyeHeight,
				CVarAlwaysSendFireZ.GetValueOnGameThread() != 0);
		}

		AUTCharacter* ClientHitChar = nullptr;
		FVector ClientHeadOffset = FVector::ZeroVector;
		float AttribVisualMissBy = 0.0f;
		bool bHighConfidenceHitsoundGeometry = false;
		if (bTrackHitScanReplication && InstantHitInfo.IsValidIndex(CurrentFireMode) &&
			InstantHitInfo[CurrentFireMode].DamageType != NULL &&
			InstantHitInfo[CurrentFireMode].ConeDotAngle <= 0.0f)
		{
			const FVector SpawnLocation = GetFireStartLoc();
			const FRotator SpawnRotation = GetAdjustedAim(SpawnLocation);
			const FVector FireDir = SpawnRotation.Vector();
			const FVector EndTrace = SpawnLocation + FireDir * InstantHitInfo[CurrentFireMode].TraceRange;

			FHitResult PreHit;
			HitScanTrace(SpawnLocation, EndTrace, InstantHitInfo[CurrentFireMode].TraceHalfSize, PreHit, 0.0f);
			ClientHitChar = Cast<AUTCharacter>(PreHit.Actor.Get());
            if (LocalFrame.bView && (LocalFrame.bIncomplete ||
                LocalFrame.BodiesRead != NCFrameView::Count()))
            {
                // The actor set changed between capture and trace. All ordinary.
                LocalFrame.bIncomplete = true;
                ClientHitChar = nullptr;
            }

			// [HitAttrib.Client] capture: the anchor-trace result BEFORE the visual
			// filter, and the visual offset/missBy the filter measured.
			AUTCharacter* AttribPretraceHit = ClientHitChar;
			FVector AttribVisualOffset = FVector::ZeroVector;

			// ClientHitChar must mean "the ray crossed what I saw", not merely
			// "the ray crossed the invisible replicated actor anchor". TeamArenaCharacter's
			// network smoothing can leave the rendered mesh behind that anchor at high ping.
			if (ClientHitChar != nullptr)
			{
				FVector VisualOffset = FVector::ZeroVector;
				float VisualMissBy = 0.0f;
				const bool bVisualCapsuleHit = ShotIntersectsRenderedCapsule(
					ClientHitChar, SpawnLocation, EndTrace,
					InstantHitInfo[CurrentFireMode].TraceHalfSize, VisualOffset, VisualMissBy);
				AttribVisualOffset = VisualOffset;
				AttribVisualMissBy = VisualMissBy;
				const int32 VisualClaimDebug = CVarVisualHitscanClaimDebug.GetValueOnGameThread();

				if (!bVisualCapsuleHit)
				{
					if (VisualClaimDebug >= 1)
					{
						UE_LOG(LogUTWeaponFix, Warning,
							TEXT("[VisualClaim] REJECT %s actor candidate: visual offset=%s, missed rendered capsule by %.2fuu"),
							*ClientHitChar->GetName(), *VisualOffset.ToString(), VisualMissBy);
					}
					ClientHitChar = nullptr;
				}
				else if (VisualClaimDebug >= 2)
				{
					UE_LOG(LogUTWeaponFix, Warning,
						TEXT("[VisualClaim] ACCEPT %s actor candidate: visual offset=%s, visual margin=%.2fuu"),
						*ClientHitChar->GetName(), *VisualOffset.ToString(), -VisualMissBy);
				}

				if (ClientHitChar != nullptr)
				{
					const FVector AudibleTraceEnd = GetPredictedHitsoundTraceEnd(
						World, UTOwner, SpawnLocation, EndTrace,
						InstantHitInfo[CurrentFireMode].TraceHalfSize);
					FVector AudibleVisualOffset = FVector::ZeroVector;
					float AudibleVisualMissBy = 0.0f;
					const bool bAudibleCapsuleHit = ShotIntersectsRenderedCapsule(
						ClientHitChar, SpawnLocation, AudibleTraceEnd,
						InstantHitInfo[CurrentFireMode].TraceHalfSize,
						AudibleVisualOffset, AudibleVisualMissBy);
					bHighConfidenceHitsoundGeometry = bAudibleCapsuleHit &&
						AudibleVisualMissBy <= -PredictedHitsoundCapsuleInset;
				}
			}

			// 327 client-informed headshot (SECURE): report WHERE the client rendered the target's head —
			// the offset of its rendered mesh head bone from the target's body — but only when the shot
			// actually passed through that rendered head (normal radius). Under Force Models the client
			// renders the forced model's own head mesh here, so this IS "the head I saw". The server clamps
			// it into the head band and uses a normal sphere (see UTPlusSniper), so it can't be abused.
			// Zero = no claim (an honest head offset is never zero — the head is always above body centre).
			if (ClientHitChar != nullptr && !IsA<AUTPlusShockRifle>() && ClientHitChar->GetMesh())
			{
				FVector RenderedHead, HeadBase;
                if (LocalFrame.bView)
                {
                    if (!NCFrameView::Head(ClientHitChar,RenderedHead,HeadBase))
                    {
                        LocalFrame.bIncomplete = true;
                        RenderedHead = HeadBase = FVector::ZeroVector;
                    }
                }
                else
                {
                    RenderedHead = ClientHitChar->GetMesh()->GetSocketLocation(ClientHitChar->HeadBone)
                        + FVector(0.f,0.f,ClientHitChar->HeadHeight);
                    HeadBase = ClientHitChar->GetActorLocation();
                }
				const bool bThroughHead = FMath::PointDistToLine(RenderedHead, FireDir, PreHit.Location)
					< ClientHitChar->HeadRadius * ClientHitChar->HeadScale;
				if (bThroughHead)
				{
					ClientHeadOffset = RenderedHead - HeadBase;
				}
			}

			// [HitAttrib.Client] shooter-side half of the attribution table, same
			// cvar as the server line: what the anchor pre-trace crossed, how far
			// the rendered mesh sat from the replicated anchor (visOffset — the
			// smoothing term the claim filter corrects; animation pose is NOT in
			// it), the filter's missBy vs the rendered capsule, and the claim that
			// was actually sent. Lands in the SHOOTER's client log.
			if (CVarHitAttribDebug.GetValueOnGameThread() > 0)
			{
				const float ClientPing = (UTOwner && UTOwner->PlayerState) ? UTOwner->PlayerState->ExactPing : 0.f;
				const FString ShooterName = (UTOwner && UTOwner->PlayerState) ? UTOwner->PlayerState->PlayerName
					: (UTOwner ? UTOwner->GetName() : FString(TEXT("unknown")));
				const FString PretraceName = AttribPretraceHit
					? (AttribPretraceHit->PlayerState ? AttribPretraceHit->PlayerState->PlayerName : AttribPretraceHit->GetName())
					: FString(TEXT("none"));
				const TCHAR* ClaimSent = (ClientHitChar == nullptr)
					? TEXT("none") : (!ClientHeadOffset.IsZero() ? TEXT("head") : TEXT("body"));
				UE_LOG(LogUTWeaponFix, Log,
					TEXT("[HitAttrib.Client] shooter=%s ping=%.0f wep=%s mode=%d pretraceHit=%s speed=%.0f visOffset=%.1f visMissBy=%.1f claimSent=%s"),
					*ShooterName, ClientPing, *GetClass()->GetName(), CurrentFireMode,
					*PretraceName,
					AttribPretraceHit ? AttribPretraceHit->GetVelocity().Size() : 0.f,
					AttribVisualOffset.Size(), AttribVisualMissBy, ClaimSent);
			}
		}

		const float ClientTimestamp = GetWorld()->GetGameState()->GetServerWorldTimeSeconds();
		if (RocketPrimaryDiagFor(this, CurrentFireMode))
		{
			UE_LOG(LogUTWeaponFix, Warning,
				TEXT("[RocketM1Diag] CLIENT_SEND frame=%u t=%.4f serverT=%.4f event=%d mode=%d state=%s pending0=%d lft0=%.4f refire=%.4f"),
				(uint32)GFrameCounter, GetWorld()->GetTimeSeconds(), ClientTimestamp, NextEventIndex,
				CurrentFireMode, GetCurrentState() ? *GetCurrentState()->GetClass()->GetName() : TEXT("null"),
				(UTOwner && UTOwner->IsPendingFire(0)) ? 1 : 0,
				LastFireTime.IsValidIndex(0) ? LastFireTime[0] : -1.f, GetRefireTime(0));
		}
		// Ordinary input-driven shots already sent their marked move. This only
		// catches a fresh unsent frame when a timer/buffer dispatch bypassed that
		// prediction; projectile modes and retries retain their existing path.
		if (CVarFlushMoveBeforePrecisionFire.GetValueOnGameThread() != 0
			&& (Cast<AUTPlusShockRifle>(this) || Cast<AUTPlusSniper>(this))
			&& bTrackHitScanReplication && InstantHitInfo.IsValidIndex(CurrentFireMode)
			&& InstantHitInfo[CurrentFireMode].DamageType != nullptr
			&& InstantHitInfo[CurrentFireMode].ConeDotAngle <= 0.f
			&& (!ProjClass.IsValidIndex(CurrentFireMode) || ProjClass[CurrentFireMode] == nullptr)
			&& UTOwner && UTOwner->GetWeapon() == this)
		{
			if (UTeamArenaCharacterMovement* Movement = Cast<UTeamArenaCharacterMovement>(UTOwner->GetCharacterMovement()))
			{
				const bool bFlushed = Movement->FlushPendingMoveForShot();
				if (bFlushed && FireDbg())
				{
					UE_LOG(LogUTWeaponFix, Warning, TEXT("[NCFireMoveFlush] frame=%u event=%d mode=%d weapon=%s"),
						(uint32)GFrameCounter, NextEventIndex, CurrentFireMode, *GetName());
				}
			}
		}
        const float ClientMoveTime = UTOwner ? UTOwner->GetCurrentSynchTime(false) : -1.f;
        if (LocalFrame.bView && (LocalFrame.bIncomplete || ClientMoveTime != Ordinary.Stamp))
        {
            // No offer will be sent. Use the ordinary origin and claim for
            // the local effect as well as the commit and its retries.
            bHighConfidenceHitsoundGeometry = false;
            LocalFrame.bView = false;
            ClientHitChar = Ordinary.Claim.Get();
            ClientHeadOffset = Ordinary.Head;
        }

		// Client-side hitsound prediction for hitscan weapons.
		// Team-aware: predicting the ENEMY cue for a teammate (who on a no-FF
		// server takes no damage at all) is worse feedback than silence.
		if (ClientHitChar != nullptr && Role != ROLE_Authority &&
			bHighConfidenceHitsoundGeometry &&
			IsHighConfidencePredictedHitsoundTarget(ClientHitChar))
		{
			AClientHitsounds* HitsoundsMut = FindClientHitsoundsMutator();
			if (HitsoundsMut)
			{
				AUTGameState* HitsoundGS = GetWorld()->GetGameState<AUTGameState>();
				const bool bFriendlyTarget = HitsoundGS && HitsoundGS->OnSameTeam(UTOwner, ClientHitChar);
				const int32 Estimate = GetPredictedHitsoundDamage(CurrentFireMode, !ClientHeadOffset.IsZero());
				// Check before amp scaling and the friendly zero-damage cue. A
				// deferred prediction must never arm the duplicate-sound timer.
				if (Estimate != INDEX_NONE)
				{
					const int32 EstDamage = UTOwner
						? FMath::TruncToInt(UTOwner->DamageScaling * (float)Estimate) : Estimate;
					if (bFriendlyTarget || EstDamage > 0)
					{
						HitsoundsMut->PlayClientPredictedHitsound(EstDamage, bFriendlyTarget);
					}
				}
			}
		}
        const FVector ClientFireLoc = GetFireStartLoc();
        if (NCFireDiagnostics::Enabled()) NCFireDiagnostics::Record(this, TEXT("SEND"), CurrentFireMode, NextEventIndex, 0,
            NCFireDiagnostics::WireTimestamp(ClientTimestamp));
        if (LocalFrame.bView && !LocalFrame.bIncomplete && ClientMoveTime == Ordinary.Stamp)
        {
#if !UE_SERVER
            // Only the recipient of the new advert can send these non-firing
            // records. The original B5 offer and ordinary commit follow unchanged.
            auto* Peer6=NCFrameShot::PeerFor(this,UTOwner);
            if(Peer6 && Peer6->bSix && NCB6::Enabled() && ClientHitChar && ClientHeadOffset.IsZero())
            {
                const auto& View=NCFrameView::Snapshot();
                const int32 Count=View.Bodies.Num();
                const int32 Period=FMath::RoundToInt(View.Cadence*10000.f);
                if(Count>0 && Count<=NCB6::MaxBodies && Period>=10 && Period<=250 &&
                   ClientMoveTime>0.f && ClientMoveTime<524288.f)
                {
                    for(int32 J=0;J<Count;J+=2)
                    {
                        const auto& L=View.Bodies[J].Mark;
                        const auto R=J+1<Count?View.Bodies[J+1].Mark:NCB6::FMark();
                        ServerStartFireFixed(CurrentFireMode,NextEventIndex,ClientTimestamp,
                            FRotator::ZeroRotator,nullptr,uint8(J),
                            FVector(float(L.Key)/32768.f,float(R.Key)/32768.f,ClientMoveTime/1024.f),
                            NCB6::Transport,FVector(float(L.Age),float(R.Age),float(Period)));
                    }
                    if(NCFrameShot::Debug())UE_LOG(LogUTWeaponFix,Log,TEXT("[NCB6] SEND event=%d count=%d"),NextEventIndex,Count);
                }
            }
#endif
            // Reserved negative timestamp except legacy -1. Never enqueue or retry an offer.
            ServerStartFireFixed(CurrentFireMode, NextEventIndex, ClientTimestamp,
                ClientRot, ClientHitChar, ZOffset, ClientHeadOffset, -ClientMoveTime, ClientFireLoc);
        }
        const FRotator WireRot = ClientRot;
        AUTCharacter* WireClaim = LocalFrame.bView ? Ordinary.Claim.Get() : ClientHitChar;
        const FVector WireHead = LocalFrame.bView ? Ordinary.Head : ClientHeadOffset;
        const FVector WireOrigin = LocalFrame.bView ? Ordinary.Origin : ClientFireLoc;
        ServerStartFireFixed(CurrentFireMode, NextEventIndex, ClientTimestamp,
            WireRot, WireClaim, ZOffset, WireHead, ClientMoveTime, WireOrigin);
        QueueResendStartFireFixed(CurrentFireMode, NextEventIndex, ClientTimestamp,
            WireRot, WireClaim, ZOffset, WireHead, ClientMoveTime, WireOrigin);

		// Existing fake-projectile/effect path for non-buffered shots. Buffered
		// Shock already staged the same rotation before its pretrace.
		CachedTransactionalRotation = ClientRot;
        NCFireDiagnostics::FShotScope TraceShot(this, CurrentFireMode, NextEventIndex, 0, TEXT("fixed"));
		Super::FireShot();
		if (bBufferedShockDispatch)
		{
			// Commit marker consumed by OnBufferedClickRetryTimer.
			bBufferedClickPending[BufferedDispatchMode] = false;
		}
		ScopedTransactionalAimWeapons.Remove(this);
		CachedTransactionalRotation = FRotator::ZeroRotator;
	}
	else
		// --- SERVER SIDE ---
	{
        if (!Is329FireProtocolReady())
        {
            ClearDeferredEquipFireContext(true, TEXT("329_protocol_not_confirmed_at_dispatch"));
            return;
        }
        const TWeakObjectPtr<AUTWeaponFix> WeaponKey(this);
        FDeferredEquipFireContext* LiveContext = DeferredEquipFireContexts.Find(WeaponKey);
        const bool bAcceptedRequestDispatch = HasAcceptedTransactionalRequest(CurrentFireMode)
            && FiringState.IsValidIndex(CurrentFireMode) && CurrentState == FiringState[CurrentFireMode];
        const bool bTransactionalMode = Cast<UUTWeaponStateFiring_Transactional>(CurrentState) != nullptr
            || (FiringState.IsValidIndex(CurrentFireMode)
                && Cast<UUTWeaponStateFiring_Transactional>(FiringState[CurrentFireMode]) != nullptr);
        if (bTransactionalMode && RequiresTransactionalRequest() && !bAcceptedRequestDispatch)
        {
            NCFireDiagnostics::Record(this, TEXT("BLOCK_DISPATCH"), CurrentFireMode,
                LiveContext ? LiveContext->FireEventIndex : INDEX_NONE, LiveContext ? LiveContext->Generation : 0, TEXT("reason=no_live_authorization"));
            if (FireProvenance()) UE_LOG(LogUTWeaponFix, Warning,
                TEXT("[NCFireAuth] BLOCK_SHOT source=%s weapon=%s mode=%d event=%d generation=%u state=%s pending0=%d pending1=%d lftBefore=%.4f"),
                StockSyncWeapons.Contains(this) ? TEXT("StockSync") : TEXT("StateAutoNoContext"),
                *GetName(), CurrentFireMode, LiveContext ? LiveContext->FireEventIndex : INDEX_NONE,
                LiveContext ? LiveContext->Generation : 0,
                CurrentState ? *CurrentState->GetClass()->GetName() : TEXT("null"),
                UTOwner && UTOwner->IsPendingFire(0), UTOwner && UTOwner->IsPendingFire(1),
                LastFireTime.IsValidIndex(CurrentFireMode) ? LastFireTime[CurrentFireMode] : -1.f);
            // A duplicate callback inside the same consumed request must not undo
            // its valid firing state. Unowned entries receive a guarded rollback.
            if (!LiveContext) RecoverUnauthorizedTransactionalEntry();
            return;
        }
        if (!bTransactionalMode && !bIsTransactionalFire && !bNetDelayedShot
            && !(UTOwner && UTOwner->IsLocallyControlled())
            && !Cast<UUTWeaponStateFiringChargedRocket_Transactional>(CurrentState)
            && !(CurrentState && CurrentState->IsFiring()))
        {
            NCFireDiagnostics::Record(this, TEXT("BLOCK_DISPATCH"), CurrentFireMode, INDEX_NONE, 0,
                TEXT("reason=stock_inactive"), TEXT("stream"));
            if (FireProvenance()) UE_LOG(LogUTWeaponFix, Warning,
                TEXT("[NCFireAuth] BLOCK_SHOT source=StockInactive weapon=%s mode=%d"), *GetName(), CurrentFireMode);
            return;
        }
        // Copy before invoking any Blueprint/weapon hook: map storage may move or
        // disappear during firing, death, switch or nested request dispatch.
        FDeferredEquipFireContext AcceptedContext;
        if (bAcceptedRequestDispatch)
        {
            AcceptedContext = *LiveContext;
            float AnchorAge = 0.f;
            const bool bAnchorDispatchValid = NCFireAnchor::Dispatch(AcceptedContext.Anchor, GetWorld()->GetTimeSeconds(), AnchorAge);
            if (AcceptedContext.Anchor.bValid && NCFireAnchor::LogEnabled())
                UE_LOG(LogUTWeaponFix, Log, TEXT("[FireAnchor329] dispatch event=%d weapon=%s mode=%d policy=%d valid=%d extraMs=%.3f source=%s"),
                    AcceptedContext.FireEventIndex, *GetName(), CurrentFireMode, NCFireAnchor::Mode(),
                    bAnchorDispatchValid, AnchorAge * 1000.f, AcceptedContext.Source);
            if (AcceptedContext.Anchor.bValid && AcceptedContext.Anchor.bEnforce && NCFireAnchor::Mode() == 2 && !bAnchorDispatchValid)
            {
                // An enforced original epoch must never silently become a newer shot.
                ClearDeferredEquipFireContext(true, TEXT("anchor_expired_before_dispatch"));
                return;
            }
            auto& Choice = AcceptedContext.Frame;
            if (Choice.bCanApply)
            {
                NCFrameHistory::Reference Ref;
                const auto& Offer = Choice.Offer;
                const float Muzzle = bFPIgnoreInstantHitFireOffset ? 0.f : FireOffset.X;
                const FVector Offset = Offer.Aim.Vector() * Muzzle;
                if (!bAnchorDispatchValid || NCFireAnchor::Mode() != 1 ||
                    !NCFrameShot::PeerFor(this,UTOwner) || Offer.Mode != CurrentFireMode ||
                    Offer.Event != AcceptedContext.FireEventIndex ||
                    AcceptedContext.bDeferredEquip || AcceptedContext.bDeferredState || AcceptedContext.bDeferredRate ||
                    FindFireAnchor(this) || FindServerRateDispatch(this) ||
                    (Offer.bClaim && !IsLiveHitscanTarget(Offer.Claim.Get())) ||
                    FCString::Strcmp(NCFrameHistory::Read(UTOwner,this,Offer.Stamp,Ref,Offer.Origin,Offer.Aim,Muzzle,true),TEXT("ok")) ||
                    Ref.Earlier!=Choice.Earlier || !Choice.ServerEye.Equals(Ref.ServerEye,.1f))
                    Choice.Reason = TEXT("dispatch");
                else if (!IsDrawnViewRifle(this,CurrentFireMode) ||
                    NCCoreLane(this,UTOwner->GetPawnViewLocation(),AcceptedContext.ClientViewRot.Vector(),Choice.Eye,Offer.Aim.Vector()))
                    Choice.Reason = TEXT("core");
                else if (!NCFrameHistory::Clear(UTOwner,Choice.ServerEye,Choice.Eye,Offset))
                    Choice.Reason = TEXT("cover");
                else
                {
                    // Atomic commit. Until this point the original request is intact.
                    AcceptedContext.ClientViewRot = Offer.Aim;
                    AcceptedContext.ClientHitChar = Offer.Claim;
                    AcceptedContext.ClientHeadOffset = Offer.bClaim ? Offer.Head : FVector::ZeroVector;
                    AcceptedContext.ResolvedZOffset = UTOwner->GetPawnViewLocation().Z - UTOwner->GetActorLocation().Z;
                    Choice.bApplied = true;
                    Choice.Reason = TEXT("frame");
                }
            }
            LiveContext->bShotDispatched = true;
        }
        FServerRateDispatchScope RateScope(this, bAcceptedRequestDispatch ? &AcceptedContext : nullptr,
            GetWorld()->GetTimeSeconds());
        FFireAnchorScope AnchorScope(this, AcceptedContext.Anchor, GetWorld()->GetTimeSeconds());
        const FDeferredEquipFireContext* DeferredContext = &AcceptedContext;
        NCFrameShot::FScope ServerFrame;
        if (bAcceptedRequestDispatch && IsDrawnViewRifle(this,CurrentFireMode) &&
            (!NCRegularShock(this) || AcceptedContext.Frame.bApplied))
        {
            ServerFrame.Weapon = this;
            ServerFrame.Event = AcceptedContext.FireEventIndex;
            ServerFrame.Order.Mode = NCFrameShot::OrderPolicy.GetValueOnGameThread();
            ServerFrame.Mode = CurrentFireMode;
            ServerFrame.Start = AcceptedContext.Frame.Start;
            ServerFrame.Decision = &AcceptedContext.Frame;
            ServerFrame.bView = AcceptedContext.Frame.bApplied;
            // Without an accepted offer use the original 329 aim/start and only
            // server-owned sight lines. Never import the failed offer's eye.
            if ((ServerFrame.Order.Mode==4 || ServerFrame.Order.Mode==5) && !ServerFrame.bView && UTOwner)
            {
                AcceptedContext.Frame.ServerEye=UTOwner->GetPawnViewLocation();
                AcceptedContext.Frame.Eye=AcceptedContext.Frame.ServerEye;
            }
            ServerFrame.Claim = AcceptedContext.ClientHitChar;
            ServerFrame.bClaim = ServerFrame.Claim.IsValid();
        }
        TGuardValue<NCFrameShot::FScope*> FrameScope(NCFrameShot::Trace,&ServerFrame);

		const bool bPreviousTransactionalFire = bIsTransactionalFire;
		const bool bPreviousScopedAim = HasScopedTransactionalAim(this);
		const FRotator PreviousTransactionalRotation = CachedTransactionalRotation;
		const float PreviousFireZOffset = FireZOffset;
		const float PreviousFireZOffsetTime = FireZOffsetTime;
		AUTCharacter* const PreviousHitScanChar = ReceivedHitScanHitChar;
		const uint8 PreviousHitScanIndex = ReceivedHitScanIndex;
		const FVector PreviousHeadOffset = ReceivedHeadOffset;
		const uint8 PreviousFireEventIndex = FireEventIndex;

		if (bAcceptedRequestDispatch)
		{
			bIsTransactionalFire = true;
			CachedTransactionalRotation = DeferredContext->ClientViewRot;
			ScopedTransactionalAimWeapons.Add(this);
			FireEventIndex = (uint8)DeferredContext->FireEventIndex;

			// Wire zero means the click occurred at BaseEyeHeight, not "no value".
			// Always timestamp the resolved click-height so a stance change during
			// equip cannot move the authoritative origin away from the fake.
			FireZOffset = DeferredContext->ResolvedZOffset;
			FireZOffsetTime = GetWorld()->GetTimeSeconds();

			AUTCharacter* const DeferredHitChar = DeferredContext->ClientHitChar.Get();
			if (DeferredHitChar != nullptr && bTrackHitScanReplication)
			{
				ReceivedHitScanHitChar = DeferredHitChar;
				ReceivedHitScanIndex = (uint8)DeferredContext->FireEventIndex;
				ReceivedHeadOffset = DeferredContext->ClientHeadOffset;
			}
			else
			{
				ReceivedHitScanHitChar = nullptr;
				ReceivedHitScanIndex = 0;
				ReceivedHeadOffset = FVector::ZeroVector;
			}

			UE_LOG(LogUTWeaponFix, Verbose,
				TEXT("[DeferredEquipFire] DISPATCH mode=%d event=%d generation=%u release=%d aim=%s"),
				DeferredContext->FireMode, DeferredContext->FireEventIndex,
				DeferredContext->Generation, DeferredContext->bReleaseSeen ? 1 : 0,
				*DeferredContext->ClientViewRot.ToString());
		}

        const TCHAR* ShotSource = bAcceptedRequestDispatch ? AcceptedContext.Source
            : UTOwner && Cast<AUTBot>(UTOwner->Controller) ? TEXT("Bot")
            : GetNetMode() == NM_Standalone ? TEXT("Standalone")
            : UTOwner && UTOwner->IsLocallyControlled() ? TEXT("ListenHost")
            : Cast<UUTWeaponStateFiringChargedRocket_Transactional>(CurrentState) ? TEXT("ChargedDirect")
            : TEXT("StockManaged");
        NCFireDiagnostics::FShotScope TraceShot(this, CurrentFireMode,
            bAcceptedRequestDispatch ? AcceptedContext.FireEventIndex : INDEX_NONE,
            bAcceptedRequestDispatch ? AcceptedContext.Generation : 0, bAcceptedRequestDispatch ? TEXT("fixed") : TEXT("stream"));
        FNCFireObservation Observation(this, ShotSource, CurrentFireMode,
            bAcceptedRequestDispatch ? AcceptedContext.FireEventIndex : INDEX_NONE,
            bAcceptedRequestDispatch ? AcceptedContext.Generation : 0);
        if (bAcceptedRequestDispatch)
        {
            Observation.AcceptedRoute = AcceptedContext.bAcceptedViaRetry ? TEXT("retry") : TEXT("initial");
            Observation.AcceptTime = AcceptedContext.ServerAcceptTime;
        }
        if (FireProvenance()) UE_LOG(LogUTWeaponFix, Warning,
            TEXT("[NCFireAuth] SHOT source=%s weapon=%s owner=%s mode=%d event=%d auth=%d generation=%u pending0=%d pending1=%d lftBefore=%.4f"),
            ShotSource, *GetName(), UTOwner ? *UTOwner->GetName() : TEXT("null"),
            Observation.Mode, Observation.Event,
            AuthoritativeFireEventIndex.IsValidIndex(Observation.Mode) ? AuthoritativeFireEventIndex[Observation.Mode] : INDEX_NONE,
            Observation.Generation, UTOwner && UTOwner->IsPendingFire(0), UTOwner && UTOwner->IsPendingFire(1),
            LastFireTime.IsValidIndex(Observation.Mode) ? LastFireTime[Observation.Mode] : -1.f);

		// 2. RHYTHM COMPENSATION & TIMESTAMP UPDATE
		if (LastFireTime.IsValidIndex(CurrentFireMode))
		{
			float CurrentTime = GetWorld()->GetTimeSeconds();
			float Refire = GetRefireTime(CurrentFireMode);
			float OldTime = LastFireTime[CurrentFireMode];

			// If this is the first shot (OldTime <= 0) OR if the player stopped firing for a while,
			// reset the clock to NOW.
			// (Tolerance: If gap is > Refire + 0.06s, assume they stopped firing).
			if (OldTime <= 0.0f || (CurrentTime - OldTime) > (Refire + 0.06f))
			{
				LastFireTime[CurrentFireMode] = CurrentTime;
			}
			else
			{
				// We are firing continuously. Apply Rhythm Compensation.
				float TheoreticalTime = OldTime + Refire;

				// If the actual fire time is close to the theoretical time (within 200ms jitter),
				// we snap the timer to the Theoretical Time.
				// This ensures that network jitter doesn't lower the player's DPS over time.
				// CRITICAL: Cap to CurrentTime on the server so LastFireTime never ends up
				// in the future. A future LastFireTime poisons the next ValidateFireRequest
				// check with a negative delta, causing spurious rejections.
				if (CurrentTime < TheoreticalTime + 0.2f)
				{
					LastFireTime[CurrentFireMode] = (Role == ROLE_Authority)
						? FMath::Min(TheoreticalTime, CurrentTime)
						: TheoreticalTime;
				}
				else
				{
					// The delay was too large to be jitter (lag spike or pause). Reset to Now.
					LastFireTime[CurrentFireMode] = CurrentTime;
				}
			}
		}
		if (bAcceptedRequestDispatch && (AcceptedContext.bDeferredEquip || AcceptedContext.bDeferredState)
            && LastFireTime.IsValidIndex(CurrentFireMode))
		{
			// The accepted click happened before the server finished equipping. Do
			// not charge that server-only equip remainder against the client's next
			// on-time same-mode shot.
			LastFireTime[CurrentFireMode] = FMath::Min(
				LastFireTime[CurrentFireMode], DeferredContext->ServerAcceptTime);
		}

        if (bAcceptedRequestDispatch && AcceptedContext.bDeferredRate && LastFireTime.IsValidIndex(CurrentFireMode))
            LastFireTime[CurrentFireMode] = GetWorld()->GetTimeSeconds();
        TArray<float>& ActualTimes = ServerActualFireTimes.FindOrAdd(WeaponKey);
        if (!ActualTimes.IsValidIndex(CurrentFireMode)) ActualTimes.SetNumZeroed(CurrentFireMode + 1);
        ActualTimes[CurrentFireMode] = GetWorld()->GetTimeSeconds();
		// 3. SPAWN PROJECTILE
		UE_LOG(LogUTWeaponFix, Verbose, TEXT("[FireShot] Server spawning Mode %d projectile"), CurrentFireMode);
		Super::FireShot();
        if (ServerFrame.bLogged && ServerFrame.Decision)
        {
            if(NCFrameShot::Debug())
                UE_LOG(LogUTWeaponFix,Log,TEXT("[NCB6] SHOT event=%d used=%d reason=%s count=%d cadence=%.1f move=%.3f spread=%.3f"),
                    ServerFrame.Event,int(ServerFrame.Six.bUse),ServerFrame.Six.Why,int(ServerFrame.Decision->Offer.Batch.Count),
                    float(ServerFrame.Decision->Offer.Batch.Cadence)*.1f, ServerFrame.Six.StampMs, ServerFrame.Six.SpanMs);
            AUTCharacter* Resolved = ServerFrame.Result.Get();
            if (NCFrameShot::Debug())
            {
                const auto& Scene=ServerFrame.Six;
                UE_LOG(LogUTWeaponFix,Log,TEXT("[NCB7] SHOT event=%d retried=%d priorReason=%s retry=%s excluded=%d kept=%d spreadIgnored=%d minClearance=%.3f"),
                    ServerFrame.Event,int(Scene.bRetried),Scene.bRetried?Scene.Prior:Scene.Why,
                    Scene.Retry,Scene.Excluded.Num(),Scene.Shapes.Num(),Scene.SpreadIgnored,
                    Scene.MinClearance==BIG_NUMBER?-1.f:Scene.MinClearance);
                const auto& O=ServerFrame.Order;
                UE_LOG(LogUTWeaponFix,Warning,TEXT("[NCOrder] SHOT event=%d mode=%d applied=%d path=%s reason=%s target=%s blocker=%s age=%.6f ack=%.6f missing=%d checked=%d miss=%.5f mask=%d"),
                    ServerFrame.Event,O.Mode,int(ServerFrame.bView),O.Path,O.Reason,*GetNameSafe(O.Target.Get()),*GetNameSafe(O.Blocker.Get()),
                    O.Age*1000.f,O.Ack,O.Missing,O.Checked,O.Miss,O.Mask);
                if (O.Mode==4 || O.Mode==5)
                {
                    UE_LOG(LogUTWeaponFix,Warning,TEXT("[NCFour] ORDER event=%d applied=%d admission=%s still=%d stillTarget=%d missingTarget=%d missingOther=%d culled=%d movingShadow=%d movingBlocked=%d older=%d newer=%d posture=%d discontinuous=%d eyeGap=%.4f"),
                        ServerFrame.Event,int(ServerFrame.bView),ServerFrame.Decision->Reason,O.Still,O.StillTarget,
                        O.MissingTarget,O.MissingOther,O.Culled,O.MovingShadow,O.MovingBlocked,
                        O.MissingOlder,O.MissingNewer,O.BadPosture,O.Discontinuous,
                        FVector::Dist(ServerFrame.Decision->Eye,ServerFrame.Decision->ServerEye));
                    if (O.Mode==5)
                    {
                        UE_LOG(LogUTWeaponFix,Warning,TEXT("[NCFive] FINAL event=%d moving=%d slide=%d changed=%d rejected=%d back=%d offer=%s"),
                            ServerFrame.Event,O.SameMoving,O.SameSlide,O.GapChanged,O.GapRejected,ServerFrame.Decision->Earlier,ServerFrame.Decision->Reason);
                    }
                }
            }
            NCShotTelemetry::Observe(this,ServerFrame.Event,ServerFrame.Mode,ServerFrame.bClaim,Resolved != nullptr,
                Resolved && Resolved == ServerFrame.Claim.Get(),ServerFrame.bView && !ServerFrame.bClaim,
                ServerFrame.bView,ServerFrame.bBlocked ? TEXT("blocked_final") : ServerFrame.Decision->Reason);
        }
        if (FireProvenance()) UE_LOG(LogUTWeaponFix, Warning,
            TEXT("[NCFireAuth] SHOT_END source=%s weapon=%s mode=%d event=%d generation=%u lftAfter=%.4f attempts=%d spawns=%d"),
            Observation.Source, *GetName(), Observation.Mode, Observation.Event, Observation.Generation,
            LastFireTime.IsValidIndex(Observation.Mode) ? LastFireTime[Observation.Mode] : -1.f,
            Observation.Attempts, Observation.Spawns);
        // Zero attempts means no NCP spawn was observed: hitscan, override,
        // missing projectile/owner or a custom path. Do not label it a rocket.

		if (bBufferedShockDispatch)
		{
			// Listen-server local player: same commit contract as the client path.
			bBufferedClickPending[BufferedDispatchMode] = false;
			ScopedTransactionalAimWeapons.Remove(this);
			CachedTransactionalRotation = FRotator::ZeroRotator;
		}

        const uint32* RestoreGeneration = DeferredEquipFireGenerations.Find(WeaponKey);
		if (bAcceptedRequestDispatch && RestoreGeneration
            && *RestoreGeneration == AcceptedContext.Generation
            && UTOwner == AcceptedContext.Owner.Get() && UTOwner
            && UTOwner->GetWeapon() == this && !IsPendingKillPending())
		{
			bIsTransactionalFire = bPreviousTransactionalFire;
			CachedTransactionalRotation = PreviousTransactionalRotation;
			if (bPreviousScopedAim)
			{
				ScopedTransactionalAimWeapons.Add(this);
			}
			else
			{
				ScopedTransactionalAimWeapons.Remove(this);
			}
			FireZOffset = PreviousFireZOffset;
			FireZOffsetTime = PreviousFireZOffsetTime;
			ReceivedHitScanHitChar = PreviousHitScanChar;
			ReceivedHitScanIndex = PreviousHitScanIndex;
			ReceivedHeadOffset = PreviousHeadOffset;
			FireEventIndex = PreviousFireEventIndex;
		}
	}
}



void AUTWeaponFix::StopFireInternal(uint8 FireModeNum)
{
	const bool bWasHandlingRetry = bHandlingRetry;
	bHandlingRetry = true;
	StopFire(FireModeNum);
	bHandlingRetry = bWasHandlingRetry;
}


void AUTWeaponFix::StopOwnerFireInternal(uint8 FireModeNum)
{
	const bool bWasHandlingRetry = bHandlingRetry;
	bHandlingRetry = true;
	if (UTOwner != nullptr && UTOwner->GetWeapon() == this)
	{
		// Preserve AUTCharacter's ghost-recording and input cleanup while making
		// it explicit that this stop was game/state driven, not a mouse release.
		UTOwner->StopFire(FireModeNum);
	}
	else
	{
		StopFire(FireModeNum);
	}
	bHandlingRetry = bWasHandlingRetry;
}


void AUTWeaponFix::StopFire(uint8 FireModeNum)
{
    NCFireDiagnostics::FInputScope TraceInput(this, FireModeNum, false);
    NCFireDiagnostics::Record(this, TEXT("INPUT_RELEASE"), FireModeNum);
	if (FireModeNum == 0 && ShockInputTraceInputComponent != nullptr
		&& Cast<AUTPlusShockRifle>(this) != nullptr)
	{
		NCShockInputTrace::RecordWeaponStop(this, bHandlingRetry,
			GetCurrentState() ? GetCurrentState()->GetFName() : NAME_None);
	}

	if (RocketPrimaryDiagFor(this, FireModeNum))
	{
		UE_LOG(LogUTWeaponFix, Warning,
			TEXT("[RocketM1Diag] STOP_INPUT frame=%u t=%.4f role=%d net=%d local=%d mode=%d state=%s tracker=%d active0=%d pending0=%d pending1=%d lft0=%.4f retryRemain=%.4f deferredRemain=%.4f"),
			(uint32)GFrameCounter, GetWorld() ? GetWorld()->GetTimeSeconds() : -1.f,
			(int32)Role, (int32)GetNetMode(), (UTOwner && UTOwner->IsLocallyControlled()) ? 1 : 0,
			FireModeNum, GetCurrentState() ? *GetCurrentState()->GetClass()->GetName() : TEXT("null"),
			CurrentlyFiringMode, FireModeActiveState.IsValidIndex(0) ? FireModeActiveState[0] : 255,
			(UTOwner && UTOwner->IsPendingFire(0)) ? 1 : 0,
			(UTOwner && UTOwner->IsPendingFire(1)) ? 1 : 0,
			LastFireTime.IsValidIndex(0) ? LastFireTime[0] : -1.f,
			GetWorldTimerManager().GetTimerRemaining(RetryFireHandle[0]),
			GetWorldTimerManager().GetTimerRemaining(DeferredActiveStateHandle));
	}

    if (FireDbg()) UE_LOG(LogUTWeaponFix, Warning, TEXT("[FireDbg] StopFire mode=%d curFiring=%d"), FireModeNum, CurrentlyFiringMode);

    // Mouse-bounce debounce: stamp the release time so the next StartFire
    // within MouseDebounceWindow is recognised as a bounce, not a new click.
    if (!bHandlingRetry && LastReleaseTime.IsValidIndex(FireModeNum))
    {
        LastReleaseTime[FireModeNum] = GetWorld()->GetTimeSeconds();
    }

    if (UTOwner)
    {
		// A genuine release must cancel input even during a switch; otherwise a
		// press+release before equip leaves PendingFire latched and ghost-fires the
		// incoming weapon. Internal state-driven stops use bHandlingRetry and retain
		// the hold-through-switch latch.
		const bool bIsSwitchingWeapons = UTOwner->GetPendingWeapon() != nullptr;
		if (!bIsSwitchingWeapons || !bHandlingRetry)
		{
			UTOwner->SetPendingFire(FireModeNum, false);
			// GHOST FIX prototype: a genuine release ends held intent. Internal stops
			// during a held switch still take the preserving branch above.
            if (GhostFix() && FireModeNum < 2) { bFireHeldByPlayer[FireModeNum] = false; }
            UE_LOG(LogUTWeaponFix, Verbose, TEXT("[StopFire] Clearing PendingFire %d"), FireModeNum);
        }
    }
    if (FireModeNum < 2)
    {
        // Shock primary dogfood buffer. Eligibility remains RELEASE-to-ready:
        // preserve the raw release-time direction, then execute against the
        // current legal-time world. Rebinding the timer carries the snapshot as
        // delegate payload so the weapon-wide transactional cache stays empty
        // while merely queued.
        const float BufferWindow = GetClickBufferWindowSeconds();
        const bool bReplayPlayback = GetWorld() && GetWorld()->DemoNetDriver
            && GetWorld()->DemoNetDriver->IsPlaying();
        const float Remaining = GetWorldTimerManager().IsTimerActive(RetryFireHandle[FireModeNum])
            ? GetWorldTimerManager().GetTimerRemaining(RetryFireHandle[FireModeNum]) : -1.0f;
        if (!bHandlingRetry
            && IsShockPrimaryClickBuffer(this, FireModeNum)
            && BufferWindow > 0.f
            && UTOwner && UTOwner->IsLocallyControlled()
            && !UTOwner->IsFiringDisabled()
            && UTOwner->GetPendingWeapon() == nullptr
            && !bReplayPlayback
            && !bCrossModeRetryArmed[FireModeNum]
            && GetWorldTimerManager().IsTimerActive(RetryFireHandle[FireModeNum])
            && Remaining <= BufferWindow)
        {
            FRotator ReleaseAim = UTOwner->GetViewRotation();
            ReleaseAim.Normalize();
            if (!ReleaseAim.ContainsNaN())
            {
                const float ReleaseTime = GetWorld()->GetTimeSeconds();
                FTimerDelegate BufferedRetry;
                BufferedRetry.BindUObject(this, &AUTWeaponFix::OnBufferedClickRetryTimer,
                    FireModeNum, ReleaseAim, ReleaseTime);
                GetWorldTimerManager().ClearTimer(RetryFireHandle[FireModeNum]);
                GetWorldTimerManager().SetTimer(RetryFireHandle[FireModeNum], BufferedRetry,
                    (Remaining > 0.0f) ? Remaining : 0.001f, false);
                bBufferedClickPending[FireModeNum] = true;
                if (FireDbg())
                {
                    UE_LOG(LogUTWeaponFix, Warning,
                        TEXT("[FireDbg] StopFire BUFFERED ShockPrimary mode=%d remainMs=%.2f releaseAim=%s"),
                        FireModeNum, Remaining * 1000.0f, *ReleaseAim.ToString());
                }
            }
            else
            {
                GetWorldTimerManager().ClearTimer(RetryFireHandle[FireModeNum]);
                bBufferedClickPending[FireModeNum] = false;
            }
        }
        else
        {
            GetWorldTimerManager().ClearTimer(RetryFireHandle[FireModeNum]);
            bBufferedClickPending[FireModeNum] = false;
        }
    }

	// We must clean these flags BEFORE any early returns.
	// Otherwise, the weapon gets stuck thinking it is "Active" in Mode 1.
	if (FireModeActiveState.IsValidIndex(FireModeNum))
	{
		FireModeActiveState[FireModeNum] = 0;
	}

	if (CurrentlyFiringMode == FireModeNum)
	{
		CurrentlyFiringMode = 255;
	}

    if (FiringState.IsValidIndex(FireModeNum))
    {
        if (FiringState[FireModeNum] &&
            FiringState[FireModeNum]->IsA(UUTWeaponStateZooming::StaticClass()))
        {
            //UE_LOG(LogUTWeaponFix, Verbose, TEXT("[StopFire] Mode %d is Zoom – bypassing transactional stop"), FireModeNum);
            Super::StopFire(FireModeNum);
            return;
        }
    }
    
    bool bIsChargedMode = false;

    // Check if the mode we are stopping is configured as a Charged State
    if (FiringState.IsValidIndex(FireModeNum) &&
        FiringState[FireModeNum]->IsA(UUTWeaponStateFiringChargedRocket_Transactional::StaticClass()))
    {
        bIsChargedMode = true;
    }

    // Check if the weapon is ACTUALLY in a Charged State right now
    if (CurrentState && (CurrentState->IsA(UUTWeaponStateFiringChargedRocket_Transactional::StaticClass()) ||
        CurrentState->GetName().Contains(TEXT("Charged"))))
    {
        bIsChargedMode = true;
    }
    if (bIsChargedMode)
    {
        if (FireModeNum == 1)
        {
            UE_LOG(LogUTWeaponFix, Verbose, TEXT("[StopFire] Bypassing Transactional Stop for Charged State (Mode 1)"));
        }
        // CLIENT: execute locally and retain both 328 Stop transports.
        if (Role < ROLE_Authority && UTOwner && UTOwner->IsLocallyControlled())
        {
            // Keep the stock Stop RPC and its retries in 328. Charged Start still
            // uses the stock unreliable/retry family; removing only stock Stop
            // would let a delayed Start retry begin charging after release. The
            // charged state's release latch makes this stock Stop and the fixed
            // Stop below converge on one local/server release commit.
            Super::StopFire(FireModeNum);
            // 2. Increment index (charged weapons skip FireShot)
            int32 EventIndex = 0;
            if (ClientFireEventIndex.IsValidIndex(FireModeNum))
            {
                ClientFireEventIndex[FireModeNum]++;
                EventIndex = ClientFireEventIndex[FireModeNum];
            }

            // 3. Send the transactional stop and queue identical retries.
            NCFireDiagnostics::Record(this, TEXT("STOP_SEND"), FireModeNum, EventIndex, 0,
                TEXT("charged=1"), TEXT("fixed_stop"));
            ServerStopFireFixed(FireModeNum, EventIndex);
            QueueResendStopFireFixed(FireModeNum, EventIndex);
        }
        else
        {
            // SERVER/Listen host: Just execute locally
            EndFiringSequence(FireModeNum);
        }

        return;
    }
   //if (FireModeNum < 2)
    //{
    //    GetWorldTimerManager().ClearTimer(RetryFireHandle[FireModeNum]);
    //}

    // Guard: only call EndFiringSequence if we're actually in the firing state
    // for this mode. Stock EndFiringSequence dispatches to CurrentState->EndFiringSequence(),
    // so calling it when in the wrong state (e.g. a new StartFire arrived, or PutDown
    // already started) would land on the wrong state object.
    if (FiringState.IsValidIndex(FireModeNum) && GetCurrentState() == FiringState[FireModeNum])
    {
        UE_LOG(LogUTWeaponFix, Verbose, TEXT("[StopFire] Mode %d: In FiringState — EndFiringSequence + kill RefireCheckTimer + defer GotoActiveState"), FireModeNum);

        // Clean up firing effects and PendingFire immediately (not deferred).
        EndFiringSequence(FireModeNum);

        // Kill the RefireCheckTimer — EndState won't run yet (deferred), so the
        // timer is still alive and would cause double-fire overlap.
        UUTWeaponStateFiring* FiringStateObj = Cast<UUTWeaponStateFiring>(FiringState[FireModeNum]);
        if (FiringStateObj)
        {
            GetWorldTimerManager().ClearTimer(FiringStateObj->RefireCheckHandle);
        }

        // Only defer the STATE TRANSITION (GotoActiveState). This keeps the weapon
        // in FiringState during cooldown so PutDown() routes to the cooldown-aware
        // override in UUTWeaponStateFiring_Transactional.
        const float TimeRemaining = NCClientFireTiming::Remaining(this, FireModeNum);

        // An identical Instagib mode can now remain independently held. The existing
        // <=10ms immediate Active transition would fire that mode slightly early,
        // even when both release inputs are queued in this frame. Wait out the
        // positive remainder for this handoff; preserve ordinary Shock timing.
        const AUTPlusShockRifle* Shock = Cast<AUTPlusShockRifle>(this);
        const bool bHeldInstagibHandoff = CVarInstagibSharedHold.GetValueOnGameThread() > 0
            && FireModeNum < 2 && UTOwner && UTOwner->IsLocallyControlled()
            && UTOwner->IsPlayerControlled() && UTOwner->GetWeapon() == this
            && UTOwner->GetPendingWeapon() == nullptr
            && !(GetWorld()->DemoNetDriver && GetWorld()->DemoNetDriver->IsPlaying())
            && UTOwner->IsPendingFire(FireModeNum ^ 1)
            && Shock && Shock->HasSharedInstagibFireModes();

        if (TimeRemaining > 0.01f || (bHeldInstagibHandoff && TimeRemaining > 0.f))
        {
            UE_LOG(LogUTWeaponFix, Verbose, TEXT("[StopFire] Mode %d: Deferring GotoActiveState by %.3fs"), FireModeNum, TimeRemaining);
            ScheduleDeferredActiveState(FireModeNum, TimeRemaining);
        }
        else
        {
            UE_LOG(LogUTWeaponFix, Verbose, TEXT("[StopFire] Mode %d: Cooldown elapsed — immediate GotoActiveState"), FireModeNum);
            ClearDeferredActiveState();
            GotoActiveState();
        }
    }
    else
    {
        UE_LOG(LogUTWeaponFix, Verbose, TEXT("[StopFire] Mode %d: NOT in FiringState (State=%s) — clearing PendingFire only"),
            FireModeNum, GetCurrentState() ? *GetCurrentState()->GetName() : TEXT("null"));
        if (UTOwner)
        {
            UTOwner->SetPendingFire(FireModeNum, false);
        }
    }

    if (Role < ROLE_Authority && UTOwner && UTOwner->IsLocallyControlled())
    {
        int32 EventIndex = ClientFireEventIndex.IsValidIndex(FireModeNum) ?
            ClientFireEventIndex[FireModeNum] : 0;
		if (RocketPrimaryDiagFor(this, FireModeNum))
		{
			UE_LOG(LogUTWeaponFix, Warning,
				TEXT("[RocketM1Diag] CLIENT_STOP_SEND frame=%u t=%.4f mode=%d event=%d state=%s pending0=%d deferredRemain=%.4f"),
				(uint32)GFrameCounter, GetWorld() ? GetWorld()->GetTimeSeconds() : -1.f,
				FireModeNum, EventIndex,
				GetCurrentState() ? *GetCurrentState()->GetClass()->GetName() : TEXT("null"),
				UTOwner->IsPendingFire(0) ? 1 : 0,
				GetWorldTimerManager().GetTimerRemaining(DeferredActiveStateHandle));
		}
        NCFireDiagnostics::Record(this, TEXT("STOP_SEND"), FireModeNum, EventIndex, 0,
            TEXT("charged=0"), TEXT("fixed_stop"));
        ServerStopFireFixed(FireModeNum, EventIndex);
        QueueResendStopFireFixed(FireModeNum, EventIndex);
    }
    
}


bool AUTWeaponFix::CanReserveServerRateFire(uint8 FireModeNum, float Delay)
{
    if (!FMath::IsFinite(Delay) || Delay <= 0.f || Delay > 0.100f + SMALL_NUMBER
        || !RequiresTransactionalRequest() || !UTOwner || UTOwner->IsDead()
        || UTOwner->IsPendingKillPending() || IsPendingKillPending()
        || UTOwner->GetWeapon() != this || UTOwner->GetPendingWeapon()
        || !FiringState.IsValidIndex(FireModeNum)
        || !Cast<UUTWeaponStateFiring_Transactional>(FiringState[FireModeNum])
        || (CurrentState != ActiveState && !Cast<UUTWeaponStateFiring_Transactional>(CurrentState)
            && !Cast<UUTWeaponStateZooming>(CurrentState))
        || !HasAmmo(FireModeNum) || UTOwner->IsFiringDisabled() || !AllowServerFireMode(FireModeNum)) return false;
    AUTGameState* GS = GetWorld()->GetGameState<AUTGameState>();
    if (GS && GS->PreventWeaponFire()) return false;
    float ObservedRTT = 0.f;
    GetServerObservedRTTMs(Cast<AUTPlayerController>(UTOwner->Controller), ObservedRTT);
    const bool bProjectile = ProjClass.IsValidIndex(FireModeNum) && ProjClass[FireModeNum] != nullptr;
    const float BaseRewind = bProjectile ? ObservedRTT * 0.0005f : GetHitValidationPredictionTime();
    const float Cap = FMath::Max(0.f, bProjectile ? ProjectilePredictionCapMs : MaxRewindMs) * 0.0005f;
    // Reject before sequence consumption if the planned wait cannot fit the
    // existing history/catchup budget. The original resend remains eligible.
    return FMath::IsFinite(BaseRewind) && FMath::IsFinite(Cap) && BaseRewind + Delay + 0.034f < Cap;
}

bool AUTWeaponFix::ValidateFireRequest(uint8 FireModeNum, int32 InEventIndex, float ClientTime, float* OutRateDelay, float MinimumRateDelay)
{
    if (OutRateDelay) *OutRateDelay = 0.f;
    // Critical Fix #5: Multi-layer validation
    // Get player name for logging (do this once at the top)
	FString PlayerName = TEXT("Unknown");
	if (UTOwner && UTOwner->Controller)
	{
		AUTPlayerController* PC = Cast<AUTPlayerController>(UTOwner->Controller);
		if (PC && PC->PlayerState)
		{
			PlayerName = PC->PlayerState->PlayerName;
		}
	}
    // Validate fire mode
    if (!FireModeActiveState.IsValidIndex(FireModeNum))
    {
        NCFireDiagnostics::Record(this, TEXT("REJECT"), FireModeNum, InEventIndex, 0, TEXT("reason=bad_mode"));
		if (RocketPrimaryDiagFor(this, FireModeNum))
		{
			UE_LOG(LogUTWeaponFix, Warning,
				TEXT("[RocketM1Diag] SERVER_VALIDATE_REJECT reason=BAD_MODE frame=%u t=%.4f mode=%d event=%d"),
				(uint32)GFrameCounter, GetWorld() ? GetWorld()->GetTimeSeconds() : -1.f,
				FireModeNum, InEventIndex);
		}
        return false;
    }

    // Validate event sequence
    if (!IsFireEventSequenceValid(FireModeNum, InEventIndex))
    {
        NCFireDiagnostics::Record(this, TEXT("REJECT"), FireModeNum, InEventIndex, 0, TEXT("reason=sequence"));
        int32 LastProcessed = AuthoritativeFireEventIndex.IsValidIndex(FireModeNum) ? AuthoritativeFireEventIndex[FireModeNum] : -1;
		if (RocketPrimaryDiagFor(this, FireModeNum))
		{
			UE_LOG(LogUTWeaponFix, Warning,
				TEXT("[RocketM1Diag] SERVER_VALIDATE_REJECT reason=STALE_OR_JUMP frame=%u t=%.4f mode=%d event=%d authEvent=%d clientT=%.4f"),
				(uint32)GFrameCounter, GetWorld() ? GetWorld()->GetTimeSeconds() : -1.f,
				FireModeNum, InEventIndex, LastProcessed, ClientTime);
		}
        UE_LOG(LogUTWeaponFix, Warning, TEXT("Shot rejected for %s: [Server] STALE EVENT. Mode %d EventIndex %d vs LastProcessed %d"),
            *PlayerName, FireModeNum, InEventIndex, LastProcessed);
        return false;
    }

    // Validate timing with network tolerance
    float ServerTime = GetWorld()->GetTimeSeconds();
    float TimeDiff = FMath::Abs(ServerTime - ClientTime);

    // Stale client clock estimate. ClientTime is the client's
    // GetServerWorldTimeSeconds, which the engine re-syncs only every 5s
    // (GameStateBase ServerWorldTimeSecondsUpdateFrequency) — a pause freezes
    // the server clock while unpaused clients keep counting, so for seconds
    // after any unpause every honest fire RPC arrives with a huge offset (the
    // 13.3s bursts of 2026-08-06). The timestamp is VALIDATION-ONLY today
    // (rewind uses ping, never this value), so a stale clock must not
    // fire-dead the player: accept the shot, log throttled. Unpause paths also
    // force an immediate resync (NCPlusHostPause::ResyncServerWorldTime), so
    // this staying loud means a genuine client hitch or a new unpause path.
    if (TimeDiff > 1.0f)
    {
		if (RocketPrimaryDiagFor(this, FireModeNum))
		{
			UE_LOG(LogUTWeaponFix, Warning,
				TEXT("[RocketM1Diag] SERVER_VALIDATE_DESYNC_ACCEPT frame=%u serverT=%.4f clientT=%.4f diff=%.4f mode=%d event=%d"),
				(uint32)GFrameCounter, ServerTime, ClientTime, TimeDiff, FireModeNum, InEventIndex);
		}
        static double LastDesyncWarnTime = 0.0;
        const double NowRT = FPlatformTime::Seconds();
        if (NowRT - LastDesyncWarnTime >= 5.0)
        {
            LastDesyncWarnTime = NowRT;
            UE_LOG(LogUTWeaponFix, Warning,
                TEXT("[TimeDesync] %s fire timestamp off by %.2fs — accepting (validation-only value; likely post-pause clock staleness, throttled 5s)"),
                *PlayerName, TimeDiff);
        }
    }

    /* Check refire rate
    if (LastFireTime.IsValidIndex(FireModeNum) && LastFireTime[FireModeNum] > 0.0f)
    {
        float TimeSinceLastFire = ServerTime - LastFireTime[FireModeNum];
        float MinInterval = GetRefireTime(FireModeNum) - 0.06f; // 50ms network tolerance

        if (TimeSinceLastFire < MinInterval)
        {
            UE_LOG(LogUTWeaponFix, Warning, TEXT("[Server] REJECTED Rapid Fire. Delta: %.3f < Min: %.3f"), TimeSinceLastFire, MinInterval);
            
            return false;
        }
    }
    */
    // SAME-MODE refire check only. Stock UT4 has independent per-mode cooldowns.
    // Cross-mode blocking prevents legitimate alternating fire (shock primary→secondary).
    // The weapon state machine already prevents simultaneous firing.
    if (LastFireTime.IsValidIndex(FireModeNum) && LastFireTime[FireModeNum] > 0.0f)
    {
        float TimeSinceLastFire = ServerTime - LastFireTime[FireModeNum];

        // Scaled jitter tolerance (15% of refire, floored 15ms, capped 40ms).
        // The old fixed 0.15s allowed fast-fire weapons (minigun 0.10s, link
        // beam 0.12s, shock 0.15s) to be fired well above ROF — the tolerance
        // was often larger than the refire window itself, disabling validation.
        // Matches the authority branch of IsFireModeOnCooldown so client and
        // server agree on what counts as rapid fire.
        const float RefireTime = GetRefireTime(FireModeNum);
        const float JitterTolerance = FMath::Clamp(RefireTime * 0.15f, 0.015f, 0.04f);
        float MinInterval = RefireTime - JitterTolerance;

        // Use < with SMALL_NUMBER epsilon to avoid floating-point edge case where
        // rhythm compensation snaps Delta to exactly MinInterval (e.g., 0.550 < 0.550).
        if (TimeSinceLastFire < MinInterval - SMALL_NUMBER)
        {
            const TArray<float>* ActualTimes = ServerActualFireTimes.Find(TWeakObjectPtr<AUTWeaponFix>(this));
            const float ActualLast = ActualTimes && ActualTimes->IsValidIndex(FireModeNum)
                ? (*ActualTimes)[FireModeNum] : LastFireTime[FireModeNum];
            const float Delay = ServerRateReservationDelay(ServerTime, LastFireTime[FireModeNum],
                ActualLast, RefireTime, CVarServerRateQueueMs.GetValueOnGameThread());
            const bool bCanReserve = OutRateDelay && CanReserveServerRateFire(FireModeNum, Delay);
            if (bCanReserve)
            {
                *OutRateDelay = Delay;
            }
            else
            {
            if (NCFireDiagnostics::Enabled()) NCFireDiagnostics::Record(this, TEXT("REJECT"), FireModeNum, InEventIndex, 0,
                FString::Printf(TEXT("reason=rate delta=%.6f min=%.6f tolerance=%.6f"), TimeSinceLastFire, MinInterval, JitterTolerance));
			if (RocketPrimaryDiagFor(this, FireModeNum))
			{
				UE_LOG(LogUTWeaponFix, Warning,
					TEXT("[RocketM1Diag] SERVER_VALIDATE_REJECT reason=EARLY frame=%u t=%.4f mode=%d event=%d authEvent=%d lft=%.4f delta=%.4f min=%.4f refire=%.4f tolerance=%.4f"),
					(uint32)GFrameCounter, ServerTime, FireModeNum, InEventIndex,
					AuthoritativeFireEventIndex.IsValidIndex(FireModeNum) ? AuthoritativeFireEventIndex[FireModeNum] : -1,
					LastFireTime[FireModeNum], TimeSinceLastFire, MinInterval, RefireTime, JitterTolerance);
			}
            UE_LOG(LogUTWeaponFix, Warning, TEXT("Shot rejected for %s: [Server] REJECTED Rapid Fire. Mode %d. Delta: %.3f < Min: %.3f"),
                *PlayerName, FireModeNum, TimeSinceLastFire, MinInterval);
            return false;
            }
        }
    }

    if (MinimumRateDelay > 0.f)
    {
        const float Delay = FMath::Max(MinimumRateDelay, OutRateDelay ? *OutRateDelay : 0.f);
        if (!OutRateDelay || !CanReserveServerRateFire(FireModeNum, Delay))
        {
            NCFireDiagnostics::Record(this, TEXT("REJECT"), FireModeNum, InEventIndex, 0,
                TEXT("reason=rate_following_policy_or_history_budget"));
            return false;
        }
        *OutRateDelay = Delay;
    }
    // CRITICAL: Update AuthoritativeFireEventIndex HERE, atomically with the check.
    // UE4 processes all queued RPCs in a batch within one server frame. If the
    // original fire + a resend both arrive on the same frame, they both pass
    // IsFireEventSequenceValid BEFORE either updates the index in
    // ServerStartFireFixed_Implementation. This causes the server to fire twice
    // for the same event — the anti-dup guard blocks the second spawn, leaving
    // the client's second fake with no auth to pair against.
    if (AuthoritativeFireEventIndex.IsValidIndex(FireModeNum))
    {
        AuthoritativeFireEventIndex[FireModeNum] = InEventIndex;
    }
	if (RocketPrimaryDiagFor(this, FireModeNum))
	{
		UE_LOG(LogUTWeaponFix, Warning,
			TEXT("[RocketM1Diag] SERVER_VALIDATE_ACCEPT frame=%u t=%.4f mode=%d event=%d clientT=%.4f state=%s pending0=%d lft0=%.4f"),
			(uint32)GFrameCounter, ServerTime, FireModeNum, InEventIndex, ClientTime,
			GetCurrentState() ? *GetCurrentState()->GetClass()->GetName() : TEXT("null"),
			(UTOwner && UTOwner->IsPendingFire(0)) ? 1 : 0,
			LastFireTime.IsValidIndex(0) ? LastFireTime[0] : -1.f);
	}

    return true;
}




bool AUTWeaponFix::IsFireModeOnCooldown(uint8 FireModeNum, float CurrentTime)
{
    // CHECK 1: Weapon switch penalty (EarliestFireTime)
    if (EarliestFireTime > CurrentTime)
    {
        return true;
    }

    if (NCClientFireTiming::IsLocal(this))
    {
        return NCClientFireTiming::Remaining(this, FireModeNum) > SMALL_NUMBER;
    }

    // Client: essentially strict — prevents tap-fire from beating hold-fire.
    //   The OnRetryTimer in StartFire queues an early click to the next valid
    //   fire window instead of rejecting it outright, so responsiveness is
    //   preserved — the click just fires exactly at ROF, not before.
    // Server: scaled tolerance for network jitter absorption, floored so fast
    //   weapons still have some slack and capped so slow weapons don't get
    //   disproportionate leniency. Replaces the old fixed 0.15s that made
    //   minigun/link-beam server-side validation effectively unreachable.
    const float RequiredInterval = GetRefireTime(FireModeNum);
    const float Tolerance = (Role == ROLE_Authority)
        ? FMath::Clamp(RequiredInterval * 0.15f, 0.015f, 0.04f)
        : SMALL_NUMBER;

    // SAME-MODE COOLDOWN CHECK ONLY.
    // Stock UT4 has independent per-mode cooldowns — the state machine prevents
    // simultaneous firing, but nothing stops secondary immediately after primary.
    // A cross-mode check here blocks legitimate alternating fire (e.g., shock
    // primary then secondary) because the release kills the retry timer before
    // the other mode's cooldown expires.
    if (LastFireTime.IsValidIndex(FireModeNum) && LastFireTime[FireModeNum] > 0.0f)
    {
        float TimeSinceLastFire = CurrentTime - LastFireTime[FireModeNum];

        if (TimeSinceLastFire < (RequiredInterval - Tolerance))
        {
            return true;
        }
    }

    return false;
}





int32 AUTWeaponFix::GetNextClientFireEventIndex(uint8 FireModeNum)
{
    if (!ClientFireEventIndex.IsValidIndex(FireModeNum))
    {
        return 1;
    }

    // Critical Fix #6: Use int32 to prevent overflow issues
    return ClientFireEventIndex[FireModeNum] + 1;
}

bool AUTWeaponFix::IsFireEventSequenceValid(uint8 FireModeNum, int32 InEventIndex)
{
    if (!AuthoritativeFireEventIndex.IsValidIndex(FireModeNum))
    {
        return true; // First event is always valid
    }

    // Event must be newer than last processed, but not too far ahead
    int32 LastProcessed = AuthoritativeFireEventIndex[FireModeNum];
    return (InEventIndex > LastProcessed) && (int64(InEventIndex) <= int64(LastProcessed) + 10);
}



void AUTWeaponFix::ServerStartFireFixed_Implementation(uint8 FireModeNum, int32 InFireEventIndex, float ClientTimestamp,
    FRotator ClientViewRot, AUTCharacter* ClientHitChar, uint8 ZOffset, FVector ClientHeadOffset,
    float ClientMoveTime, FVector_NetQuantize10 ClientFireLoc)
{
    if (!Is329FireProtocolReady() || (FireModeNum == 1 && Cast<AUTPlusWeap_RocketLauncher>(this)))
    {
        NCFireDiagnostics::Record(this, TEXT("REJECT"), FireModeNum, InFireEventIndex, 0,
            TEXT("reason=329_protocol_or_loaded_rocket_transport"));
        return;
    }
    NCFrameShot::FPacket Offer;
    bool bOrdinaryWithoutFrame = false;
    NCFrameShot::FPeer* Peer = NCFrameShot::PeerFor(this,UTOwner);
    if(ClientMoveTime==NCB6::Transport)
    {
        if(Peer && Peer->bSix && NCB6::Enabled() && NCFrameShot::Enabled() && NCFireAnchor::Mode()==1 &&
           !ClientHitChar && UTOwner && UTOwner->GetWeapon()==this && IsDrawnViewRifle(this,FireModeNum) &&
           !FixedRetryWeapons.Contains(this))
            NCB6::Receive(*Peer,FireModeNum,InFireEventIndex,ClientTimestamp,ZOffset,ClientHeadOffset,ClientFireLoc);
        return;
    }
    if (ClientMoveTime < 0.f && ClientMoveTime != -1.f)
    {
        // Sidecar never fires, queues, increments an event, or consumes a move.
        if (Peer && NCFrameShot::Enabled() && NCFireAnchor::Mode() == 1 &&
            IsDrawnViewRifle(this, FireModeNum) && UTOwner && UTOwner->GetWeapon() == this &&
            GetWorld() && !FixedRetryWeapons.Contains(this))
        {
            NCFrameShot::FPacket& Pending = Peer->Pending;
            Pending = NCFrameShot::FPacket();
            Pending.Event = InFireEventIndex;
            Pending.Mode = FireModeNum;
            Pending.Stamp = -ClientMoveTime;
            Pending.ClientTime = ClientTimestamp;
            Pending.At = GetWorld()->GetTimeSeconds();
            Pending.Aim = ClientViewRot;
            Pending.Origin = ClientFireLoc;
            Pending.bClaim = ClientHitChar != nullptr;
            Pending.Claim = ClientHitChar;
            Pending.Head = ClientHeadOffset;
            NCB6::Pair(*Peer,Pending);
        }
        return;
    }
    if (Peer)
    {
        Peer->Incoming=NCB6::FBatch();
        const auto Pending = Peer->Pending;
        bOrdinaryWithoutFrame = Pending.Event == INDEX_NONE;
        Peer->Pending = NCFrameShot::FPacket();
        const float Age = GetWorld() ? GetWorld()->GetTimeSeconds()-Pending.At : -1.f;
        if (Pending.Event == InFireEventIndex && Pending.Mode == FireModeNum &&
            Pending.Stamp == ClientMoveTime && Pending.ClientTime == ClientTimestamp &&
            Age >= 0.f && Age <= .020f && !FixedRetryWeapons.Contains(this) &&
            NCFrameShot::Enabled() && NCFireAnchor::Mode() == 1)
            Offer = Pending;
        if(NCFrameShot::Debug() && (NCFrameShot::OrderPolicy.GetValueOnGameThread()==4 || NCFrameShot::OrderPolicy.GetValueOnGameThread()==5))
        {
            const TCHAR* Outcome = Offer.Event!=INDEX_NONE ? TEXT("paired") :
                Pending.Event==INDEX_NONE ? TEXT("absent") :
                Pending.Event!=InFireEventIndex ? TEXT("event") :
                Pending.Mode!=FireModeNum ? TEXT("mode") :
                Pending.Stamp!=ClientMoveTime ? TEXT("stamp") :
                Pending.ClientTime!=ClientTimestamp ? TEXT("time") :
                (Age<0.f || Age>.020f) ? TEXT("age") :
                FixedRetryWeapons.Contains(this) ? TEXT("retry") : TEXT("off");
            UE_LOG(LogUTWeaponFix,Warning,TEXT("[NCFour] OFFER event=%d pending=%d pair=%s ageMs=%.5f stamp=%.6f"),
                int(InFireEventIndex),Pending.Event,Outcome,Age*1000.f,ClientMoveTime);
        }
    }
    if (NCFireDiagnostics::Enabled()) NCFireDiagnostics::Record(this, TEXT("RECEIVE"), FireModeNum, InFireEventIndex, 0,
        NCFireDiagnostics::WireTimestamp(ClientTimestamp) + FString::Printf(TEXT(" retry=%d"), FixedRetryWeapons.Contains(this)));
    // 1. VALIDATION (Your existing transactional checks)
    UWorld* World = GetWorld();
    if (!World) return;
	if (RocketPrimaryDiagFor(this, FireModeNum))
	{
		UE_LOG(LogUTWeaponFix, Warning,
			TEXT("[RocketM1Diag] SERVER_RX frame=%u t=%.4f wep=%p player=%s resend=%d mode=%d event=%d clientT=%.4f authEvent=%d state=%s currentMode=%d tracker=%d active0=%d pending0=%d lft0=%.4f"),
			(uint32)GFrameCounter, World->GetTimeSeconds(), this, RocketPrimaryDiagPlayer(this),
			bNetDelayedShot ? 1 : 0, FireModeNum, InFireEventIndex, ClientTimestamp,
			AuthoritativeFireEventIndex.IsValidIndex(FireModeNum) ? AuthoritativeFireEventIndex[FireModeNum] : -1,
			GetCurrentState() ? *GetCurrentState()->GetClass()->GetName() : TEXT("null"),
			CurrentFireMode, CurrentlyFiringMode,
			FireModeActiveState.IsValidIndex(0) ? FireModeActiveState[0] : 255,
			(UTOwner && UTOwner->IsPendingFire(0)) ? 1 : 0,
			LastFireTime.IsValidIndex(0) ? LastFireTime[0] : -1.f);
	}

    // Server-authoritative fire policy (e.g. single-rocket-only loadouts). Reject a
    // vetoed mode HERE — before the trade-kill spawn, the SetPendingFire latch below, and
    // any state entry — so a modified client cannot latch PendingFire and let stock
    // UUTWeaponStateActive::BeginState auto-enter the firing state. The resend RPC funnels
    // back through this function, so this covers that path too.
    if (!AllowServerFireMode(FireModeNum))
    {
        NCFireDiagnostics::Record(this, TEXT("REJECT"), FireModeNum, InFireEventIndex, 0, TEXT("reason=mode_policy"));
		if (RocketPrimaryDiagFor(this, FireModeNum))
		{
			UE_LOG(LogUTWeaponFix, Warning,
				TEXT("[RocketM1Diag] SERVER_REJECT reason=MODE_POLICY frame=%u t=%.4f mode=%d event=%d"),
				(uint32)GFrameCounter, World->GetTimeSeconds(), FireModeNum, InFireEventIndex);
		}
        return;
    }

    // --- TRADE-KILL GRACE PERIOD (projectiles only) ---
    // If UTOwner is null (weapon removed on death) but within the grace window,
    // spawn the projectile directly using the cached position from Removed().
    // Only applies to projectile weapons (rockets, shock balls, etc.) — not hitscan.
    // Specifically important for loaded rockets that were released just before death.
    if (!UTOwner && OwnerLostTime > 0.f)
    {
        float TimeSinceDeath = World->GetTimeSeconds() - OwnerLostTime;
        if (TimeSinceDeath <= TradeKillGracePeriod && ProjClass.IsValidIndex(FireModeNum) && ProjClass[FireModeNum])
        {
            FVector SpawnLoc = CachedFireStartLoc;
            FRotator SpawnRot = ClientViewRot.IsZero() ? CachedFireRotation : ClientViewRot;
            FActorSpawnParameters Params;
            Params.Instigator = Instigator;
            Params.Owner = this;
            Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
            AUTProjectile* Proj = World->SpawnActor<AUTProjectile>(ProjClass[FireModeNum], SpawnLoc, SpawnRot, Params);
            NCFireDiagnostics::Record(this, TEXT("DIRECT_SPAWN"), FireModeNum, InFireEventIndex, 0,
                Proj ? TEXT("source=trade_grace result=ok") : TEXT("source=trade_grace result=null"));
            if (FireProvenance()) UE_LOG(LogUTWeaponFix, Warning,
                TEXT("[NCFireAuth] DIRECT_SPAWN source=TradeGraceDirect weapon=%s mode=%d receivedEvent=%d result=%s projectile=%s"),
                *GetName(), FireModeNum, InFireEventIndex, Proj ? TEXT("ok") : TEXT("null"),
                Proj ? *Proj->GetName() : TEXT("null"));
            if (Proj)
            {
                UE_LOG(LogUTWeaponFix, Log, TEXT("[TradeKill] Spawned projectile %.0fms after death (Mode %d)"),
                    TimeSinceDeath * 1000.f, FireModeNum);
            }
            OwnerLostTime = 0.f; // only one grace shot
            return;
        }
        NCFireDiagnostics::Record(this, TEXT("REJECT"), FireModeNum, InFireEventIndex, 0, TEXT("reason=owner_lost_grace"));
        UE_LOG(LogUTWeaponFix, Log, TEXT("[TradeKill] REJECTED: %.0fms after death exceeds %.0fms grace (Mode %d, HasProj=%d)"),
            TimeSinceDeath * 1000.f, TradeKillGracePeriod * 1000.f, FireModeNum,
            (ProjClass.IsValidIndex(FireModeNum) && ProjClass[FireModeNum]) ? 1 : 0);
        return;
    }

	// Reliable fire RPCs and ServerSwitchWeapon travel on different actors, so
	// their cross-actor arrival order is not guaranteed. Once this weapon no
	// longer owns (or is already leaving) the server equip lifetime, an old Start
	// must not latch pawn-global PendingFire or re-enter an outgoing charged state.
	AUTWeapon* ServerPendingWeapon = UTOwner ? UTOwner->GetPendingWeapon() : nullptr;
	const bool bOwnsServerEquipLifetime = UTOwner != nullptr
		&& UTOwner->GetWeapon() == this
		&& (ServerPendingWeapon == nullptr || ServerPendingWeapon == this)
		&& CurrentState != nullptr
		&& CurrentState != UnequippingState
		&& CurrentState != InactiveState;
	if (!bOwnsServerEquipLifetime)
	{
        NCFireDiagnostics::Record(this, TEXT("REJECT"), FireModeNum, InFireEventIndex, 0, TEXT("reason=stale_lifetime"));
		UE_LOG(LogUTWeaponFix, Verbose,
			TEXT("[ServerStartFireFixed] Ignoring stale equip-lifetime Start mode=%d event=%d state=%s current=%d pending=%d"),
			FireModeNum, InFireEventIndex,
			GetCurrentState() ? *GetCurrentState()->GetName() : TEXT("null"),
			(UTOwner && UTOwner->GetWeapon() == this) ? 1 : 0,
			ServerPendingWeapon ? 1 : 0);
		return;
	}

    // A previously ACKed reservation owns the one-slot queue until it commits.
    // Reject before validation advances the shared authoritative watermark.
    const TWeakObjectPtr<AUTWeaponFix> ReservationKey(this);
    const FDeferredEquipFireContext* Reserved = DeferredEquipFireContexts.Find(ReservationKey);
    const uint32* ReservationGeneration = DeferredEquipFireGenerations.Find(ReservationKey);
    if (Reserved && (!ReservationGeneration || *ReservationGeneration != Reserved->Generation
        || Reserved->Owner.Get() != UTOwner
        || (!Reserved->bShotDispatched && (Reserved->bDeferredEquip || Reserved->bDeferredState)
            && CurrentState != Reserved->WaitingState.Get())))
    {
        ClearDeferredEquipFireContext(true, TEXT("state_lost"));
        Reserved = nullptr;
    }
    const bool bQueueBehindRate = Reserved && Reserved->bDeferredRate && !Reserved->bShotDispatched
        && Reserved->FireMode != FireModeNum && !FollowingRateFireContexts.Contains(ReservationKey)
        && FiringState.IsValidIndex(FireModeNum)
        && Cast<UUTWeaponStateFiring_Transactional>(FiringState[FireModeNum]) != nullptr;
    const float PreviousRateDue = bQueueBehindRate ? Reserved->RateDueTime : 0.f;
    if (Reserved && !Reserved->bShotDispatched && !bQueueBehindRate
        && (Reserved->bDeferredEquip || Reserved->bDeferredState || Reserved->bDeferredRate))
    {
        if (NCFireDiagnostics::Enabled()) NCFireDiagnostics::Record(this, TEXT("REJECT"), FireModeNum, InFireEventIndex, 0,
            FString::Printf(TEXT("reason=reservation_busy retained=%d"), Reserved->FireEventIndex));
        if (FireProvenance()) UE_LOG(LogUTWeaponFix, Warning,
            TEXT("[NCFireAuth] RESERVATION_BUSY weapon=%s mode=%d event=%d retainedEvent=%d generation=%u"),
            *GetName(), FireModeNum, InFireEventIndex, Reserved->FireEventIndex, Reserved->Generation);
        // A rate reservation is not a spawned projectile. Do not send the
        // accepted watermark until commit; duplicates keep their fake visuals.
        if (!Reserved->bDeferredRate)
            ClientConfirmFireEvent(FireModeNum, AuthoritativeFireEventIndex.IsValidIndex(FireModeNum)
                ? AuthoritativeFireEventIndex[FireModeNum] : 0);
        return;
    }

    float RateDelay = 0.f;
    const bool bFinitePayload = FMath::IsFinite(ClientTimestamp) && !ClientViewRot.ContainsNaN()
        && !ClientHeadOffset.ContainsNaN();
    if (!ValidateFireRequest(FireModeNum, InFireEventIndex, ClientTimestamp, bFinitePayload ? &RateDelay : nullptr,
        bQueueBehindRate ? FMath::Max(0.001f, PreviousRateDue - World->GetTimeSeconds()) : 0.f))
    {
        if (FireProvenance()) UE_LOG(LogUTWeaponFix, Warning,
            TEXT("[NCFireAuth] REJECT reason=validation weapon=%s mode=%d event=%d auth=%d lft=%.4f"),
            *GetName(), FireModeNum, InFireEventIndex,
            AuthoritativeFireEventIndex.IsValidIndex(FireModeNum) ? AuthoritativeFireEventIndex[FireModeNum] : 0,
            LastFireTime.IsValidIndex(FireModeNum) ? LastFireTime[FireModeNum] : -1.f);
		if (RocketPrimaryDiagFor(this, FireModeNum))
		{
			UE_LOG(LogUTWeaponFix, Warning,
				TEXT("[RocketM1Diag] SERVER_REJECT reason=VALIDATION frame=%u t=%.4f mode=%d event=%d ack=%d state=%s pending0=%d"),
				(uint32)GFrameCounter, World->GetTimeSeconds(), FireModeNum, InFireEventIndex,
				AuthoritativeFireEventIndex.IsValidIndex(FireModeNum) ? AuthoritativeFireEventIndex[FireModeNum] : 0,
				GetCurrentState() ? *GetCurrentState()->GetClass()->GetName() : TEXT("null"),
				(UTOwner && UTOwner->IsPendingFire(0)) ? 1 : 0);
		}
        if (!Reserved || !Reserved->bDeferredRate)
            ClientConfirmFireEvent(FireModeNum, AuthoritativeFireEventIndex.IsValidIndex(FireModeNum) ? AuthoritativeFireEventIndex[FireModeNum] : 0);
        return;
    }

	UUTWeaponState* const RequestedFiringState = FiringState.IsValidIndex(FireModeNum)
		? FiringState[FireModeNum] : nullptr;
    const bool bQueuedDeferredRate = RateDelay > 0.f || bQueueBehindRate;
	const bool bCommitsImmediateFireShot = IsImmediateEquipFireState(RequestedFiringState);
	const bool bQueuedDeferredEquip = CurrentState == EquippingState
		&& bCommitsImmediateFireShot;
    const bool bRequestedTransactional = Cast<UUTWeaponStateFiring_Transactional>(RequestedFiringState) != nullptr;
    // Zoom hands off synchronously in BeginFiringSequence; it has no firing
    // tail to wait for. Deferring here leaves bDispatchReady false, blocks that
    // handoff in GotoState, and traps subsequent held shots behind the request.
    const bool bQueuedDeferredState = RequiresTransactionalRequest() && bRequestedTransactional
        && Cast<UUTWeaponStateFiring>(CurrentState) != nullptr
        && Cast<UUTWeaponStateFiring_Transactional>(CurrentState) == nullptr
        && Cast<UUTWeaponStateZooming>(CurrentState) == nullptr
        && CurrentState != RequestedFiringState;
    const bool bQueuedDeferredCharged = bQueuedDeferredState
        && Cast<UUTWeaponStateFiringChargedRocket_Transactional>(CurrentState) != nullptr;
	const TWeakObjectPtr<AUTWeaponFix> DeferredWeaponKey(this);
    const TWeakObjectPtr<AUTCharacter> AcceptedOwner(UTOwner);
    uint32 AcceptedRequestGeneration = 0;

	if (bQueuedDeferredEquip || bQueuedDeferredState || bRequestedTransactional)
	{
        // One accepted request owns this bounded slot. Immediate requests live
        // only through this RPC; equip and stock-state tails retain the payload.
        if (!bQueueBehindRate) ClearDeferredEquipFireContext();
		FDeferredEquipFireContext NewContext;
		NewContext.FireMode = FireModeNum;
		NewContext.ResolvedZOffset = (ZOffset != 0)
			? (float)(ZOffset - 127)
			: (UTOwner ? UTOwner->BaseEyeHeight : 0.f);
		NewContext.ServerAcceptTime = GetWorld()->GetTimeSeconds();
		NewContext.FireEventIndex = InFireEventIndex;
		NewContext.Generation = AllocateDeferredEquipFireGeneration();
        AcceptedRequestGeneration = NewContext.Generation;
		NewContext.ClientTimestamp = ClientTimestamp;
		NewContext.ClientViewRot = ClientViewRot;
		NewContext.Owner = UTOwner;
		NewContext.ClientHitChar = ClientHitChar;
		NewContext.ClientHeadOffset = ClientHeadOffset;
        NewContext.bDeferredEquip = bQueuedDeferredEquip;
        NewContext.bDeferredState = bQueuedDeferredState;
        NewContext.bDeferredRate = bQueuedDeferredRate;
        NewContext.bDispatchReady = !bQueuedDeferredEquip && !bQueuedDeferredState && !bQueuedDeferredRate;
        NewContext.ExpectedFiringState = RequestedFiringState;
        NewContext.WaitingState = CurrentState;
        NewContext.bAcceptedViaRetry = FixedRetryWeapons.Contains(this);
        if (Offer.Event != INDEX_NONE) NewContext.Frame.Reason = TEXT("ineligible");
        else if (bOrdinaryWithoutFrame && NewContext.bDispatchReady && !NewContext.bAcceptedViaRetry &&
            !bQueuedDeferredCharged && ClientHitChar && NCFrameShot::Enabled() && NCFireAnchor::Mode()==1)
            NewContext.Frame.OrdinaryHead = ClientHeadOffset;
        const AUTPlayerController* AnchorPC = UTOwner ? Cast<AUTPlayerController>(UTOwner->Controller) : nullptr;
        float AnchorRTT = 0.f;
        if (bRequestedTransactional && AnchorPC && !AnchorPC->IsLocalController()
            && (Cast<AUTPlusShockRifle>(this) || Cast<AUTPlusSniper>(this))
            && bTrackHitScanReplication && InstantHitInfo.IsValidIndex(FireModeNum)
            && InstantHitInfo[FireModeNum].ConeDotAngle <= 0.f
            && (!ProjClass.IsValidIndex(FireModeNum) || ProjClass[FireModeNum] == nullptr)
            && GetServerObservedRTTMs(AnchorPC, AnchorRTT))
        {
            // Admission uses this request's measured baseline, not a dispatch
            // scope which may be active during a re-entrant weapon callback.
            const float AnchorBase = FMath::Clamp(AnchorRTT - FMath::Max(0.f, GetConfiguredHitscanFudgeMs()),
                0.f, FMath::Max(0.f, MaxRewindMs)) * 0.0005f;
            auto& Choice = NewContext.Frame;
            NCFrameHistory::Reference Ref;
            bool bTry = Offer.Event != INDEX_NONE && NewContext.bDispatchReady &&
                !NewContext.bAcceptedViaRetry && !bQueuedDeferredCharged &&
                bFPFireFromCenter && IsDrawnViewRifle(this, FireModeNum) &&
                InstantHitInfo[FireModeNum].DamageType != nullptr;
            if (bTry)
            {
                const float Muzzle = bFPIgnoreInstantHitFireOffset ? 0.f : FireOffset.X;
                Choice.Reason = NCFrameHistory::Read(UTOwner,this,ClientMoveTime,Ref,
                    Offer.Origin,Offer.Aim,Muzzle,true,InFireEventIndex);
                Choice.Earlier=Ref.Earlier;
                bTry = FCString::Strcmp(Choice.Reason,TEXT("ok")) == 0;
                if (bTry && Offer.bClaim && (!Offer.Claim.IsValid() || Offer.Claim.Get() == UTOwner ||
                    Offer.Claim->GetWorld() != GetWorld() || !IsLiveHitscanTarget(Offer.Claim.Get())))
                {
                    bTry = false;
                    Choice.Reason = TEXT("claim_identity");
                }
            }
            TGuardValue<const NCFrameHistory::Reference*> RefScope(NCFrameHistory::Active,bTry ? &Ref : nullptr);
            // Consume exactly one original marked move. Shadow-only anchor admission,
            // with no change to the normal prediction time or time of dispatch.
            NewContext.Anchor = NCFireAnchor::Resolve(this, UTOwner, FireModeNum, InFireEventIndex,
                ClientMoveTime, bTry ? Offer.Origin : FVector(ClientFireLoc),
                bTry ? Offer.Aim : ClientViewRot, AnchorBase,
                AnchorRTT, FMath::Max(0.f, MaxRewindMs) * 0.0005f);
            if (bTry)
            {
                if (!NewContext.Anchor.bValid) Choice.Reason = TEXT("anchor");
                else
                {
                    Choice.Offer = Offer;
                    Choice.ServerEye = Ref.ServerEye;
                    Choice.Eye = Ref.ClientEye;
                    Choice.Start = Offer.Origin;
                    Choice.bCanApply = true;
                }
            }
        }
        NewContext.Source = bQueuedDeferredRate ? TEXT("DeferredRate")
            : bQueuedDeferredEquip ? TEXT("DeferredEquip")
            : bQueuedDeferredCharged ? TEXT("DeferredChargedTail")
            : bQueuedDeferredState ? TEXT("DeferredStateTail")
            : FixedRetryWeapons.Contains(this) ? TEXT("FixedRetry") : TEXT("FixedInitial");
        if (bQueuedDeferredRate)
        {
            NewContext.RateDueTime = FMath::Max(NewContext.ServerAcceptTime + RateDelay, PreviousRateDue);
            NewContext.RateMaxAge = ServerRateMaxAgeSeconds;
            NewContext.RatePredictionTime = GetHitValidationPredictionTime();
            NewContext.bRateObservedRTTValid = GetServerObservedRTTMs(
                Cast<AUTPlayerController>(UTOwner->Controller), NewContext.RateObservedRTTMs);
            TGuardValue<float> SavedZ(FireZOffset, NewContext.ResolvedZOffset);
            TGuardValue<float> SavedZTime(FireZOffsetTime, NewContext.ServerAcceptTime);
            TGuardValue<FRotator> SavedAim(CachedTransactionalRotation, ClientViewRot);
            TGuardValue<uint8> SavedMode(CurrentFireMode, FireModeNum);
            TGuardValue<bool> SavedDelayed(bNetDelayedShot, false);
            const bool bPreviousAimScope = HasScopedTransactionalAim(this);
            ScopedTransactionalAimWeapons.Add(this);
            NewContext.RateFireOrigin = GetFireStartLoc(FireModeNum);
            if (!bPreviousAimScope) ScopedTransactionalAimWeapons.Remove(this);
        }
        if (bQueueBehindRate)
            FollowingRateFireContexts.Add(DeferredWeaponKey, NewContext);
        else
        {
            DeferredEquipFireContexts.Add(DeferredWeaponKey, NewContext);
            DeferredEquipFireGenerations.Add(DeferredWeaponKey, NewContext.Generation);
        }
        if (NCFireDiagnostics::Enabled()) NCFireDiagnostics::Record(this, TEXT("ACCEPT"), FireModeNum, InFireEventIndex, NewContext.Generation,
            FString::Printf(TEXT("source=%s deferredEquip=%d deferredState=%d"), NewContext.Source, bQueuedDeferredEquip, bQueuedDeferredState));
        if (FireProvenance()) UE_LOG(LogUTWeaponFix, Warning,
            TEXT("[NCFireAuth] ACCEPT source=%s weapon=%s mode=%d event=%d generation=%u deferred=%d pitch=%.3f yaw=%.3f roll=%.3f z=%.3f claim=%s"),
            NewContext.Source, *GetName(), FireModeNum, InFireEventIndex, NewContext.Generation,
            bQueuedDeferredEquip || bQueuedDeferredState, ClientViewRot.Pitch, ClientViewRot.Yaw,
            ClientViewRot.Roll, NewContext.ResolvedZOffset, ClientHitChar ? *ClientHitChar->GetName() : TEXT("null"));
		UE_LOG(LogUTWeaponFix, Verbose,
			TEXT("[DeferredEquipFire] QUEUED mode=%d event=%d generation=%u clientT=%.4f aim=%s"),
			FireModeNum, InFireEventIndex, NewContext.Generation,
			ClientTimestamp, *ClientViewRot.ToString());
	}
	else
	{
		// A newer accepted immediate/non-shot Start owns this weapon now. Invalidate
		// any post-commit release callback from an older deferred equip event.
		ClearDeferredEquipFireContext();
        AcceptedRequestGeneration = AllocateDeferredEquipFireGeneration();
        DeferredEquipFireGenerations.Add(DeferredWeaponKey, AcceptedRequestGeneration);
        NCFireDiagnostics::Record(this, TEXT("ACCEPT"), FireModeNum, InFireEventIndex, AcceptedRequestGeneration,
            TEXT("source=FixedSynchronous deferredEquip=0 deferredState=0"));
	}

    if (bQueuedDeferredRate)
    {
        FDeferredEquipFireContext* Context = bQueueBehindRate
            ? FollowingRateFireContexts.Find(DeferredWeaponKey) : DeferredEquipFireContexts.Find(DeferredWeaponKey);
        if (!Context) return;
        if (!bQueueBehindRate)
        {
            FTimerDelegate Commit;
            Commit.BindUObject(this, &AUTWeaponFix::CompleteAcceptedRateFire, FireModeNum, AcceptedRequestGeneration);
            GetWorldTimerManager().SetTimer(Context->RateTimer, Commit, RateDelay, false);
        }
        if (NCFireDiagnostics::Enabled()) NCFireDiagnostics::Record(this, TEXT("RESERVE_RATE"), FireModeNum,
            InFireEventIndex, AcceptedRequestGeneration,
            FString::Printf(TEXT("waitMs=%.3f maxAgeMs=%.3f"), RateDelay * 1000.f, Context->RateMaxAge * 1000.f));
        // ACK is deliberately deferred until a real dispatch.
        return;
    }

    NCFireDiagnostics::FRequestScope TraceRequest(this, FireModeNum, InFireEventIndex, AcceptedRequestGeneration);

    CachedTransactionalRotation = ClientViewRot;
	// Exact ZeroRotator is a valid client direction. Scope every accepted fixed
	// request synchronously; the old Shock-only scope made other projectiles fall
	// back to the server's current rotation when the client aimed at +X.
	ScopedTransactionalAimWeapons.Add(this);
    if (ZOffset != 0)
    {
        // Decode byte back to float
        FireZOffset = ZOffset - 127;
        // IMPORTANT: Set time to NOW so GetFireStartLoc picks it up
        FireZOffsetTime = GetWorld()->GetTimeSeconds();
    }
    else
    {
        FireZOffset = 0;
        FireZOffsetTime = 0.f;
    }
    if (ClientHitChar != nullptr && bTrackHitScanReplication)
    {
        ReceivedHitScanHitChar = ClientHitChar;
        // InFireEventIndex matches FireEventIndex, so (ReceivedHitScanIndex == FireEventIndex) check passes
        ReceivedHitScanIndex = (uint8)InFireEventIndex;
        ReceivedHeadOffset = ClientHeadOffset;   // 327: client's rendered head position; clamped + bounded by the headshot gate
    }
    else
    {
        ReceivedHitScanHitChar = nullptr;
        ReceivedHitScanIndex = 0;
        ReceivedHeadOffset = FVector::ZeroVector;
    }

    // 2. UPDATE STATE
    if (AuthoritativeFireEventIndex.IsValidIndex(FireModeNum)) {

        AuthoritativeFireEventIndex[FireModeNum] = InFireEventIndex;
        FireEventIndex = (uint8)InFireEventIndex;
    }

    if (FireModeActiveState.IsValidIndex(FireModeNum))
    {
        FireModeActiveState[FireModeNum] = 1;
        CurrentlyFiringMode = FireModeNum;
    }


    TargetedCharacter = nullptr; // Clear Weapon's cached target
    if (UTOwner && UTOwner->Controller)
    {
        AUTPlayerController* PC = Cast<AUTPlayerController>(UTOwner->Controller);
        if (PC)
        {
            PC->LastShotTargetGuess = nullptr; // Clear Controller's cached target
        }
    }

    if (UTOwner)
    {
        UTOwner->SetPendingFire(FireModeNum, true);
		if (bQueuedDeferredEquip)
		{
			// ActiveState checks modes in numeric order. Make the exact accepted
			// equip-queued event win instead of letting an older other-mode latch
			// enter a different firing state before BringUpFinished replays this one.
			for (uint8 Mode = 0; Mode < GetNumFireModes(); ++Mode)
			{
				const UUTWeaponState* const OtherState = FiringState.IsValidIndex(Mode)
					? FiringState[Mode] : nullptr;
				if (Mode != FireModeNum && IsImmediateEquipFireState(OtherState))
				{
					UTOwner->SetPendingFire(Mode, false);
				}
			}
		}
    }
    // FIX: Cancel any deferred ActiveState transition from a previous stop.
    // Without this, the old timer fires mid-sequence and triggers a ghost shot
    // via ActiveState::BeginState's PendingFire auto-fire check.
    ClearDeferredActiveState();
    bIsTransactionalFire = true;

    // WEDGE FAST-RECOVERY (event-driven half; the Tick watchdog covers the no-input case):
    // an empty wedged charged state would swallow this Start silently — the transactional
    // cast below fails (the charged state inherits stock UUTWeaponStateFiring, not the
    // transactional state), so dispatch lands in the charged state's inherited stock
    // BeginFiringSequence, which just records PendingFireSequence and returns: no
    // projectile, no reject, no log (sassin's eaten primaries, 2026-07-24). Recover NOW so
    // THIS press fires instead of waiting for the watchdog. Clear both pending flags first
    // so ActiveState::BeginState can't auto-enter a firing state and double-fire before the
    // normal dispatch below re-latches and enters cleanly; GotoActiveState NOT StopFire
    // (StopFire re-enters the charged EndFiringSequence and re-wedges).
    if (UUTWeaponStateFiringChargedRocket_Transactional* WedgedChg = Cast<UUTWeaponStateFiringChargedRocket_Transactional>(GetCurrentState()))
    {
        if (IsChargedRocketStateWedged(WedgedChg))
        {
            AUTPlusWeap_RocketLauncher* WedgeRL = Cast<AUTPlusWeap_RocketLauncher>(this);
            const int32 WedgeLoadedRockets = WedgeRL ? FMath::Max(0, WedgeRL->NumLoadedRockets) : 0;
            const int32 WedgeLoadedBarrels = WedgeRL ? FMath::Max(0, WedgeRL->NumLoadedBarrels) : 0;
            if (WedgeLoadedRockets > 0)
            {
                // Only NumLoadedRockets is authoritative gameplay work owed to the
                // player. NumLoadedBarrels tracks loading/visual state and can remain
                // stale after a spread volley; it is not an unfired-projectile count.
                // A real loaded wedge must preserve and release its logical rockets
                // through the state's OWN burst path, which arms
                // FireLoadedRocketHandle so the state is busy (un-wedged) immediately. This
                // Start then proceeds to normal dispatch below, is recorded as the stock
                // PendingFireSequence with pawn PendingFire latched (set above), and the
                // charged RefireCheckTimer's post-burst primary handoff fires it AFTER the
                // volley — never both in the same frame.
                UE_LOG(LogUTWeaponFix, Warning, TEXT("[FireBlock] %s (%s) LOADED wedged ChargedRocket (loadedR=%d loadedB=%d) — force-releasing volley; incoming Start mode=%d defers to post-burst"),
                    *GetName(),
                    (UTOwner && UTOwner->PlayerState) ? *UTOwner->PlayerState->PlayerName : TEXT("?"),
                    WedgeLoadedRockets, WedgeLoadedBarrels, FireModeNum);
                ChargedWedgeFirstSeenTime = -1.f;
                WedgedChg->RecoverWedgedRelease();
            }
            else
            {
                UE_LOG(LogUTWeaponFix, Warning, TEXT("[FireBlock] %s (%s) EMPTY wedged ChargedRocket (loadedR=0 loadedB=%d) recovered by incoming Start mode=%d — firing it instead of swallowing"),
                    *GetName(),
                    (UTOwner && UTOwner->PlayerState) ? *UTOwner->PlayerState->PlayerName : TEXT("?"),
                    WedgeLoadedBarrels, FireModeNum);
                ChargedWedgeFirstSeenTime = -1.f;
                // Hide the pending flags around GotoActiveState so ActiveState::BeginState
                // can't auto-enter a firing state and double-fire this Start (same
                // hide/restore pattern as the charged RefireCheckTimer primary handoff).
                // The OTHER mode's held intent is restored afterwards; the incoming mode is
                // re-latched by the normal dispatch below.
                const uint8 OtherMode = (FireModeNum == 0) ? 1 : 0;
                const bool bOtherModeWasPending = UTOwner && UTOwner->IsPendingFire(OtherMode);
                if (UTOwner)
                {
                    UTOwner->SetPendingFire(0, false);
                    UTOwner->SetPendingFire(1, false);
                }
                GotoActiveState();
                if (UTOwner && bOtherModeWasPending)
                {
                    UTOwner->SetPendingFire(OtherMode, true);
                }
                // Restore this shot's transactional bookkeeping (set above at the top of this
                // function, conceptually cleared by abandoning the wedged session).
                if (FireModeActiveState.IsValidIndex(FireModeNum))
                {
                    for (int32 i = 0; i < FireModeActiveState.Num(); i++) { FireModeActiveState[i] = (i == FireModeNum) ? 1 : 0; }
                    CurrentlyFiringMode = FireModeNum;
                }
            }
        }
    }

    // Empty charged-wedge recovery above can have completed synchronously.
    // The accepted payload still owns the ensuing direct dispatch.
    if (bQueuedDeferredCharged && !Cast<UUTWeaponStateFiringChargedRocket_Transactional>(CurrentState))
    {
        FDeferredEquipFireContext* Context = DeferredEquipFireContexts.Find(DeferredWeaponKey);
        if (Context) Context->bDispatchReady = true;
    }

    // 3. EXECUTE FIRE (The New Logic)

    // Check if we are ALREADY in the transactional state (i.e., holding the button)
    UUTWeaponStateFiring_Transactional* TransState = Cast<UUTWeaponStateFiring_Transactional>(GetCurrentState());

    if (TransState && GetCurrentFireMode() == FireModeNum)
    {
		if (RocketPrimaryDiagFor(this, FireModeNum))
		{
			UE_LOG(LogUTWeaponFix, Warning,
				TEXT("[RocketM1Diag] SERVER_DISPATCH_EXISTING frame=%u t=%.4f mode=%d event=%d state=%s pending0=%d tracker=%d"),
				(uint32)GFrameCounter, World->GetTimeSeconds(), FireModeNum, InFireEventIndex,
				GetCurrentState() ? *GetCurrentState()->GetClass()->GetName() : TEXT("null"),
				(UTOwner && UTOwner->IsPendingFire(0)) ? 1 : 0, CurrentlyFiringMode);
		}
        // STATE IS ACTIVE: Just trigger the next shot in the sequence.
        TransState->TransactionalFire();
    }
    else
    {
		if (RocketPrimaryDiagFor(this, FireModeNum))
		{
			UE_LOG(LogUTWeaponFix, Warning,
				TEXT("[RocketM1Diag] SERVER_DISPATCH_ENTER frame=%u t=%.4f mode=%d event=%d state=%s currentMode=%d transState=%d pending0=%d tracker=%d"),
				(uint32)GFrameCounter, World->GetTimeSeconds(), FireModeNum, InFireEventIndex,
				GetCurrentState() ? *GetCurrentState()->GetClass()->GetName() : TEXT("null"),
				GetCurrentFireMode(), TransState ? 1 : 0,
				(UTOwner && UTOwner->IsPendingFire(0)) ? 1 : 0, CurrentlyFiringMode);
		}
        // STATE IS INACTIVE: Enter the state.
        // If we're currently firing a DIFFERENT mode, stop it first — mirrors
        // the client's cross-mode fix in StartFire. Without this, Mode 1 Start
        // arriving while Mode 0 is still active calls BeginFiringSequence(1)
        // which delegates to FiringState[0]->BeginFiringSequence(1) → OnMultiPress
        // → no state transition → shot never fires → dud projectile.
        if (TransState && GetCurrentFireMode() != FireModeNum)
        {
            UE_LOG(LogUTWeaponFix, Verbose, TEXT("[ServerStartFireFixed] Cross-mode: stopping Mode %d before entering Mode %d"),
                GetCurrentFireMode(), FireModeNum);
            EndFiringSequence(GetCurrentFireMode());
            GotoActiveState();
        }
        // BeginState() inside the new class will fire the first shot automatically.
        // This RPC is sent from the client's predicted FireShot path, so the server
        // can derive the value instead of trusting a redundant wire parameter.
        BeginFiringSequence(FireModeNum, true);
    }

    const uint32* CleanupGeneration = DeferredEquipFireGenerations.Find(DeferredWeaponKey);
    if (CleanupGeneration && *CleanupGeneration == AcceptedRequestGeneration
        && UTOwner == AcceptedOwner.Get())
    {
        bIsTransactionalFire = false;
        // Mirror the client-side clean-up at FireShot (line 696). Without this,
        // CachedTransactionalRotation stays alive between shots and any future
        // read with a stale gate would pick up the wrong rotation.
        CachedTransactionalRotation = FRotator::ZeroRotator;
        ScopedTransactionalAimWeapons.Remove(this);
        ReceivedHitScanHitChar = nullptr;
        FDeferredEquipFireContext* RemainingRequest = DeferredEquipFireContexts.Find(DeferredWeaponKey);
        if (RemainingRequest && RemainingRequest->Generation == AcceptedRequestGeneration && ((!bQueuedDeferredEquip && !bQueuedDeferredState)
            || (bQueuedDeferredState && RemainingRequest->bShotDispatched)))
        {
            ClearDeferredEquipFireContext(false, TEXT("dispatch_failed"));
        }
        if (bQueuedDeferredEquip || bQueuedDeferredState)
        {
            ReceivedHitScanIndex = 0;
            ReceivedHeadOffset = FVector::ZeroVector;
            FireZOffset = 0.f;
            FireZOffsetTime = 0.f;
        }
    }

    // 4. CONFIRM — always sent, including shock balls. Keeps event indices synced
    // and clears the resend queue. Shock ball fakes are preserved in
    // ClientConfirmFireEvent_Implementation (not destroyed) to prevent the
    // 80+ ping visual hitch. See that function for details.
    if (UTOwner)
    {
		if (RocketPrimaryDiagFor(this, FireModeNum))
		{
			UE_LOG(LogUTWeaponFix, Warning,
				TEXT("[RocketM1Diag] SERVER_ACK_SEND frame=%u t=%.4f wep=%p player=%s mode=%d event=%d state=%s currentMode=%d tracker=%d pending0=%d lft0=%.4f"),
				(uint32)GFrameCounter, World->GetTimeSeconds(), this, RocketPrimaryDiagPlayer(this),
				FireModeNum, InFireEventIndex,
				GetCurrentState() ? *GetCurrentState()->GetClass()->GetName() : TEXT("null"),
				CurrentFireMode, CurrentlyFiringMode, UTOwner->IsPendingFire(0) ? 1 : 0,
				LastFireTime.IsValidIndex(0) ? LastFireTime[0] : -1.f);
		}
        if (FireProvenance()) UE_LOG(LogUTWeaponFix, Warning,
            TEXT("[NCFireAuth] ACK weapon=%s mode=%d event=%d generation=%u"),
            *GetName(), FireModeNum, InFireEventIndex, AcceptedRequestGeneration);
        NCFireDiagnostics::Record(this, TEXT("ACK_SENT"), FireModeNum, InFireEventIndex, AcceptedRequestGeneration);
        ClientConfirmFireEvent(FireModeNum, InFireEventIndex);
    }
}

void AUTWeaponFix::Removed()
{
    ClearFlakShellClaims();
    NCFireAnchor::InvalidateWeapon(this);
    FireProtocolController = UTOwner ? UTOwner->Controller : nullptr;
    ClearDeferredActiveState();
    NCClientFireTiming::Forget(this);
    DeferredActiveGenerations.Remove(TWeakObjectPtr<AUTWeaponFix>(this));
	StopShockInputTrace();
	ClearDeferredEquipFireContext(true, TEXT("removed"));
	// A delayed Flak prediction belongs to this weapon instance. Once it is removed,
	// the authoritative replicated projectile (if any) is the only valid visual source.
	ClearDelayedFlakFakeProjectiles();
	DestroyFirstPersonHologramDepthMesh();

	// Cache the owner's last known fire position before Super::Removed() nulls UTOwner.
	// This enables the trade-kill grace period — if a fire RPC arrives within
	// TradeKillGracePeriod after death, we can still spawn the projectile.
	if (UTOwner && Role == ROLE_Authority)
	{
		CachedFireStartLoc = GetFireStartLoc();
		CachedFireRotation = GetBaseFireRotation();
		OwnerLostTime = GetWorld()->GetTimeSeconds();

		// Force-fire loaded rockets on death. If the player was holding alt-fire
		// to load rockets and died before releasing, fire them now.
		AUTPlusWeap_RocketLauncher* RL = Cast<AUTPlusWeap_RocketLauncher>(this);
		if (RL && RL->NumLoadedBarrels > 0)
		{
			UE_LOG(LogUTWeaponFix, Log, TEXT("[DeathRelease] Firing %d loaded rockets on death"), RL->NumLoadedBarrels);
			// FireShot on the charged state will spawn all loaded rockets
			CurrentFireMode = 1; // alt-fire mode for loaded rockets
			Super::FireShot();
		}
	}
	for (int32 Mode = 0; Mode < 2; ++Mode)
	{
		GetWorldTimerManager().ClearTimer(RetryFireHandle[Mode]);
		bBufferedClickPending[Mode] = false;
	}
	ScopedTransactionalAimWeapons.Remove(this);
	CachedTransactionalRotation = FRotator::ZeroRotator;
	Super::Removed();
}

void AUTWeaponFix::Destroyed()
{
    NCFireAnchor::InvalidateWeapon(this);
    ClearDeferredActiveState();
    NCClientFireTiming::Forget(this);
    DeferredActiveGenerations.Remove(TWeakObjectPtr<AUTWeaponFix>(this));
	StopShockInputTrace();
	ClearDeferredEquipFireContext(true, TEXT("destroyed"));
    ServerActualFireTimes.Remove(TWeakObjectPtr<AUTWeaponFix>(this));
	// Direct replay/admin destruction can bypass normal inventory removal. Break
	// the master-pose relationship before the actor's component teardown starts.
	for (int32 Mode = 0; Mode < 2; ++Mode)
	{
		GetWorldTimerManager().ClearTimer(RetryFireHandle[Mode]);
		bBufferedClickPending[Mode] = false;
	}
	ScopedTransactionalAimWeapons.Remove(this);
	CachedTransactionalRotation = FRotator::ZeroRotator;
	DestroyFirstPersonHologramDepthMesh();
	Super::Destroyed();
}

bool AUTWeaponFix::IsChargedRocketStateWedged(UUTWeaponStateFiringChargedRocket_Transactional* Chg)
{
    if (Chg == nullptr)
    {
        return false;
    }
    FTimerManager& TM = GetWorldTimerManager();
    return !TM.IsTimerActive(Chg->LoadTimerHandle)
        && !TM.IsTimerActive(Chg->GraceTimerHandle)
        && !TM.IsTimerActive(Chg->FireLoadedRocketHandle)
        && !TM.IsTimerActive(Chg->RefireCheckHandle);
}

void AUTWeaponFix::Tick(float DeltaTime)
{
    Super::Tick(DeltaTime);
    if (Role == ROLE_Authority && UTOwner && NCFrameShot::Enabled() &&
        NCFireAnchor::Mode() == 1 && UTOwner->GetWeapon() == this &&
        IsDrawnViewRifle(this,0) && !NCFrameShot::PeerFor(this,UTOwner))
    {
        APlayerController* PC = Cast<APlayerController>(UTOwner->Controller);
        if (PC && !PC->IsLocalController() && PC->GetNetConnection())
        {
            NCFrameShot::Grant(this,UTOwner);
            ClientConfirmFireEvent(NCFrameShot::AdvertMode,NCFrameShot::Advert);
            NCB6::Watch(GetWorld());
            if(NCB6::Enabled())
            {
                if(auto* Peer6=NCFrameShot::PeerFor(this,UTOwner))Peer6->bSix=true;
                ClientConfirmFireEvent(NCFrameShot::AdvertMode,NCB6::Advert);
            }
        }
    }
#if !UE_SERVER
	RefreshShockInputTrace();
	if (ShockInputTraceInputComponent != nullptr)
	{
		NCShockInputTrace::Tick(this);
	}
#endif

    // ChargedWedgeFirstSeenTime is a transition marker, not state that may leak
    // into another weapon state or charge cycle. Clear it even when the normal
    // watchdog body below is skipped because the weapon already left firing.
    if (Role == ROLE_Authority && ChargedWedgeFirstSeenTime >= 0.f)
    {
        UUTWeaponStateFiringChargedRocket_Transactional* MarkerState =
            Cast<UUTWeaponStateFiringChargedRocket_Transactional>(GetCurrentState());
        const bool bLeftObservedState = !IsFiring() || MarkerState == nullptr;
        if (bLeftObservedState)
        {
            if (RocketPrimaryDiagFor(this, 0, 2))
            {
                AUTPlusWeap_RocketLauncher* MarkerRL = Cast<AUTPlusWeap_RocketLauncher>(this);
                UE_LOG(LogUTWeaponFix, Warning,
                    TEXT("[RocketM1Diag] WEDGE_MARKER_RESET frame=%u t=%.4f reason=%s observedFor=%.4f state=%s loadedR=%d loadedB=%d"),
                    (uint32)GFrameCounter, GetWorld()->GetTimeSeconds(),
                    TEXT("state_exit"),
                    GetWorld()->GetTimeSeconds() - ChargedWedgeFirstSeenTime,
                    GetCurrentState() ? *GetCurrentState()->GetClass()->GetName() : TEXT("null"),
                    MarkerRL ? MarkerRL->NumLoadedRockets : -1,
                    MarkerRL ? MarkerRL->NumLoadedBarrels : -1);
            }
            ChargedWedgeFirstSeenTime = -1.f;
        }
    }

    // --- WATCHDOG UNLOCK ---
    // If the weapon is marked as firing a mode, but the state machine says we are "Active" (Idle),
    // it means the Charged State finished (rockets fired/loaded) and returned to idle
    // without explicitly clearing the CurrentlyFiringMode flag.
    // We must clear it here to unlock the weapon for the next shot.
    if (CurrentlyFiringMode != 255 && GetCurrentState() == ActiveState)
    {
        
        // Clean up the active state array as well just to be safe
        if (FireModeActiveState.IsValidIndex(CurrentlyFiringMode))
        {
            FireModeActiveState[CurrentlyFiringMode] = 0;
        }
		CurrentlyFiringMode = 255;
    }


    // WATCHDOG: Prevent a stuck firing state from hanging (client disconnect / lost Stop packet, OR
    // a WEDGED charged-rocket state silently swallowing primaries — the rocket-only ~20s no-reg).
    if (Role == ROLE_Authority && IsFiring())
    {
        if (UUTWeaponStateFiringChargedRocket_Transactional* Chg = Cast<UUTWeaponStateFiringChargedRocket_Transactional>(CurrentState))
        {
            // A legitimately-active charged state always has one of these in flight (loading, grace,
            // mid-burst, or the post-burst refire wait) and self-transitions — leave it alone. A charged
            // state that is IsFiring() with NONE of them is WEDGED: it never self-
            // transitions, and an incoming primary routes through its inherited stock
            // UUTWeaponStateFiring::BeginFiringSequence which just sets PendingFireSequence and returns —
            // no projectile, no reject, no log. Only the rocket has this state, which is why the no-reg
            // is rocket-only.
            if (!IsChargedRocketStateWedged(Chg))
            {
                if (ChargedWedgeFirstSeenTime >= 0.f && RocketPrimaryDiagFor(this, 0, 2))
                {
                    AUTPlusWeap_RocketLauncher* ClearedRL = Cast<AUTPlusWeap_RocketLauncher>(this);
                    UE_LOG(LogUTWeaponFix, Warning,
                        TEXT("[RocketM1Diag] WEDGE_CLEARED frame=%u t=%.4f observedFor=%.4f charging=%d loadedR=%d loadedB=%d timers(load=%.4f grace=%.4f burst=%.4f refire=%.4f)"),
                        (uint32)GFrameCounter, GetWorld()->GetTimeSeconds(),
                        GetWorld()->GetTimeSeconds() - ChargedWedgeFirstSeenTime,
                        Chg->bCharging ? 1 : 0,
                        ClearedRL ? ClearedRL->NumLoadedRockets : -1,
                        ClearedRL ? ClearedRL->NumLoadedBarrels : -1,
                        GetWorldTimerManager().GetTimerRemaining(Chg->LoadTimerHandle),
                        GetWorldTimerManager().GetTimerRemaining(Chg->GraceTimerHandle),
                        GetWorldTimerManager().GetTimerRemaining(Chg->FireLoadedRocketHandle),
                        GetWorldTimerManager().GetTimerRemaining(Chg->RefireCheckHandle));
                }
                ChargedWedgeFirstSeenTime = -1.f;
                return;
            }

            // WEDGED. Stamp + root-cause snapshot on first observation (the wedge-ENTRY path
            // is still unidentified — this names what the state looked like the moment it
            // went dead), then debounce ~0.25s so a transient no-timer instant between state
            // callbacks can't false-trigger. (sassin's 2026-07-24 wedge ate primary clicks
            // for the full 2.5s under the old shared 2.5x-refire gate.)
            AUTPlusWeap_RocketLauncher* RL = Cast<AUTPlusWeap_RocketLauncher>(this);
            const int32 LoadedRockets = RL ? FMath::Max(0, RL->NumLoadedRockets) : 0;
            const int32 LoadedBarrels = RL ? FMath::Max(0, RL->NumLoadedBarrels) : 0;
            const float Now = GetWorld()->GetTimeSeconds();
            if (ChargedWedgeFirstSeenTime < 0.f)
            {
                ChargedWedgeFirstSeenTime = Now;
				if (RocketPrimaryDiagFor(this, 0, 2))
				{
					UE_LOG(LogUTWeaponFix, Warning,
						TEXT("[RocketM1Diag] WEDGE_ARMED frame=%u t=%.4f role=%d net=%d state=%s currentMode=%d tracker=%d loadedR=%d loadedB=%d pending0=%d pending1=%d lft0=%.4f timers(load=%.4f grace=%.4f burst=%.4f refire=%.4f)"),
						(uint32)GFrameCounter, Now, (int32)Role, (int32)GetNetMode(),
						GetCurrentState() ? *GetCurrentState()->GetClass()->GetName() : TEXT("null"),
						CurrentFireMode, CurrentlyFiringMode, LoadedRockets, LoadedBarrels,
						(UTOwner && UTOwner->IsPendingFire(0)) ? 1 : 0,
						(UTOwner && UTOwner->IsPendingFire(1)) ? 1 : 0,
						LastFireTime.IsValidIndex(0) ? LastFireTime[0] : -1.f,
						GetWorldTimerManager().GetTimerRemaining(Chg->LoadTimerHandle),
						GetWorldTimerManager().GetTimerRemaining(Chg->GraceTimerHandle),
						GetWorldTimerManager().GetTimerRemaining(Chg->FireLoadedRocketHandle),
						GetWorldTimerManager().GetTimerRemaining(Chg->RefireCheckHandle));
				}
                UE_LOG(LogUTWeaponFix, Warning, TEXT("[WedgeArmed] %s (%s) charged state idle without exit: mode=%d CurFiring=%d loadedR=%d loadedB=%d pend0=%d pend1=%d sinceFire0=%.2fs sinceFire1=%.2fs pendingWpn=%d"),
                    *GetName(),
                    (UTOwner && UTOwner->PlayerState) ? *UTOwner->PlayerState->PlayerName : TEXT("?"),
                    CurrentFireMode, CurrentlyFiringMode, LoadedRockets, LoadedBarrels,
                    (UTOwner && UTOwner->IsPendingFire(0)) ? 1 : 0,
                    (UTOwner && UTOwner->IsPendingFire(1)) ? 1 : 0,
                    LastFireTime.IsValidIndex(0) ? Now - LastFireTime[0] : -1.f,
                    LastFireTime.IsValidIndex(1) ? Now - LastFireTime[1] : -1.f,
                    (UTOwner && UTOwner->GetPendingWeapon()) ? 1 : 0);
                return;
            }
            if (Now - ChargedWedgeFirstSeenTime < 0.25f)
            {
                return;
            }
            if (LoadedRockets > 0)
            {
                // Preserve only real logical rockets. The loading/visual barrel count can
                // remain nonzero after a normal spread burst and must never cause another
                // projectile. A genuine loaded wedge is force-released through the charged
                // state's own path.
                if (Now - ChargedWedgeFirstSeenTime >= 1.0f)
                {
                    UE_LOG(LogUTWeaponFix, Warning, TEXT("[FireBlock] %s abandoning a LOADED wedged ChargedRocket after failed force-release (loadedR=%d loadedB=%d) — volley lost"),
                        *GetName(), LoadedRockets, LoadedBarrels);
                    ChargedWedgeFirstSeenTime = -1.f;
                    CurrentlyFiringMode = 255;
                    for (int32 i = 0; i < FireModeActiveState.Num(); i++) { FireModeActiveState[i] = 0; }
                    GotoActiveState();
                    return;
                }
                Chg->RecoverWedgedRelease();
                return;
            }
            UE_LOG(LogUTWeaponFix, Warning, TEXT("[FireBlock] %s fast-recovered an empty WEDGED ChargedRocket state (mode=%d CurFiring=%d loadedR=0 loadedB=%d wedged=%.2fs)"),
                *GetName(), CurrentFireMode, CurrentlyFiringMode, LoadedBarrels, Now - ChargedWedgeFirstSeenTime);
			if (RocketPrimaryDiagFor(this, 0, 2))
			{
				UE_LOG(LogUTWeaponFix, Warning,
					TEXT("[RocketM1Diag] WEDGE_RECOVER frame=%u t=%.4f wedgedFor=%.4f state=%s currentMode=%d tracker=%d pending0=%d loadedR=%d loadedB=%d"),
					(uint32)GFrameCounter, Now, Now - ChargedWedgeFirstSeenTime,
					GetCurrentState() ? *GetCurrentState()->GetClass()->GetName() : TEXT("null"),
					CurrentFireMode, CurrentlyFiringMode,
					(UTOwner && UTOwner->IsPendingFire(0)) ? 1 : 0, LoadedRockets, LoadedBarrels);
			}
            ChargedWedgeFirstSeenTime = -1.f;
            CurrentlyFiringMode = 255;
            for (int32 i = 0; i < FireModeActiveState.Num(); i++) { FireModeActiveState[i] = 0; }
            GotoActiveState();   // NOT StopFire — StopFire re-enters the charged EndFiringSequence and re-wedges
            return;
        }
        else
        {
            ChargedWedgeFirstSeenTime = -1.f;
        }

        float RefireTime = GetRefireTime(CurrentFireMode);

        // If we haven't received a valid RPC in > 2.5x the refire time, assume connection loss.
        // (e.g., for Link Gun (0.12s), if silent for 0.3s, kill it).
        float TimeoutThreshold = FMath::Max(0.25f, RefireTime * 2.5f);

        // LastFireTime is stamped by AUTWeaponFix::FireShot and the transactional/beam
        // states — and by stock-routed overrides (minigun mode 0) that must stamp it
        // themselves, because nothing else on the stock path writes it.
        if (LastFireTime.IsValidIndex(CurrentFireMode))
        {
            if (LastFireTime[CurrentFireMode] <= 0.f)
            {
                // Constructor sentinel: this mode has never stamped. Comparing against -1
                // reads as instantly stale and would StopFire a healthy stream on its first
                // tick (the NCPMinigun mode-0 collapse). Arm the clock from now instead —
                // a genuinely dead state still gets cleaned up one threshold later.
                LastFireTime[CurrentFireMode] = GetWorld()->GetTimeSeconds();
            }
            else if (GetWorld()->GetTimeSeconds() - LastFireTime[CurrentFireMode] > TimeoutThreshold)
            {
                // Spin-down is not a wedge: after release, stock UUTWeaponStateFiringSpinUp
                // stays the current state (IsFiring) through CoolDownTime with nothing
                // stamping LastFireTime, so the stale test trips on nearly every minigun
                // release — and StopFire here repeats every tick (it never exits the state)
                // while erasing a re-pressed PendingFire mid-cooldown (feathered-respin
                // no-reg). A live cooldown timer proves the state exits on its own; keep
                // the idle clock current instead, so a state that somehow outlives its
                // cooldown is still reaped one threshold later.
                UUTWeaponStateFiringSpinUp* SpinDown = Cast<UUTWeaponStateFiringSpinUp>(CurrentState);
                if (SpinDown != nullptr && GetWorldTimerManager().IsTimerActive(SpinDown->CoolDownFinishedHandle))
                {
                    LastFireTime[CurrentFireMode] = GetWorld()->GetTimeSeconds();
                }
                else
                {
                    // Charged states never reach here — every wedge path above returns. This is the
                    // generic stuck-firing watchdog (client disconnect / lost Stop) for the other
                    // firing states only. Force stop: kills the looping audio and resets the state.
                    UE_LOG(LogUTWeaponFix, Warning,
                        TEXT("[FireBlock] %s stuck-fire watchdog StopFire: mode=%d idle=%.2fs threshold=%.2fs state=%s"),
                        *GetName(), CurrentFireMode,
                        GetWorld()->GetTimeSeconds() - LastFireTime[CurrentFireMode], TimeoutThreshold,
                        GetCurrentState() ? *GetCurrentState()->GetClass()->GetName() : TEXT("null"));
                    StopFireInternal(CurrentFireMode);
                }
            }
        }
    }
}


bool AUTWeaponFix::ValidateStartFireFixedPayload(uint8 FireModeNum, int32 InFireEventIndex,
    float ClientTimestamp, FRotator ClientViewRot, FVector ClientHeadOffset)
{
    // Sanity-bound the client head offset at the RPC edge. The headshot gate clamps it downstream, but a NaN
    // defeats FMath::Clamp (NaN fails every comparison) and that clamp is currently the sole defense, so reject
    // NaN/Inf or an absurd magnitude here. A legit offset is the rendered head relative to the body (~110u up),
    // so the 1000u bound is hugely generous — no honest client is ever caught; only a tampered one is dropped.
    if (ClientHeadOffset.ContainsNaN()
        || ClientHeadOffset.SizeSquared() > FMath::Square(1000.0f)
        || ClientViewRot.ContainsNaN())
    {
        return false;
    }
    return FireModeNum < GetNumFireModes() &&
        InFireEventIndex > 0 &&
        FMath::IsFinite(ClientTimestamp) &&
        ClientTimestamp > 0.0f;
}

bool AUTWeaponFix::ServerStartFireFixed_Validate(uint8 FireModeNum, int32 InFireEventIndex,
    float ClientTimestamp, FRotator ClientViewRot, AUTCharacter* ClientHitChar, uint8 ZOffset,
    FVector ClientHeadOffset, float ClientMoveTime, FVector_NetQuantize10 ClientFireLoc)
{
    return FMath::IsFinite(ClientMoveTime) && !ClientFireLoc.ContainsNaN() && ValidateStartFireFixedPayload(FireModeNum, InFireEventIndex, ClientTimestamp,
        ClientViewRot, ClientHeadOffset);
}




void AUTWeaponFix::ServerStopFireFixed_Implementation(uint8 FireModeNum, int32 InFireEventIndex)
{
    if (!Is329FireProtocolReady() || (FireModeNum == 1 && Cast<AUTPlusWeap_RocketLauncher>(this))) return;
    NCFireDiagnostics::Record(this, TEXT("STOP_RECEIVE"), FireModeNum, InFireEventIndex, 0, TEXT(""), TEXT("fixed_stop"));
    // Diagnostic only: the existing wire carries a shot watermark, not a unique
    // physical release generation. Do not infer ownership from PendingFire.
    if (FireProvenance())
    {
        const FDeferredEquipFireContext* Context = DeferredEquipFireContexts.Find(TWeakObjectPtr<AUTWeaponFix>(this));
        const int32 PriorStop = LastProcessedStopEventIndex.IsValidIndex(FireModeNum) ? LastProcessedStopEventIndex[FireModeNum] : INDEX_NONE;
        const int32 Auth = AuthoritativeFireEventIndex.IsValidIndex(FireModeNum) ? AuthoritativeFireEventIndex[FireModeNum] : INDEX_NONE;
        const TCHAR* Reason = InFireEventIndex <= PriorStop ? TEXT("RepeatedOrOlderStop")
            : InFireEventIndex < Auth ? TEXT("OlderThanAuth")
            : int64(InFireEventIndex) > int64(Auth) + 10 ? TEXT("Lookahead") : TEXT("Process");
        UE_LOG(LogUTWeaponFix, Warning,
            TEXT("[NCFireAuth] STOP reason=%s weapon=%s mode=%d received=%d priorStop=%d auth=%d pending0=%d pending1=%d currentWeapon=%s owner=%s retainedEvent=%d generation=%u released=%d consumed=%d ownerMatch=%d"),
            Reason, *GetName(), FireModeNum, InFireEventIndex, PriorStop, Auth,
            UTOwner && UTOwner->IsPendingFire(0), UTOwner && UTOwner->IsPendingFire(1),
            UTOwner && UTOwner->GetWeapon() ? *UTOwner->GetWeapon()->GetName() : TEXT("null"),
            UTOwner ? *UTOwner->GetName() : TEXT("null"), Context ? Context->FireEventIndex : INDEX_NONE,
            Context ? Context->Generation : 0, Context && Context->bReleaseSeen,
            Context && Context->bShotDispatched, Context && Context->Owner.Get() == UTOwner);
    }

    // Initial and retry RPCs carry the same stop. Process whichever arrives first,
    // then make later copies idempotent.
    if (LastProcessedStopEventIndex.IsValidIndex(FireModeNum)
        && InFireEventIndex <= LastProcessedStopEventIndex[FireModeNum])
    {
        NCFireDiagnostics::Record(this, TEXT("STOP_RESULT"), FireModeNum, InFireEventIndex, 0,
            TEXT("accepted=0 reason=repeated_or_older"), TEXT("fixed_stop"));
        return;
    }

    // A stop for an older press must not cancel a newer held fire. Also reject an
    // implausible jump instead of letting a client move the authoritative sequence
    // far enough ahead to suppress legitimate starts.
    if (AuthoritativeFireEventIndex.IsValidIndex(FireModeNum))
    {
        const int32 LastAuthoritativeIndex = AuthoritativeFireEventIndex[FireModeNum];
        if (InFireEventIndex < LastAuthoritativeIndex)
        {
            NCFireDiagnostics::Record(this, TEXT("STOP_RESULT"), FireModeNum, InFireEventIndex, 0,
                TEXT("accepted=0 reason=older_than_auth"), TEXT("fixed_stop"));
            return;
        }
        if (int64(InFireEventIndex) > int64(LastAuthoritativeIndex) + 10)
        {
            NCFireDiagnostics::Record(this, TEXT("STOP_RESULT"), FireModeNum, InFireEventIndex, 0,
                TEXT("accepted=0 reason=lookahead"), TEXT("fixed_stop"));
            UE_LOG(LogUTWeaponFix, Warning,
                TEXT("[ServerStopFireFixed] Rejected sequence jump. Mode %d EventIndex %d vs LastProcessed %d"),
                FireModeNum, InFireEventIndex, LastAuthoritativeIndex);
            return;
        }
        AuthoritativeFireEventIndex[FireModeNum] = InFireEventIndex;
    }
    if (LastProcessedStopEventIndex.IsValidIndex(FireModeNum))
    {
        LastProcessedStopEventIndex[FireModeNum] = InFireEventIndex;
    }

    NCFireDiagnostics::Record(this, TEXT("STOP_RESULT"), FireModeNum, InFireEventIndex, 0,
        TEXT("accepted=1 reason=process"), TEXT("fixed_stop"));
	// Do not cancel an already accepted equip-queued shot: the owning client has
	// predicted it and the server has ACKed its reservation. Remember that the
	// physical button is up, commit that one shot with its saved payload, then
	// leave the firing state on the guarded next tick.
	const TWeakObjectPtr<AUTWeaponFix> DeferredWeaponKey(this);
	FDeferredEquipFireContext* const DeferredContext = DeferredEquipFireContexts.Find(DeferredWeaponKey);
	const uint32* const DeferredGeneration = DeferredEquipFireGenerations.Find(DeferredWeaponKey);
	if (DeferredContext != nullptr
		&& DeferredGeneration != nullptr
		&& DeferredContext->Generation == *DeferredGeneration
		&& DeferredContext->Owner.Get() == UTOwner
		&& DeferredContext->FireMode == FireModeNum
		&& InFireEventIndex >= DeferredContext->FireEventIndex)
	{
		DeferredContext->bReleaseSeen = true;
		UE_LOG(LogUTWeaponFix, Verbose,
			TEXT("[DeferredEquipFire] RELEASE_SEEN mode=%d event=%d stop=%d generation=%u"),
			FireModeNum, DeferredContext->FireEventIndex,
			InFireEventIndex, DeferredContext->Generation);
	}

    FDeferredEquipFireContext* Following = FollowingRateFireContexts.Find(DeferredWeaponKey);
    if (Following && Following->Owner.Get() == UTOwner && Following->FireMode == FireModeNum
        && InFireEventIndex >= Following->FireEventIndex) Following->bReleaseSeen = true;

	// Log only the accepted fixed Stop. Retry copies return at the idempotency gate
	// above, keeping level-2 dogfood volume transition-oriented.
	if (RocketPrimaryDiagFor(this, FireModeNum))
	{
		UUTWeaponStateFiringChargedRocket_Transactional* const ChargedState =
			Cast<UUTWeaponStateFiringChargedRocket_Transactional>(GetCurrentState());
		AUTPlusWeap_RocketLauncher* const RocketWeapon = Cast<AUTPlusWeap_RocketLauncher>(this);
		UE_LOG(LogUTWeaponFix, Warning,
			TEXT("[RocketM1Diag] SERVER_STOP_ACCEPT frame=%u t=%.4f player=%s mode=%d event=%d authEvent=%d state=%s tracker=%d active0=%d pending0=%d pending1=%d charged=%d charging=%d releaseReq=%d releaseCommit=%d loadedR=%d loadedB=%d timers(load=%.4f grace=%.4f burst=%.4f refire=%.4f)"),
			(uint32)GFrameCounter, GetWorld() ? GetWorld()->GetTimeSeconds() : -1.f,
			RocketPrimaryDiagPlayer(this), FireModeNum, InFireEventIndex,
			AuthoritativeFireEventIndex.IsValidIndex(FireModeNum) ? AuthoritativeFireEventIndex[FireModeNum] : -1,
			GetCurrentState() ? *GetCurrentState()->GetClass()->GetName() : TEXT("null"),
			CurrentlyFiringMode, FireModeActiveState.IsValidIndex(0) ? FireModeActiveState[0] : 255,
			(UTOwner && UTOwner->IsPendingFire(0)) ? 1 : 0,
			(UTOwner && UTOwner->IsPendingFire(1)) ? 1 : 0,
			ChargedState ? 1 : 0, (ChargedState && ChargedState->bCharging) ? 1 : 0,
			(ChargedState && ChargedState->bReleaseRequested) ? 1 : 0,
			(ChargedState && ChargedState->bReleaseCommitted) ? 1 : 0,
			RocketWeapon ? RocketWeapon->NumLoadedRockets : -1,
			RocketWeapon ? RocketWeapon->NumLoadedBarrels : -1,
			ChargedState ? GetWorldTimerManager().GetTimerRemaining(ChargedState->LoadTimerHandle) : -1.f,
			ChargedState ? GetWorldTimerManager().GetTimerRemaining(ChargedState->GraceTimerHandle) : -1.f,
			ChargedState ? GetWorldTimerManager().GetTimerRemaining(ChargedState->FireLoadedRocketHandle) : -1.f,
			ChargedState ? GetWorldTimerManager().GetTimerRemaining(ChargedState->RefireCheckHandle) : -1.f);
	}
    
    // 1. Clear authoritative state flags
    if (FireModeActiveState.IsValidIndex(FireModeNum))
    {
        FireModeActiveState[FireModeNum] = 0;
    }
    if (CurrentlyFiringMode == FireModeNum)
    {
        CurrentlyFiringMode = 255;
    }

    // Stop fire is the end of the transactional session — clear the cache so
    // no future read sees stale data. (The previous "inject then clear" block
    // here was dead: it set the cache, then unconditionally cleared it on the
    // very next lines.)
    bIsTransactionalFire = false;
    CachedTransactionalRotation = FRotator::ZeroRotator;
    ScopedTransactionalAimWeapons.Remove(this);

	// A delayed Stop may arrive after another weapon becomes current because the
	// weapon RPC and ServerSwitchWeapon use different actor channels. Preserve the
	// pawn-global release contract below (ncp.StopClearsPending), but do not let the
	// old weapon run a state transition or clear controller data owned by the new
	// equip lifetime.
	const bool bOwnsWeaponStateLifetime = UTOwner != nullptr
		&& UTOwner->GetWeapon() == this
		&& CurrentState != nullptr
		&& CurrentState != InactiveState;

    // Server Stop honor (ncp.StopClearsPending, default ON — see the cvar comment for the
    // full rationale): a received Stop is authoritative notice that this fire mode is no
    // longer held, so clear the pawn flag REGARDLESS of weapon state. The state-gated
    // EndFiringSequence below stays as-is for firing/effect cleanup; this line is what the
    // guard was silently dropping when the Stop landed mid-switch. GhostFix() kept in the
    // gate so flipping that prototype on doesn't lose its old clear if this cvar is 0.
    if ((StopClearsPending() || GhostFix()) && UTOwner)
    {
        const bool bWasPending = UTOwner->IsPendingFire(FireModeNum);
        const bool bInMatchingFiringState = FiringState.IsValidIndex(FireModeNum)
            && GetCurrentState() == FiringState[FireModeNum];
        // The exact hazard this cvar exists for: flag latched + Stop arrived out-of-state.
        // Without the clear, the next UUTWeaponStateActive::BeginState auto-fire reads it.
        // Logged always (not just FireDbg) — proves the stale condition occurred, not that
        // a shot was certain — so a dogfood roll can count occurrences per match.
        if (bWasPending && !bInMatchingFiringState)
        {
            UE_LOG(LogUTWeaponFix, Warning, TEXT("[StalePending] %s (%s) cleared out-of-state PendingFire mode=%d state=%s pendingWpn=%d"),
                *GetName(),
                UTOwner->PlayerState ? *UTOwner->PlayerState->PlayerName : TEXT("?"),
                FireModeNum,
                (GetCurrentState() ? *GetCurrentState()->GetName() : TEXT("null")),
                (UTOwner->GetPendingWeapon() ? 1 : 0));
        }
        if (FireDbg())
        {
            UE_LOG(LogUTWeaponFix, Warning, TEXT("[FireDbg] ServerStopFire clear mode=%d role=%d state=%s wasPending=%d pendingWpn=%d"),
                FireModeNum, (int32)Role,
                (GetCurrentState() ? *GetCurrentState()->GetName() : TEXT("null")),
                (bWasPending ? 1 : 0),
                (UTOwner->GetPendingWeapon() ? 1 : 0));
        }
        UTOwner->SetPendingFire(FireModeNum, false);
    }

    if (NCFireDiagnostics::Enabled()) NCFireDiagnostics::Record(this, TEXT("STOP_APPLY"), FireModeNum, InFireEventIndex, 0,
        FString::Printf(TEXT("ownsLifetime=%d matchingState=%d"), bOwnsWeaponStateLifetime,
            FiringState.IsValidIndex(FireModeNum) && GetCurrentState() == FiringState[FireModeNum]), TEXT("fixed_stop"));
	if (!bOwnsWeaponStateLifetime)
	{
		TargetedCharacter = nullptr;
		UE_LOG(LogUTWeaponFix, Verbose,
			TEXT("[ServerStopFireFixed] Honored stale release; skipping old equip-lifetime state transition mode=%d event=%d state=%s"),
			FireModeNum, InFireEventIndex,
			GetCurrentState() ? *GetCurrentState()->GetName() : TEXT("null"));
		return;
	}

    // 3. Guard: only call EndFiringSequence if we're actually in the firing state
    // for this mode. Stock EndFiringSequence dispatches to CurrentState->EndFiringSequence(),
    // so calling it when in the wrong state would land on the wrong state object.
    if (FiringState.IsValidIndex(FireModeNum) && GetCurrentState() == FiringState[FireModeNum])
    {
        // Capture ownership before EndFiringSequence: an empty charged release can
        // transition immediately. Charged rockets own their load, burst, and refire
        // timers; the generic Stop cleanup below is only valid for ordinary firing
        // states. The state-local release latch handles the parallel stock Stop.
        UUTWeaponStateFiring* const FiringStateObj = Cast<UUTWeaponStateFiring>(FiringState[FireModeNum]);
        const bool bChargedRocketOwnsCompletion =
            Cast<UUTWeaponStateFiringChargedRocket_Transactional>(FiringStateObj) != nullptr;

        // Clean up firing effects and PendingFire immediately (not deferred).
        EndFiringSequence(FireModeNum);

        if (!bChargedRocketOwnsCompletion)
        {
            // Ordinary transactional states use the weapon-level deferred-active
            // transition, so their state refire timer would be a competing owner.
            if (FiringStateObj)
            {
                GetWorldTimerManager().ClearTimer(FiringStateObj->RefireCheckHandle);
            }

            // Only defer GotoActiveState — keeps an ordinary weapon in FiringState
            // during cooldown so PutDown() routes to its cooldown-aware override.
            const float TimeRemaining = NCClientFireTiming::Remaining(this, FireModeNum);

            if (TimeRemaining > 0.01f)
            {
                ScheduleDeferredActiveState(FireModeNum, TimeRemaining);
            }
            else
            {
                GotoActiveState();
            }
        }
    }

    TargetedCharacter = nullptr; // Clear Weapon's cached target
    if (UTOwner && UTOwner->Controller)
    {
        AUTPlayerController* PC = Cast<AUTPlayerController>(UTOwner->Controller);
        if (PC)
        {
            PC->LastShotTargetGuess = nullptr; // Clear Controller's cached target
        }
    }

}



void AUTWeaponFix::ClearDeferredActiveState()
{
    GetWorldTimerManager().ClearTimer(DeferredActiveStateHandle);
    DeferredActiveGenerations.Add(TWeakObjectPtr<AUTWeaponFix>(this), NextDeferredActiveGeneration++);
    if (NextDeferredActiveGeneration == 0) NextDeferredActiveGeneration = 1;
}

void AUTWeaponFix::ScheduleDeferredActiveState(uint8 FireModeNum, float Delay)
{
    ClearDeferredActiveState();
    const TWeakObjectPtr<AUTWeaponFix> WeakWeapon(this);
    const TWeakObjectPtr<AUTCharacter> ExpectedOwner(UTOwner);
    const TWeakObjectPtr<UUTWeaponState> ExpectedState(CurrentState);
    const uint64 Generation = DeferredActiveGenerations.FindChecked(WeakWeapon);
    GetWorldTimerManager().SetTimer(DeferredActiveStateHandle,
        FTimerDelegate::CreateLambda([WeakWeapon, ExpectedOwner, ExpectedState, Generation, FireModeNum]()
        {
            AUTWeaponFix* Weapon = WeakWeapon.Get();
            const uint64* CurrentGeneration = DeferredActiveGenerations.Find(WeakWeapon);
            if (!Weapon || !CurrentGeneration || *CurrentGeneration != Generation
                || Weapon->GetUTOwner() != ExpectedOwner.Get()
                || !ExpectedOwner.IsValid() || Weapon->GetCurrentState() != ExpectedState.Get()) return;
            Weapon->DeferredGotoActiveState(FireModeNum);
        }), Delay, false);
}

void AUTWeaponFix::DeferredGotoActiveState(uint8 FireModeNum)
{
	const bool bOwnsExpectedState = UTOwner != nullptr
		&& UTOwner->GetWeapon() == this
		&& FiringState.IsValidIndex(FireModeNum)
		&& FiringState[FireModeNum] != nullptr
		&& GetCurrentState() == FiringState[FireModeNum];

	if (RocketPrimaryDiagFor(this, FireModeNum))
	{
		UE_LOG(LogUTWeaponFix, Warning,
			TEXT("[RocketM1Diag] DEFERRED_ACTIVE_CALLBACK frame=%u t=%.4f role=%d net=%d mode=%d ownsExpected=%d state=%s expected=%s tracker=%d active0=%d pendingBefore0=%d retryRemain=%.4f lft0=%.4f"),
			(uint32)GFrameCounter, GetWorld() ? GetWorld()->GetTimeSeconds() : -1.f,
			(int32)Role, (int32)GetNetMode(), FireModeNum, bOwnsExpectedState ? 1 : 0,
			GetCurrentState() ? *GetCurrentState()->GetClass()->GetName() : TEXT("null"),
			FiringState.IsValidIndex(FireModeNum) && FiringState[FireModeNum]
				? *FiringState[FireModeNum]->GetClass()->GetName() : TEXT("null"),
			CurrentlyFiringMode, FireModeActiveState.IsValidIndex(0) ? FireModeActiveState[0] : 255,
			(UTOwner && UTOwner->IsPendingFire(0)) ? 1 : 0,
			GetWorldTimerManager().GetTimerRemaining(RetryFireHandle[0]),
			LastFireTime.IsValidIndex(0) ? LastFireTime[0] : -1.f);
	}

    // EndFiringSequence already ran in StopFire/ServerStopFireFixed — no need to call it again.
    // Only transition to ActiveState if we are actually still in a firing state.
    // If we are already unequipping or inactive, GotoActiveState would be wrong.
    UE_LOG(LogUTWeaponFix, Verbose, TEXT("[DeferredGotoActiveState] Mode %d: State=%s PendingFire[%d]=%d"),
        FireModeNum, GetCurrentState() ? *GetCurrentState()->GetName() : TEXT("null"),
        FireModeNum, (UTOwner && UTOwner->IsPendingFire(FireModeNum)) ? 1 : 0);

	// CRITICAL: Only transition if we're still in the firing state that SET this
    // timer. There is only ONE DeferredActiveStateHandle shared by both fire modes.
    // When alternating primary→secondary quickly, Mode 0's deferred can fire while
    // the weapon is in FiringState[1] (Mode 1), yanking it out mid-shot. This kills
    // the Mode 1 fire — the auth projectile may have spawned but the state machine
    // is corrupted, causing the server to miss subsequent fires for that mode.
    //
    // By checking FiringState[FireModeNum], stale deferreds from the OTHER mode
    // are harmlessly ignored.
	if (bOwnsExpectedState)
	{
		// Clear only while this callback still owns the current weapon/state. During
		// a real switch, ActiveState::BeginState calls PutDown before its auto-fire
		// check, so the physical held input belongs to the incoming weapon.
		if (UTOwner->GetPendingWeapon() == nullptr)
		{
			UTOwner->SetPendingFire(FireModeNum, false);
		}
		GotoActiveState();
    }
    else
    {
        UE_LOG(LogUTWeaponFix, Verbose, TEXT("[DeferredGotoActiveState] Mode %d: STALE — weapon in %s, expected %s. Ignoring."),
            FireModeNum,
            GetCurrentState() ? *GetCurrentState()->GetName() : TEXT("null"),
            FiringState.IsValidIndex(FireModeNum) && FiringState[FireModeNum] ? *FiringState[FireModeNum]->GetName() : TEXT("null"));
    }
}


bool AUTWeaponFix::ServerStopFireFixed_Validate(uint8 FireModeNum, int32 InFireEventIndex)
{
    return FireModeNum < GetNumFireModes() && InFireEventIndex >= 0;
}



void AUTWeaponFix::OnRep_FireModeState()
{
    // Handle fire mode state replication for non-owning clients
    for (int32 i = 0; i < FireModeActiveState.Num(); i++)
    {
        if (FireModeActiveState[i] == 0 && CurrentlyFiringMode == i)
        {
            CurrentlyFiringMode = 255;
        }
        else if (FireModeActiveState[i] == 1)
        {
            CurrentlyFiringMode = i;
        }
    }
}

void AUTWeaponFix::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
    Super::GetLifetimeReplicatedProps(OutLifetimeProps);

    DOREPLIFETIME(AUTWeaponFix, FireModeActiveState);
}





bool AUTWeaponFix::IsServerRateTargetHistoryValid(AUTCharacter* Target, float PredictionTime) const
{
    if (!FindServerRateDispatch(this) && !FindFireAnchor(this)) return true;
    int32 Older = INDEX_NONE, Newer = INDEX_NONE;
    return HasContinuousRenderHistory(Target, PredictionTime, PredictionTime, Older, Newer);
}

float AUTWeaponFix::GetHitValidationPredictionTime() const
{
	return GetPredictionTimeWithFudgeMs(GetConfiguredHitscanFudgeMs());
}

bool AUTWeaponFix::Is329FireProtocolReady() const
{
    if (Role != ROLE_Authority) return false;
    AController* Controller = UTOwner ? UTOwner->Controller : FireProtocolController.Get();
    if (Cast<AUTBot>(Controller)) return true;
    APlayerController* PC = Cast<APlayerController>(Controller);
    return PC && (PC->IsLocalController() || NCPlusVersionGate::IsProtocolConfirmed(PC));
}

float AUTWeaponFix::GetHitValidationRenderTime(float PresentationMs, bool& bTimingValid) const
{
    const float Presentation = FMath::Max(0.f, PresentationMs) * 0.001f;
    if (const FFireAnchorScope* Anchor = FindFireAnchor(this))
    {
        bTimingValid = true;
        return Anchor->Anchor->ObservedRTTMs * 0.0005f + Presentation + Anchor->Extra;
    }
    if (const FServerRateDispatchScope* Rate = FindServerRateDispatch(this))
    {
        bTimingValid = Rate->Context->bRateObservedRTTValid;
        return bTimingValid ? Rate->Context->RateObservedRTTMs * 0.0005f + Presentation + Rate->QueueAge : 0.f;
    }
    float RTT = 0.f;
    bTimingValid = GetServerObservedRTTMs(UTOwner ? Cast<AUTPlayerController>(UTOwner->Controller) : nullptr, RTT);
    return bTimingValid ? RTT * 0.0005f + Presentation : 0.f;
}

float AUTWeaponFix::GetPredictionTimeWithFudgeMs(float InFudgeMs) const
{
    if (const FFireAnchorScope* Anchor = FindFireAnchor(this))
    {
        // Frozen at admission. Extra includes queue residence exactly once.
        return Anchor->Anchor->BaseRewind + Anchor->Extra;
    }
    if (const FServerRateDispatchScope* Rate = FindServerRateDispatch(this))
    {
        // Compensate only server-measured queue residence; the client cannot
        // choose this epoch. Keep the existing total one-way rewind ceiling.
        return FMath::Clamp(Rate->Context->RatePredictionTime + Rate->QueueAge,
            0.f, FMath::Max(0.f, MaxRewindMs) * 0.0005f);
    }
    if (Role != ROLE_Authority || !UTOwner || !UTOwner->PlayerState)
    {
        return 0.0f;
    }

    APlayerState* PS = Cast<APlayerState>(UTOwner->PlayerState);
    if (!PS)
    {
        return 0.0f;
    }

	const AUTPlayerController* ShooterPC =
		Cast<AUTPlayerController>(UTOwner->Controller);
	const bool bRemoteHuman =
		ShooterPC != nullptr && !ShooterPC->IsLocalController();
	float ObservedRTTMs = bRemoteHuman
		? 0.f : UTOwner->PlayerState->ExactPing;
	if (bRemoteHuman)
	{
		// ExactPing is written by ServerUpdatePing from a client-supplied float.
		// Remote hit validation must use the server's ACK-derived RTT instead.
		// AvgLag starts at 9999, so use a zero base rewind until measured.
		// The separate fixed-rung claim time search may still probe +15/30/45ms.
		if (!GetServerObservedRTTMs(ShooterPC, ObservedRTTMs))
		{
			return 0.0f;
		}
	}

	// 2. Subtract the caller-selected full-RTT buffer before converting to
	// one-way time. Clamp negative cvar/property values rather than over-rewind.
	const float AdjustedPing = ObservedRTTMs - FMath::Max(0.f, InFudgeMs);

	// 3. Clamp (0 to Max Cap)
	float CappedPing = FMath::Clamp(AdjustedPing, 0.0f, MaxRewindMs);

	// 4. Convert to One-Way Seconds
	// (Ping / 2) / 1000  ==  Ping * 0.0005
	return CappedPing * 0.0005f;
}


void AUTWeaponFix::HitScanTrace(const FVector& StartLocation, const FVector& EndTrace, float TraceRadius, FHitResult& Hit, float PredictionTime)
{
    if (NCFrameShot::Trace && NCFrameShot::Debug() && IsDrawnViewRifle(this, CurrentFireMode))
    {
        // FlashLocation is observed after the shooter may have moved again.
        const FRotator Ray = (EndTrace - StartLocation).Rotation();
        UE_LOG(LogUTWeaponFix, Log, TEXT("[NCFrame] RAY weapon=%s server=%d mode=%d view=%d pitch=%.6f yaw=%.6f origin=%.3f,%.3f,%.3f"),
            *GetName(), int(Role == ROLE_Authority), int(CurrentFireMode), int(NCFrameShot::IsFrameTrace(this)),
            Ray.Pitch, Ray.Yaw, StartLocation.X, StartLocation.Y, StartLocation.Z);
    }
    // Override the prediction time parameter with hit validation time
    // This ensures we use split prediction's hit validation time (120ms)
    // instead of visual time (0ms) for server-side hit validation
    float ActualPredictionTime = GetHitValidationPredictionTime();

    // Call parent with corrected prediction time
    // Epic's GetRewindLocation() will be called with this value
    // NOTE: We cannot simply call Super::HitScanTrace because it doesn't support our custom padding logic.
    // We must reimplement the trace logic here.

    // A previous trace's demotion must never leak into this one (the sniper /
    // head-sphere fallbacks consult this flag after we return).
    bLastUnclaimedRenderDemoted = false;
    LastHitscanPaddedRadius = 0.f;

    // Claim-capable = a mode whose FIRED shots carry hit claims (exact-trace,
    // damaging, replication-tracked). Gates both the attribution telemetry and
    // the unclaimed render check. Deliberately excludes per-tick beam re-traces
    // (Link beam runs FireInstantHit every server tick for remote visuals and
    // would flood one line per tick) and spread/zoom modes.
    const bool bClaimCapableMode =
        bTrackHitScanReplication &&
        InstantHitInfo.IsValidIndex(CurrentFireMode) &&
        InstantHitInfo[CurrentFireMode].DamageType != nullptr &&
        InstantHitInfo[CurrentFireMode].ConeDotAngle <= 0.0f;

    // [HitAttrib] read-only per-shot attribution state; populated only when the
    // cvar is on, never feeds back into the validation result.
    const bool bHitAttrib = (Role == ROLE_Authority) && bClaimCapableMode &&
        (CVarHitAttribDebug.GetValueOnGameThread() > 0);
    float AttribClaimMissBy = BIG_NUMBER;   // claimed target's primary-trace distance beyond the UNPADDED radius
    float AttribClaimPad = 0.f;             // padding the claimed target was granted in the primary loop
    bool bAttribTimeSearchHit = false;
    float AttribTimeSearchRungMs = 0.f;
    float AttribTimeSearchMissBy = 0.f;

    ECollisionChannel TraceChannel = COLLISION_TRACE_WEAPONNOCHARACTER;
    FCollisionQueryParams QueryParams(GetClass()->GetFName(), true, UTOwner);
    AUTGameState* GS = GetWorld()->GetGameState<AUTGameState>();

    // Applicability is based on the mode's capabilities, not the mutable claim
    // cache. Link clears claims before every beam trace; Minigun cannot produce
    // one. A stale/unsolicited claim must never switch either mode back to raw
    // target history. Bots, standalone, and the listen host keep raw validation
    // because there is no remote rendered view to reconstruct.
    const AUTPlayerController* RenderAuthorityShooterPC =
        (UTOwner != nullptr) ? Cast<AUTPlayerController>(UTOwner->Controller) : nullptr;
    const bool bRenderAuthoritativeTargeting =
        !bClaimCapableMode && SupportsRenderCredit() &&
        CVarRenderCredit.GetValueOnGameThread() > 0 &&
        Role == ROLE_Authority && GetNetMode() != NM_Standalone &&
        UTOwner != nullptr && UTOwner->PlayerState != nullptr &&
        RenderAuthorityShooterPC != nullptr &&
        !RenderAuthorityShooterPC->IsLocalController();
    float RenderAuthorityRTTMs = 0.f;
    const FServerRateDispatchScope* RateDispatch = FindServerRateDispatch(this);
    const FFireAnchorScope* AnchorDispatch = FindFireAnchor(this);
    const bool bBoundedHistoricalShot = RateDispatch || AnchorDispatch;
    bool bRenderAuthorityTimingValid = false;
    const float RenderAuthorityExtraMs = bRenderAuthoritativeTargeting
        ? FMath::Max(0.f, CVarRenderCreditExtraMs.GetValueOnGameThread())
        : 0.f;
    const float QueuedRenderTime = bRenderAuthoritativeTargeting
        ? GetHitValidationRenderTime(RenderAuthorityExtraMs, bRenderAuthorityTimingValid) : 0.f;
    const float RenderAuthoritativeMs = QueuedRenderTime * 1000.f;
    if (AnchorDispatch) RenderAuthorityRTTMs = AnchorDispatch->Anchor->ObservedRTTMs;
    else if (RateDispatch) RenderAuthorityRTTMs = RateDispatch->Context->RateObservedRTTMs;
    else GetServerObservedRTTMs(RenderAuthorityShooterPC, RenderAuthorityRTTMs);
    const float RenderAuthoritativeTime = bRenderAuthoritativeTargeting
        ? FMath::Clamp(QueuedRenderTime, 0.f, 0.25f)
        : 0.f;
    const float RenderAuthoritativeSlack = bRenderAuthoritativeTargeting
        ? FMath::Max(0.f, CVarRenderCreditSlack.GetValueOnGameThread())
        : 0.f;
    const float TargetSampleTime = bRenderAuthoritativeTargeting
        ? RenderAuthoritativeTime : ActualPredictionTime;
    const bool bRenderAuthorityDebug = bRenderAuthoritativeTargeting &&
        CVarHitAttribDebug.GetValueOnGameThread() > 0;

    // Perform the initial trace against world geometry. Weapon attachments are
    // client-only cosmetics (AUTCharacter never spawns them on a dedicated
    // server), so a Blueprint that leaves Mesh3P on BlockAll must not shorten
    // the client's ray or manufacture a client-only impact/claim/hitsound.
    // Retracing is intentionally bounded and happens only when an attachment is
    // actually the nearest blocker; normal shots still issue exactly one query.
    constexpr int32 MaxCosmeticAttachmentSkips = 16;
    int32 CosmeticAttachmentSkips = 0;
    for (;;)
    {
        const bool bWorldHit = (TraceRadius <= 0.0f)
            ? GetWorld()->LineTraceSingleByChannel(
                Hit, StartLocation, EndTrace, TraceChannel, QueryParams)
            : GetWorld()->SweepSingleByChannel(
                Hit, StartLocation, EndTrace, FQuat::Identity, TraceChannel,
                FCollisionShape::MakeSphere(TraceRadius), QueryParams);

        if (!bWorldHit || !Hit.bBlockingHit)
        {
            Hit.Location = EndTrace;
            break;
        }

        AUTWeaponAttachment* CosmeticAttachment = Cast<AUTWeaponAttachment>(Hit.GetActor());
        if (CosmeticAttachment == nullptr ||
            CosmeticAttachmentSkips >= MaxCosmeticAttachmentSkips)
        {
            break;
        }

        QueryParams.AddIgnoredActor(CosmeticAttachment);
        ++CosmeticAttachmentSkips;
    }


    // Now check against pawns
    AUTCharacter* BestTarget = NULL;
    FVector BestPoint(0.f);
    FVector BestCapsulePoint(0.f);
    float BestCollisionRadius = 0.f;
    float BestTargetEntryDistance = BIG_NUMBER;
    FVector UnverifiableBlockHitLocation(0.f);
    float UnverifiableBlockEntryDistance = BIG_NUMBER;

    const FVector PawnTraceVector = Hit.Location - StartLocation;
    const float PawnTraceLength = PawnTraceVector.Size();
    const FVector PawnTraceDirection = PawnTraceLength > KINDA_SMALL_NUMBER
        ? PawnTraceVector / PawnTraceLength
        : (EndTrace - StartLocation).GetSafeNormal();
    // Exact first entry of this finite ray segment into a vertical capsule.
    // The capsule is the union of its finite cylinder and endpoint spheres;
    // expanding Radius by the trace radius is the exact sphere-sweep Minkowski
    // sum. This avoids the closest-point/back-distance approximation, which is
    // late for rays angled along the capsule axis.
    auto RayCapsuleEntryDistance = [&](const FVector& CapsuleCenter,
        float AxisHalfLength, float CombinedRadius, float& OutEntryDistance, float Range)
    {
        OutEntryDistance = BIG_NUMBER;
        AxisHalfLength = FMath::Max(0.f, AxisHalfLength);
        CombinedRadius = FMath::Max(0.f, CombinedRadius);
        if (CombinedRadius <= 0.f)
        {
            return false;
        }

        FVector ClosestAxisPoint = CapsuleCenter;
        ClosestAxisPoint.Z += FMath::Clamp(
            StartLocation.Z - CapsuleCenter.Z, -AxisHalfLength, AxisHalfLength);
        if (FVector::DistSquared(StartLocation, ClosestAxisPoint) <
            FMath::Square(CombinedRadius))
        {
            OutEntryDistance = 0.f;
            return true;
        }
        if (Range <= KINDA_SMALL_NUMBER)
        {
            return false;
        }

        auto ConsiderEntry = [&](float EntryDistance)
        {
            if (EntryDistance >= 0.f && EntryDistance <= Range)
            {
                OutEntryDistance = FMath::Min(OutEntryDistance, EntryDistance);
            }
        };

        const FVector Offset = StartLocation - CapsuleCenter;
        const float CylinderA = FMath::Square(PawnTraceDirection.X) +
            FMath::Square(PawnTraceDirection.Y);
        if (AxisHalfLength > 0.f && CylinderA > SMALL_NUMBER)
        {
            const float CylinderHalfB = Offset.X * PawnTraceDirection.X +
                Offset.Y * PawnTraceDirection.Y;
            const float CylinderC = FMath::Square(Offset.X) +
                FMath::Square(Offset.Y) - FMath::Square(CombinedRadius);
            const float CylinderDisc = FMath::Square(CylinderHalfB) -
                CylinderA * CylinderC;
            if (CylinderDisc >= 0.f)
            {
                const float Root = FMath::Sqrt(CylinderDisc);
                const float Entries[2] = {
                    (-CylinderHalfB - Root) / CylinderA,
                    (-CylinderHalfB + Root) / CylinderA
                };
                for (int32 EntryIndex = 0; EntryIndex < 2; ++EntryIndex)
                {
                    const float EntryDistance = Entries[EntryIndex];
                    const float EntryZ = Offset.Z +
                        PawnTraceDirection.Z * EntryDistance;
                    if (FMath::Abs(EntryZ) <= AxisHalfLength)
                    {
                        ConsiderEntry(EntryDistance);
                    }
                }
            }
        }

        auto TestEndSphere = [&](const FVector& SphereCenter)
        {
            const FVector SphereOffset = StartLocation - SphereCenter;
            const float SphereHalfB = FVector::DotProduct(
                SphereOffset, PawnTraceDirection);
            const float SphereC = SphereOffset.SizeSquared() -
                FMath::Square(CombinedRadius);
            const float SphereDisc = FMath::Square(SphereHalfB) - SphereC;
            if (SphereDisc >= 0.f)
            {
                const float Root = FMath::Sqrt(SphereDisc);
                ConsiderEntry(-SphereHalfB - Root);
                ConsiderEntry(-SphereHalfB + Root);
            }
        };
        TestEndSphere(CapsuleCenter + FVector(0.f, 0.f, AxisHalfLength));
        if (AxisHalfLength > 0.f)
        {
            TestEndSphere(CapsuleCenter - FVector(0.f, 0.f, AxisHalfLength));
        }

        return OutEntryDistance < BIG_NUMBER;
    };

    // Stock UT does one extra visibility check only when client-claim padding,
    // rather than the real capsule, rescued the hit. A padded envelope can
    // overlap the shot ray around a wall corner even though no unobstructed
    // segment reaches the target's physical capsule. Use a separate hit result
    // here: stock writes this query into the main Hit, but retaining the
    // original world endpoint keeps later pawn ordering deterministic when an
    // outside-hit candidate is rejected.
    auto HasClearPathToCapsuleSurface = [&](const FVector& ClosestPoint,
        const FVector& ClosestCapsulePoint, float CapsuleRadius)
    {
        const FVector SurfaceDirection =
            (ClosestPoint - ClosestCapsulePoint).GetSafeNormal();
        if (CapsuleRadius <= 0.f || SurfaceDirection.IsNearlyZero())
        {
            return false;
        }

        const FVector PointToCheck = ClosestCapsulePoint +
            CapsuleRadius * SurfaceDirection;
        FHitResult OutsideHit;
        return !GetWorld()->LineTraceSingleByChannel(OutsideHit,
            StartLocation, PointToCheck, TraceChannel, QueryParams);
    };

	// Hitscan-only posture reconstruction. Stock SavedPositions has no capsule
	// shape, so use ATeamArenaCharacter's parallel server history when it has a
	// real non-teleport bracket. Other validation families keep their established
	// shared posture policy.
	auto ApplyHitscanSlidePosture = [&](const AUTCharacter* Target,
		float RewindTime, FVector& InOutLocation, float& InOutHalfHeight)
	{
		const ATeamArenaCharacter* const TeamTarget =
			Cast<ATeamArenaCharacter>(Target);
		if (TeamTarget != nullptr)
		{
			float HistoricalHalfHeight = InOutHalfHeight;
			bool bHistoricalSlide = false;
			float HistoricalSlideElapsed = 0.f;
			if (TeamTarget->GetRewindCapsulePosture(RewindTime,
				HistoricalHalfHeight, bHistoricalSlide,
				HistoricalSlideElapsed))
			{
				const bool bLiveSlide = Target->UTCharacterMovement != nullptr &&
					Target->UTCharacterMovement->bIsFloorSliding;
				if (bHistoricalSlide || bLiveSlide)
				{
					// The historical centre and height now describe the same capsule.
					InOutHalfHeight = HistoricalHalfHeight;
				}
				if (!bHistoricalSlide)
				{
					return;
				}

				const float GraceSeconds = FMath::Max(0.f,
					CVarSlideGraceMs.GetValueOnGameThread() * 0.001f);
				if (GraceSeconds > 0.f && HistoricalSlideElapsed < GraceSeconds)
				{
					const ACharacter* const DefaultChar =
						Target->GetClass()->GetDefaultObject<ACharacter>();
					const float StandingHalfHeight =
						(DefaultChar != nullptr && DefaultChar->GetCapsuleComponent() != nullptr)
						? DefaultChar->GetCapsuleComponent()->GetScaledCapsuleHalfHeight()
						: InOutHalfHeight;
					if (StandingHalfHeight > InOutHalfHeight)
					{
						InOutLocation.Z += StandingHalfHeight - InOutHalfHeight;
						InOutHalfHeight = StandingHalfHeight;
					}
				}
				else
				{
					InOutLocation.Z = InOutLocation.Z - InOutHalfHeight +
						Target->SlideTargetHeight;
					InOutHalfHeight = Target->SlideTargetHeight;
				}
				return;
			}
		}

		ApplySlidePostureForValidation(Target, RewindTime,
			InOutLocation, InOutHalfHeight);
	};

    // If a live pawn lacks trustworthy render history, it cannot be
    // damaged in render-authoritative mode. Its known capsule positions must
    // still conservatively occlude the trace; otherwise "fail closed" for the
    // first target could become a hit on a pawn/projectile behind it.
    auto RecordUnverifiableBlocker = [&](AUTCharacter* Target,
        const FVector& CandidateLocation, float CandidateTime)
    {
        FVector BlockerLocation = CandidateLocation;
        float BlockerHeight = Target->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
        ApplyHitscanSlidePosture(Target, CandidateTime, BlockerLocation, BlockerHeight);
        const float BlockerRadius = Target->GetCapsuleComponent()->GetScaledCapsuleRadius();
        const float AxisHalfLength = FMath::Max(0.f, BlockerHeight - BlockerRadius);
        const float EffectiveRadius = FMath::Min(BlockerRadius, BlockerHeight);
        const float CombinedRadius = EffectiveRadius + TraceRadius +
            RenderAuthoritativeSlack;
        float EntryDistance = BIG_NUMBER;
        if (RayCapsuleEntryDistance(BlockerLocation, AxisHalfLength,
            CombinedRadius, EntryDistance, PawnTraceLength))
        {
            if (EntryDistance < UnverifiableBlockEntryDistance)
            {
                UnverifiableBlockEntryDistance = EntryDistance;
                UnverifiableBlockHitLocation = StartLocation +
                    PawnTraceDirection * EntryDistance;
            }
        }
    };

    auto* SixScope=NCFrameShot::Trace;
    const bool SixShot=Role==ROLE_Authority && SixScope && SixScope->Weapon==this &&
        SixScope->Decision && !SixScope->bLogged && bClaimCapableMode && !bBoundedHistoricalShot &&
        SixScope->Mode==CurrentFireMode && NCB6::Enabled();
    if(SixShot)
    {
        SixScope->Six.Why=NCB6::Prepare(*SixScope,UTOwner,ReceivedHitScanHitChar,bTeammatesBlockHitscan,
            GS,RenderAuthorityRTTMs*.001f,StartLocation,Hit.Location,TraceRadius);
        SixScope->Six.Pad=NCB6::ClaimedBodyPad(RenderAuthorityRTTMs,CVarHitscanSearchPadding.GetValueOnGameThread());
    }
    const bool bSix=SixShot && SixScope->Six.bUse;
    for (FConstPawnIterator Iterator = GetWorld()->GetPawnIterator(); Iterator; ++Iterator)
    {
        AUTCharacter* Target = Cast<AUTCharacter>(*Iterator);
        if (Target != UTOwner && IsLiveHitscanTarget(Target))
        {

            // Standard logic: Teammate checks, etc.
            if (bTeammatesBlockHitscan || !GS || !GS->OnSameTeam(UTOwner, Target))
            {
                if (bSix && SixScope->Six.Excludes(Target)) continue;
                FVector LiftCenter;
                const bool bLiftSample=Role==ROLE_Authority &&
                    NCFrameLiftSample(this,Target,TargetSampleTime,LiftCenter);
                if (bRenderAuthoritativeTargeting || bBoundedHistoricalShot)
                {
                    int32 RenderOlderIndex = INDEX_NONE;
                    int32 RenderNewerIndex = INDEX_NONE;
                    const bool bHasContinuousRenderHistory = HasContinuousRenderHistory(
                        Target, TargetSampleTime, ActualPredictionTime,
                        RenderOlderIndex, RenderNewerIndex);
                    if ((bRenderAuthoritativeTargeting && !bRenderAuthorityTimingValid) ||
                        (!bHasContinuousRenderHistory && !bLiftSample))
                    {
                        RecordUnverifiableBlocker(Target, Target->GetActorLocation(), 0.f);

                        // If the requested render epoch straddles a teleport,
                        // GetRewindLocation() may interpolate across it. Treat
                        // both real bracket endpoints as non-damageable
                        // blockers so a farther pawn cannot be hit through the
                        // target's unverifiable rendered position.
                        const float Now = GetWorld()->GetTimeSeconds();
                        if (Target->SavedPositions.IsValidIndex(RenderOlderIndex))
                        {
                            RecordUnverifiableBlocker(Target,
                                Target->SavedPositions[RenderOlderIndex].Position,
                                FMath::Max(0.f, Now - Target->SavedPositions[RenderOlderIndex].Time));
                        }
                        if (Target->SavedPositions.IsValidIndex(RenderNewerIndex))
                        {
                            RecordUnverifiableBlocker(Target,
                                Target->SavedPositions[RenderNewerIndex].Position,
                                FMath::Max(0.f, Now - Target->SavedPositions[RenderNewerIndex].Time));
                        }
                        continue;
                    }
                }

                float ExtraHitPadding = 0.f;

                // Only apply padding if the client explicitly claimed THIS target.
                // If client missed (ReceivedHitScanHitChar is null), this block is skipped (Padding = 0).
                if (bClaimCapableMode && Target == ReceivedHitScanHitChar)
                {
                    // Check velocity to decide WHICH padding to use
                    bool bIsMoving = !Target->GetVelocity().IsNearlyZero(1.0f);
					//ExtraHitPadding = bIsMoving ? HitScanPadding : HitScanPaddingStationary;
					if (bIsMoving)
					{
						// Server-live claimed-target primary allowance. Keep this
						// independent from the fallback-rung allowance so each can
						// be canaried and rolled back without rebuilding.
						ExtraHitPadding = FMath::Clamp(
							CVarHitscanPrimaryPadding.GetValueOnGameThread(), 0.0f, 100.0f);
				
					}
					else
					{
						// Stationary targets don't need velocity compensation
                        ExtraHitPadding = HitScanPaddingStationary;
					}
                }
                else if (bRenderAuthoritativeTargeting)
                {
                    ExtraHitPadding = RenderAuthoritativeSlack;
                }

                // Stock-style modes sample raw validation history. Opted-in
                // claimless modes substitute the one estimated render-time
                // sample here, so there is no raw OR render acceptance union.
                FVector TargetLocation = bLiftSample ? LiftCenter : ((TargetSampleTime > 0.f) && (Role == ROLE_Authority))
                    ? Target->GetRewindLocation(TargetSampleTime)
                    : Target->GetActorLocation();

                if (bRenderAuthoritativeTargeting)
                {
                    const FVector ValidationLocation = (ActualPredictionTime > 0.f)
                        ? Target->GetRewindLocation(ActualPredictionTime)
                        : Target->GetActorLocation();
                    if (FVector::DistSquared(ValidationLocation, TargetLocation) >
                        FMath::Square(600.f))
                    {
                        RecordUnverifiableBlocker(Target, Target->GetActorLocation(), 0.f);
                        RecordUnverifiableBlocker(Target, TargetLocation,
                            RenderAuthoritativeTime);
                        continue;
                    }
                }

                // now see if trace would hit the capsule
                float CollisionHeight = Target->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
                float FrameRadius = 0.f;
                const bool bVisualClaim = Role < ROLE_Authority && NCFrameShot::IsFrameTrace(this);
                if (bVisualClaim)
                {
                    if (!NCFrameShot::ApplyBody(Target,TargetLocation,FrameRadius,CollisionHeight))
                    {
                        NCFrameShot::Trace->bIncomplete = true;
                        continue;
                    }
                    ++NCFrameShot::Trace->BodiesRead;
                    ExtraHitPadding = 0.f;
                }
                if (bSix)
                {
                    // Every non-excluded pawn must still have a resolved body. Historical
                    // height already includes slide adjustment exactly once.
                    const auto* Shape=SixScope->Six.Find(Target);
                    if(!Shape) { SixScope->bIncomplete=true; continue; }
                    TargetLocation=Shape->Center;
                    CollisionHeight=Shape->Height;
                    FrameRadius=Shape->Radius;
                    ExtraHitPadding=(Target==ReceivedHitScanHitChar)?SixScope->Six.Pad:0.f;
                }
                else ApplyHitscanSlidePosture(Target,
                    ((TargetSampleTime > 0.f) && (Role == ROLE_Authority)) ? TargetSampleTime : 0.f,
                    TargetLocation, CollisionHeight);
                float CollisionRadius = (bVisualClaim || bSix) ? FrameRadius : Target->GetCapsuleComponent()->GetScaledCapsuleRadius();
                const float TargetEffectiveRadius =
                    FMath::Min(CollisionRadius, CollisionHeight);

                bool bCheckOutsideHit = false;
                bool bHitTarget = false;
                FVector ClosestPoint(0.f);
                FVector ClosestCapsulePoint = TargetLocation;
                if (CollisionRadius >= CollisionHeight)
                {
                    ClosestPoint = FMath::ClosestPointOnSegment(TargetLocation, StartLocation, Hit.Location);
                    const float DistanceSq =
                        (ClosestPoint - TargetLocation).SizeSquared();
                    const float UnpaddedRadius = TargetEffectiveRadius + TraceRadius;
                    bHitTarget = DistanceSq < FMath::Square(UnpaddedRadius);
                    if (!bHitTarget && ExtraHitPadding > 0.f)
                    {
                        bHitTarget = DistanceSq <
                            FMath::Square(UnpaddedRadius + ExtraHitPadding);
                        bCheckOutsideHit = bHitTarget;
                    }
                }
                else
                {
                    FVector CapsuleSegment = FVector(0.f, 0.f, CollisionHeight - CollisionRadius);
                    FMath::SegmentDistToSegmentSafe(StartLocation, Hit.Location, TargetLocation - CapsuleSegment, TargetLocation + CapsuleSegment, ClosestPoint, ClosestCapsulePoint);
                    const float DistanceSq =
                        (ClosestPoint - ClosestCapsulePoint).SizeSquared();
                    const float UnpaddedRadius = TargetEffectiveRadius + TraceRadius;
                    bHitTarget = DistanceSq < FMath::Square(UnpaddedRadius);
                    if (!bHitTarget && ExtraHitPadding > 0.f)
                    {
                        bHitTarget = DistanceSq <
                            FMath::Square(UnpaddedRadius + ExtraHitPadding);
                        bCheckOutsideHit = bHitTarget;
                    }
                }

                if (bCheckOutsideHit)
                {
                    bHitTarget = HasClearPathToCapsuleSurface(ClosestPoint,
                        ClosestCapsulePoint, TargetEffectiveRadius);
                }

                // [HitAttrib] how far outside the bare rewound capsule the claimed
                // target sat: <=0 means the unpadded rewind trace alone hits it,
                // >0 means only the claim padding (if any) can rescue it.
                if (bHitAttrib && Target == ReceivedHitScanHitChar)
                {
                    const bool bSphereBranch = (CollisionRadius >= CollisionHeight);
                    const float AttribDist = bSphereBranch
                        ? FVector::Dist(ClosestPoint, TargetLocation)
                        : FVector::Dist(ClosestPoint, ClosestCapsulePoint);
                    const float AttribUnpaddedRadius = (bSphereBranch ? CollisionHeight : CollisionRadius) + TraceRadius;
                    AttribClaimMissBy = AttribDist - AttribUnpaddedRadius;
                    AttribClaimPad = ExtraHitPadding;
                }

                const float TargetAxisHalfLength =
                    FMath::Max(0.f, CollisionHeight - CollisionRadius);
                const float TargetSelectionRadius = TargetEffectiveRadius +
                    TraceRadius + ExtraHitPadding;
                float CandidateEntryDistance = BIG_NUMBER;
                const bool bHasCandidateEntry = (bVisualClaim || bSix || bRenderAuthoritativeTargeting || bBoundedHistoricalShot) &&
                    bHitTarget &&
                    RayCapsuleEntryDistance(TargetLocation, TargetAxisHalfLength,
                        TargetSelectionRadius, CandidateEntryDistance, PawnTraceLength);

                // Raw/claim-capable behavior retains its established closest-
                // axis ordering. Render-authoritative mode uses true capsule
                // entry ordering so different postures/radii cannot let a
                // farther surface beat a nearer one.
                const bool bShouldSelectTarget = bHitTarget &&
                    ((bVisualClaim || bSix || bRenderAuthoritativeTargeting || bBoundedHistoricalShot)
                        ? (bHasCandidateEntry && CandidateEntryDistance < BestTargetEntryDistance &&
                           ((!bVisualClaim && !bSix) || !Hit.bBlockingHit || CandidateEntryDistance < PawnTraceLength))
                        : (!BestTarget || ((ClosestPoint - StartLocation).SizeSquared() <
                            (BestPoint - StartLocation).SizeSquared())));
                if (bShouldSelectTarget)
                {
                    BestTarget = Target;
                    BestPoint = ClosestPoint;
                    BestCapsulePoint = ClosestCapsulePoint;
                    BestCollisionRadius = TargetEffectiveRadius;
                    BestTargetEntryDistance = CandidateEntryDistance;
                    // Cache the total padded radius for ServerShield hitplot normalization
                    LastHitscanPaddedRadius = TargetEffectiveRadius +
                        TraceRadius + ExtraHitPadding;
                }
            }
        }
        // --- FIX END ---
    }

    const float WorldHitDistance = (Hit.Location - StartLocation).Size();
    if ((bRenderAuthoritativeTargeting || bBoundedHistoricalShot) &&
        UnverifiableBlockEntryDistance <= BestTargetEntryDistance &&
        UnverifiableBlockEntryDistance < WorldHitDistance)
    {
        if (bRenderAuthorityDebug)
        {
            UE_LOG(LogUTWeaponFix, Verbose,
                TEXT("[RenderAuthority] fail-closed at unverifiable pawn history; rejected=%s"),
                BestTarget != nullptr ? *BestTarget->GetName() : TEXT("none"));
        }

        // Stop the full trace at this non-damageable endpoint. Merely clearing
        // BestTarget would expose the original world/projectile hit behind the
        // pawn, allowing damage or a beam visual to pass through history that
        // the server has explicitly deemed unverifiable.
        Hit = FHitResult(StartLocation, EndTrace);
        Hit.Location = UnverifiableBlockHitLocation;
        Hit.ImpactPoint = Hit.Location;
        Hit.Normal = -PawnTraceDirection;
        Hit.ImpactNormal = Hit.Normal;
        Hit.bBlockingHit = true;
        Hit.Time = (EndTrace - StartLocation).IsNearlyZero()
            ? 0.f
            : UnverifiableBlockEntryDistance / (EndTrace - StartLocation).Size();
        BestTarget = nullptr;
        BestPoint = FVector::ZeroVector;
        BestCapsulePoint = FVector::ZeroVector;
        BestCollisionRadius = 0.f;
        LastHitscanPaddedRadius = 0.f;
    }

	// ---- RESCUE LEAD GATE state (see cvar block; emitted on [HitAttrib]) ----
	bool bRescueLeadApplicable = false;          // remote-human claimed shot, gate or telemetry on
	bool bRescueLeadTimingValid = false;         // ACK RTT measured; render epoch trustworthy
	bool bRescueLeadSearchBlockedNoTiming = false; // enforce + no timing: whole search skipped
	bool bRescueLeadAcceptedValid = false;       // an accepted rung was lead-evaluated
	float RescueLeadAcceptedUU = 0.f;            // credited lead of the ACCEPTED rung
	int32 RescueLeadRungsSkipped = 0;            // enforce: geometrically-hitting rungs denied on lead
	bool bRescueLeadRayValid = false;            // ray-vs-render telemetry computed with a usable motion dir
	float RescueLeadRayAheadUU = 0.f;            // signed: shot ray ahead of render capsule along historical motion
	float RescueLeadRenderMissUU = 0.f;          // ray miss distance vs render-epoch capsule (unsigned-published)
	float RescueLeadHistDMag = 0.f;              // |validation - render| sample displacement (motion window)
	float RescueLeadCapApplied = 0.f;            // cap in force when evaluated (for the emit)

	// ============================================================
	// NEWNET-STYLE BIDIRECTIONAL TIME SEARCH
	// If client claimed a hit but we didn't find it, search through time
	// ============================================================
	// Mirror the main-loop team guard (~line 1896): never run the time-search for a CLIENT-NAMED teammate when
    int32 RateClaimOlder = INDEX_NONE, RateClaimNewer = INDEX_NONE;
	// teammates don't block hitscan. ReceivedHitScanHitChar is fully client-controlled, so without this a client
	// could name a teammate to force a near-graze body hit (FF-gated at damage, but it shouldn't be considered).
	if (!bSix && bClaimCapableMode && Role == ROLE_Authority &&
        (!bBoundedHistoricalShot || HasContinuousRenderHistory(ReceivedHitScanHitChar,
            ActualPredictionTime + 0.045f, ActualPredictionTime, RateClaimOlder, RateClaimNewer)) &&
		IsLiveHitscanTarget(ReceivedHitScanHitChar) &&
		BestTarget != ReceivedHitScanHitChar &&
		(bTeammatesBlockHitscan || !GS || !GS->OnSameTeam(UTOwner, ReceivedHitScanHitChar)))
	{
		AUTCharacter* ClaimedTarget = ReceivedHitScanHitChar;

		float CapRadius = ClaimedTarget->GetCapsuleComponent()->GetScaledCapsuleRadius();
		float CapHeight = ClaimedTarget->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();

		// RESCUE LEAD GATE (shadow/enforce — see cvar block). The gate judges
		// the capsule position each ACCEPTED RUNG credits, measured from the
		// render-epoch estimate along the target's HISTORICAL motion between
		// the two epochs (render->validation displacement direction — never
		// instantaneous velocity, which zeroes on stops/reversals and points
		// the wrong way on curves). The render sample and motion direction are
		// rung-independent and cached here; the per-rung credited lead differs
		// by the rung offset and is evaluated inside the acceptance branch, so
		// a deep positive rung (crediting a position CLOSER to what was
		// rendered) can pass where a shallow/negative rung is denied. Only
		// remote humans reach this block (ReceivedHitScanHitChar is set solely
		// by the client fire RPC); a claimed shot whose controller cannot be
		// resolved to a remote AUTPlayerController is treated as timing-
		// unavailable, and enforce mode fails closed like the unclaimed render
		// check. Ray-vs-render telemetry (signed along-motion offset + miss
		// distance) is computed once for the [HitAttrib] line so the shadow
		// corpus can separate rendered-body aim from leading aim before
		// enforcement is trusted.
		const int32 RescueLeadGate = CVarHitscanRescueLeadGate.GetValueOnGameThread();
		AController* const RescueRawController = UTOwner ? UTOwner->Controller : nullptr;
		const AUTPlayerController* RescueShooterPC = Cast<AUTPlayerController>(RescueRawController);
		FVector RescueRenderPos = FVector::ZeroVector;
		FVector RescueLeadHistDir = FVector::ZeroVector;
		bool bRescueLeadHistDirValid = false;
		bool bRescueLeadGateActive = false;   // enforce mode with usable timing
		if ((bHitAttrib || RescueLeadGate > 0) &&
			!(RescueRawController != nullptr && RescueRawController->IsLocalController()))
		{
			bRescueLeadApplicable = true;
			RescueLeadCapApplied = FMath::Max(0.f, CVarHitscanMaxRescueLeadUU.GetValueOnGameThread());
            bool bRescueTiming = false;
            const float RescueTime = GetHitValidationRenderTime(CVarHitAttribRenderExtraMs.GetValueOnGameThread(), bRescueTiming);
			if (RescueShooterPC != nullptr && bRescueTiming)
			{
				bRescueLeadTimingValid = true;
                const float RescueRenderT = FMath::Clamp(RescueTime, 0.f, 0.25f);
				const FVector RescueValPos = (ActualPredictionTime > 0.f)
					? ClaimedTarget->GetRewindLocation(ActualPredictionTime)
					: ClaimedTarget->GetActorLocation();
				RescueRenderPos = (RescueRenderT > 0.f)
					? ClaimedTarget->GetRewindLocation(RescueRenderT)
					: ClaimedTarget->GetActorLocation();
				const FVector HistDelta = RescueValPos - RescueRenderPos;
				RescueLeadHistDMag = HistDelta.Size();
				// Under ~2uu of window motion there is no meaningful direction;
				// fall back to unsigned distance-from-render for the rung lead
				// (conservative: a teleport-corrupted sample reads huge and is
				// visible in the shadow corpus rather than silently passing).
				bRescueLeadHistDirValid = RescueLeadHistDMag >= 2.0f;
				if (bRescueLeadHistDirValid)
				{
					RescueLeadHistDir = HistDelta / RescueLeadHistDMag;
				}
				bRescueLeadGateActive = (RescueLeadGate > 0);

				// Ray-vs-render telemetry (rung-independent): where did the shot
				// ray actually pass relative to the capsule the shooter was
				// estimated to have SEEN. Standing posture; the slide-adjusted
				// posture at render time is not reconstructable from position
				// history alone and this is telemetry, not the gate quantity.
				FVector RenderRayPoint(0.f), RenderCapPoint(RescueRenderPos);
				float RenderEffRadius;
				if (CapRadius >= CapHeight)
				{
					RenderRayPoint = FMath::ClosestPointOnSegment(RescueRenderPos, StartLocation, Hit.Location);
					RenderEffRadius = CapHeight;
				}
				else
				{
					const FVector RenderSeg(0.f, 0.f, CapHeight - CapRadius);
					FMath::SegmentDistToSegmentSafe(StartLocation, Hit.Location,
						RescueRenderPos - RenderSeg, RescueRenderPos + RenderSeg,
						RenderRayPoint, RenderCapPoint);
					RenderEffRadius = CapRadius;
				}
				RescueLeadRenderMissUU = FVector::Dist(RenderRayPoint, RenderCapPoint)
					- (RenderEffRadius + TraceRadius);
				if (bRescueLeadHistDirValid)
				{
					RescueLeadRayAheadUU = FVector::DotProduct(
						RenderRayPoint - RenderCapPoint, RescueLeadHistDir);
					bRescueLeadRayValid = true;
				}
			}
			else if (RescueLeadGate > 0)
			{
				// No trustworthy render epoch (unmeasured RTT, or a claimed shot
				// with a null/non-UT controller). Enforce fails closed; shadow
				// runs untouched and the emit reports no-timing — NEVER counted
				// as a measured over-cap rescue.
				bRescueLeadSearchBlockedNoTiming = true;
				UE_LOG(LogUTWeaponFix, Verbose,
					TEXT("[RescueLeadGate] BLOCKED-NO-TIMING %s -> %s: no server RTT measurement — time search skipped"),
					*GetName(), *ClaimedTarget->GetName());
			}
		}

		const float SearchStep = 0.015f;
		const float BaseMaxSearchOffset =
			FMath::Max(0.f, GetHitscanTimeSearchWindow());
		TArray<float, TInlineAllocator<8>> SearchOffsets;
		for (float Offset = SearchStep;
			Offset <= BaseMaxSearchOffset + KINDA_SMALL_NUMBER;
			Offset += SearchStep)
		{
			SearchOffsets.Add(Offset);
			SearchOffsets.Add(-Offset);
		}

		// The ordinary ±45ms search remains unchanged. One older-history outer
		// sample is appended only when server-owned posture history proves that exact
		// credited epoch was a floor slide. Requiring an ACK RTT keeps the extra
		// allowance unavailable until the server has a trustworthy timing anchor.
		const float SlideSearchExtra = FMath::Clamp(
			CVarHitscanSlideSearchExtraMs.GetValueOnGameThread(), 0.f, 15.f) * 0.001f;
		const ATeamArenaCharacter* const SlideHistoryTarget =
			Cast<ATeamArenaCharacter>(ClaimedTarget);
		float SlideSearchRTTMs = 0.f;
		if (SlideSearchExtra > KINDA_SMALL_NUMBER && SlideHistoryTarget != nullptr &&
			GetServerObservedRTTMs(RescueShooterPC, SlideSearchRTTMs))
		{
			const float OuterOffset = BaseMaxSearchOffset + SlideSearchExtra;
			const float OuterRewindTime = ActualPredictionTime + OuterOffset;
			float HistoricalHalfHeight = 0.f;
			bool bHistoricalSlide = false;
			float HistoricalSlideElapsed = 0.f;
			if (OuterRewindTime > 0.f && OuterRewindTime < 0.25f &&
				SlideHistoryTarget->GetRewindCapsulePosture(OuterRewindTime,
					HistoricalHalfHeight, bHistoricalSlide,
					HistoricalSlideElapsed) && bHistoricalSlide)
			{
				SearchOffsets.Add(OuterOffset);
			}
		}

		for (int32 SearchIndex = 0;
			!bRescueLeadSearchBlockedNoTiming && SearchIndex < SearchOffsets.Num();
			++SearchIndex)
		{
			const float SearchOffset = SearchOffsets[SearchIndex];
			const bool bSlideOuterRung =
				FMath::Abs(SearchOffset) > BaseMaxSearchOffset + KINDA_SMALL_NUMBER;
			const float AltRewindTime = ActualPredictionTime + SearchOffset;
            if (AnchorDispatch && AltRewindTime > AnchorDispatch->Anchor->Cap) continue;
            int32 RateRungOlder = INDEX_NONE, RateRungNewer = INDEX_NONE;
            if (bBoundedHistoricalShot && !HasContinuousRenderHistory(ClaimedTarget, AltRewindTime,
                ActualPredictionTime, RateRungOlder, RateRungNewer)) continue;

			// Sanity bounds
			if (AltRewindTime > 0.0f && AltRewindTime < 0.25f)
			{
				if (bSlideOuterRung)
				{
					int32 OuterOlderIndex = INDEX_NONE;
					int32 OuterNewerIndex = INDEX_NONE;
					if (!HasContinuousRenderHistory(ClaimedTarget, AltRewindTime,
						ActualPredictionTime, OuterOlderIndex, OuterNewerIndex))
					{
						continue;
					}
				}

				FVector AltTargetLoc = ClaimedTarget->GetRewindLocation(AltRewindTime);
				// Raw (pre-posture) sample: the position this rung would CREDIT,
				// judged by the lead gate below. Posture adjustment only moves Z
				// for the collision test and must not perturb the lead metric.
				const FVector AltTargetLocRaw = AltTargetLoc;

				float AltCapHeight = CapHeight;
				if (bSlideOuterRung)
				{
					// The extra rung gets the recorded physical slide capsule, not
					// SlideGrace's larger rendered-standing envelope.
					bool bHistoricalSlide = false;
					float HistoricalSlideElapsed = 0.f;
					if (SlideHistoryTarget == nullptr ||
						!SlideHistoryTarget->GetRewindCapsulePosture(AltRewindTime,
							AltCapHeight, bHistoricalSlide,
							HistoricalSlideElapsed) || !bHistoricalSlide)
					{
						continue;
					}
					// Stock's established-slide validation envelope is shorter than
					// the physical crouch capsule. Bottom-align it exactly; the outer
					// rung receives neither SlideGrace nor radial search padding.
					AltTargetLoc.Z = AltTargetLoc.Z - AltCapHeight +
						ClaimedTarget->SlideTargetHeight;
					AltCapHeight = ClaimedTarget->SlideTargetHeight;
				}
				else
				{
					// Ordinary rungs retain the grace-windowed posture policy.
					ApplyHitscanSlidePosture(ClaimedTarget, AltRewindTime,
						AltTargetLoc, AltCapHeight);
				}
				const float AltEffectiveRadius =
					FMath::Min(CapRadius, AltCapHeight);

				// Capsule-to-line distance check
				FVector ClosestPoint, ClosestCapsulePoint;

				if (CapRadius >= AltCapHeight)
				{
					ClosestPoint = FMath::ClosestPointOnSegment(AltTargetLoc, StartLocation, Hit.Location);
					ClosestCapsulePoint = AltTargetLoc;
				}
				else
				{
					FVector CapsuleSegment = FVector(0.f, 0.f, AltCapHeight - CapRadius);
					FMath::SegmentDistToSegmentSafe(
						StartLocation, Hit.Location,
						AltTargetLoc - CapsuleSegment, AltTargetLoc + CapsuleSegment,
						ClosestPoint, ClosestCapsulePoint);
				}

				// Server-live padding for the alternate-time fallback. This is
				// deliberately independent from primary moving-target padding.
				const float SearchPadding = bSlideOuterRung ? 0.f : FMath::Clamp(
					CVarHitscanSearchPadding.GetValueOnGameThread(), 0.0f, 100.0f);
				const float CombinedRadius = AltEffectiveRadius + TraceRadius + SearchPadding;
				const float SearchDistanceSq =
					(ClosestPoint - ClosestCapsulePoint).SizeSquared();
				const bool bSearchHit = SearchDistanceSq <
					FMath::Square(CombinedRadius);
				const bool bSearchPaddingOnly = bSearchHit &&
					SearchDistanceSq >=
						FMath::Square(AltEffectiveRadius + TraceRadius);
				const bool bSearchOutsideClear = !bSearchPaddingOnly ||
					HasClearPathToCapsuleSurface(ClosestPoint,
						ClosestCapsulePoint, AltEffectiveRadius);

                if (bSearchHit && bSearchOutsideClear)
				{
					// RESCUE LEAD GATE: judge the position THIS rung credits.
					// Evaluated only for geometrically-accepted rungs, so an
					// enforce-mode skip means precisely "this rung would have
					// been the rescue but for its lead". The walk continues —
					// a deeper rung crediting a position nearer the rendered
					// image may still pass.
					float RungLeadUU = 0.f;
					bool bRungLeadKnown = false;
					if (bRescueLeadApplicable && bRescueLeadTimingValid)
					{
						const FVector AltFromRender = AltTargetLocRaw - RescueRenderPos;
						RungLeadUU = bRescueLeadHistDirValid
							? FVector::DotProduct(AltFromRender, RescueLeadHistDir)
							: AltFromRender.Size();
						bRungLeadKnown = true;
					}
					if (bRungLeadKnown && bRescueLeadGateActive &&
						RungLeadUU > RescueLeadCapApplied)
					{
						RescueLeadRungsSkipped++;
						UE_LOG(LogUTWeaponFix, Verbose,
							TEXT("[RescueLeadGate] SKIPPED RUNG %+.0fms %s -> %s: credited lead %.1f > cap %.1f"),
							SearchOffset * 1000.f, *GetName(), *ClaimedTarget->GetName(),
							RungLeadUU, RescueLeadCapApplied);
						// Do not accept this rung; continue to the next candidate.
					}
					else
					{
						if (bRungLeadKnown)
						{
							bRescueLeadAcceptedValid = true;
							RescueLeadAcceptedUU = RungLeadUU;
						}
						// Found the hit at alternate time
						BestTarget = ClaimedTarget;
						BestPoint = ClosestPoint;
						BestCapsulePoint = ClosestCapsulePoint;
						BestCollisionRadius = AltEffectiveRadius;

						if (bHitAttrib)
						{
							bAttribTimeSearchHit = true;
							AttribTimeSearchRungMs = SearchOffset * 1000.f;
							// vs the UNPADDED radius at the accepted rung: <=0 is a genuine
							// capsule hit; >0 rode the configured ordinary-rung pad. The
							// slide-only outer rung always has zero padding.
							AttribTimeSearchMissBy =
								FVector::Dist(ClosestPoint, ClosestCapsulePoint) -
								(AltEffectiveRadius + TraceRadius);
						}

						UE_LOG(LogUTWeaponFix, Verbose,
							TEXT("TimeSearch: Found claimed hit at offset %.1fms (base %.1fms)"),
							SearchOffset * 1000.f, ActualPredictionTime * 1000.f);
						break;
					}
				}
			}

		}
	}


    // ---- UNCLAIMED-HIT RENDER CHECK (see cvar block at top of file) ----
    // Runs when a pawn hit is about to be granted with NO claim. Computes
    // whether the shot also crosses the target's render-time capsule; enforce
    // mode (gate 1, default) demotes failing hits to the world impact, shadow
    // mode (gate 0) only records the verdict for the [HitAttrib] line.
    bool bRenderChkApplicable = false;
    bool bRenderChkPass = true;
    bool bRenderChkDemoted = false;
    FUnclaimedRenderSample RenderSample;
    FUnclaimedRenderSample RenderYoungerSample;
    FUnclaimedRenderSample RenderOlderSample;
    const TCHAR* RenderProbeVerdict = TEXT("na");
    float RenderProbeMs = 0.f;
    float RenderChkSlack = 0.f;
    AUTCharacter* RenderChkDemotedTarget = nullptr;
    const int32 UnclaimedRenderGate = CVarUnclaimedRenderGate.GetValueOnGameThread();
    if (BestTarget != nullptr && ReceivedHitScanHitChar == nullptr &&
        bClaimCapableMode &&
        (bHitAttrib || UnclaimedRenderGate > 0) &&
        Role == ROLE_Authority && GetNetMode() != NM_Standalone &&
        UTOwner != nullptr && UTOwner->PlayerState != nullptr)
    {
        // Same applicability envelope as the claim generator in FireShot: the
        // shooter is a remote human and this mode COULD have claimed. Bots and
        // spread weapons never claim, so their unclaimed hits are legitimate.
        const AUTPlayerController* ShooterPC = Cast<AUTPlayerController>(UTOwner->Controller);
        if (ShooterPC != nullptr && !ShooterPC->IsLocalController())
        {
            bRenderChkApplicable = true;
            bool bServerTimingValid = false;
            const float RenderT = GetHitValidationRenderTime(CVarHitAttribRenderExtraMs.GetValueOnGameThread(), bServerTimingValid);
            RenderChkSlack = FMath::Max(0.f,
                CVarUnclaimedRenderSlack.GetValueOnGameThread());
            if (!bServerTimingValid)
            {
                // No server measurement means no trustworthy render epoch.
                // Fail closed rather than letting ExactPing select the sample.
                RenderSample.Reason = TEXT("no-timing");
            }
            else
            {
                RenderSample = EvaluateUnclaimedRenderSample(BestTarget, RenderT,
                    ActualPredictionTime, StartLocation, Hit.Location, TraceRadius, RenderChkSlack);
            }
            bRenderChkPass = RenderSample.bPass;

            if (bHitAttrib)
            {
                const float ConfiguredProbeMs = CVarUnclaimedRenderProbeMs.GetValueOnGameThread();
                RenderProbeMs = FMath::IsFinite(ConfiguredProbeMs)
                    ? FMath::Clamp(ConfiguredProbeMs, 0.f, 50.f) : 0.f;
                RenderProbeVerdict = RenderProbeMs > 0.f ? TEXT("base-fail") : TEXT("off");
                if (RenderProbeMs > 0.f && bRenderChkPass)
                {
                    // Diagnostic ONLY. Both probes use the original finite,
                    // world-clipped ray and the same selected target/slack. Do
                    // not combine any probe result with bRenderChkPass.
                    const float ProbeSeconds = RenderProbeMs * 0.001f;
                    RenderYoungerSample = EvaluateUnclaimedRenderSample(BestTarget,
                        RenderT - ProbeSeconds, ActualPredictionTime,
                        StartLocation, Hit.Location, TraceRadius, RenderChkSlack);
                    RenderOlderSample = EvaluateUnclaimedRenderSample(BestTarget,
                        RenderT + ProbeSeconds, ActualPredictionTime,
                        StartLocation, Hit.Location, TraceRadius, RenderChkSlack);
                    RenderProbeVerdict =
                        (!RenderYoungerSample.bMeasured || !RenderOlderSample.bMeasured)
                        ? TEXT("unknown")
                        : ((RenderYoungerSample.bPass && RenderOlderSample.bPass)
                            ? TEXT("pass") : TEXT("shadow-fail"));
                }
            }

            if (!bRenderChkPass && UnclaimedRenderGate > 0)
            {
                // Demote to the world impact computed above; beams and impact
                // effects still terminate correctly (same shape as the reverted
                // 2026-07-18 gate's rejection, but render-reconstructed instead
                // of claim-presence-based, and ping-independent).
                // [RenderGate] keeps its own tag so [HitAttrib] parsers never
                // double-count a demoted shot. Verbose since 2026-08-06 (was
                // Log): silent on live by default; the checklist blocker-5
                // verification pass re-enables it with `Log LogUTWeaponFix
                // Verbose` at the server console — no rebuild needed.
                UE_LOG(LogUTWeaponFix, Verbose,
                    TEXT("[RenderGate] DEMOTED %s: reason=%s missBy=%.1fuu (serverRTT %.0f, renderMs %.1f, timingValid=%d)"),
                    *BestTarget->GetName(), RenderSample.Reason,
                    RenderSample.bMeasured ? RenderSample.MissBy : -1.f, RenderAuthorityRTTMs,
                    RenderT * 1000.f, bServerTimingValid ? 1 : 0);
                RenderChkDemotedTarget = BestTarget;
                bRenderChkDemoted = true;
                bLastUnclaimedRenderDemoted = true;
                BestTarget = nullptr;
                BestPoint = FVector::ZeroVector;
                BestCapsulePoint = FVector::ZeroVector;
                BestCollisionRadius = 0.f;
                LastHitscanPaddedRadius = 0.f;
            }
        }
    }

    // The primary pawn loop above already substituted the render-time sample,
    // so no second pass is needed. Prevent a later raw-time head-sphere rescue
    // from violating render authority when no rendered capsule was selected.
    if (bRenderAuthoritativeTargeting)
    {
        bLastUnclaimedRenderDemoted = (BestTarget == nullptr);
        if (bRenderAuthorityDebug && BestTarget != nullptr)
        {
            UE_LOG(LogUTWeaponFix, Verbose,
                TEXT("[RenderAuthority] selected=%s (serverRTT %.0f, clientPing %.0f, extraMs %.1f, estimateMs %.1f, sampleMs %.1f, slack %.1f)"),
                *BestTarget->GetName(), RenderAuthorityRTTMs,
                UTOwner->PlayerState->ExactPing,
                RenderAuthorityExtraMs, RenderAuthoritativeMs,
                RenderAuthoritativeTime * 1000.f,
                RenderAuthoritativeSlack);
        }
    }

    // A plausible client eye cannot see around a server-side corner. Validate
    // the final entry point after every normal search/rescue, before awarding it.
    bool bBlockedFrame = false;
    NCFrameShot::FScope* Observed = NCFrameShot::Trace;
    if (Role == ROLE_Authority && Observed && Observed->Weapon==this && Observed->Decision && !Observed->bLogged)
    {
        auto& O=Observed->Order;
        O.Ack=RenderAuthorityRTTMs;
        if (Observed->bView || O.Mode==4 || O.Mode==5)
        {
            bool bTiming=false;
            O.Age=GetHitValidationRenderTime(0.f,bTiming)+.0005f*O.Ack;
            O.bClock=bTiming && O.Ack>0.f && FMath::IsFinite(O.Age) && O.Age>0.f && O.Age<=.250f;
            O.bTeam=bTeammatesBlockHitscan;
            O.From=StartLocation;
            O.To=Hit.Location;
            O.TraceRadius=TraceRadius;
            O.Reason=TEXT("no_target");
            // The practice dummy can itself block WEAPONNOCHARACTER before
            // the ray enters its head. Keep the original trace for all picks.
            // Bound this dummy's bonus by the next obstruction or weapon range.
            if (O.Mode==5 && O.bClock && !Observed->Six.bUse && TraceRadius==0.f &&
                Hit.bBlockingHit && !Hit.bStartPenetrating && !bLastUnclaimedRenderDemoted &&
                (!BestTarget || BestTarget==Hit.GetActor()) && IsA<AUTPlusSniper>())
            {
                AUTCharacter* Contact=Cast<AUTCharacter>(Hit.GetActor());
                NCFrameShot::FOrderBody Dummy;
                if (Contact && NCFrameShot::ReadWarmupDummy(Contact,O.Age,Dummy))
                {
                    FCollisionQueryParams Behind=QueryParams;
                    Behind.AddIgnoredActor(Contact);
                    FHitResult Stop;
                    const bool bStop=GetWorld()->LineTraceSingleByChannel(
                        Stop,StartLocation,EndTrace,TraceChannel,Behind);
                    O.WarmupContact=Contact;
                    O.WarmupHeadRange=FVector::Dist(StartLocation,bStop ? Stop.Location : EndTrace);
                }
            }
        }
    }
    const bool bLiftCandidate=SixShot && !bSix && Observed->bClaim &&
        (!BestTarget || BestTarget==ReceivedHitScanHitChar) && !bLastUnclaimedRenderDemoted;
    // Preserve weapon selection, then validate its final candidate and the
    // potential blockers at one time. A primary pick at a different time
    // cannot veto a crossing on its own. The fallback gets no client eye.
    if (BestTarget && Role == ROLE_Authority && Observed && Observed->Weapon==this &&
        Observed->Decision && !Observed->bLogged && (Observed->bView || Observed->Order.Mode==4 || Observed->Order.Mode==5))
    {
        const float Back = FMath::Sqrt(FMath::Max(0.f,BestCollisionRadius * BestCollisionRadius -
            (BestPoint - BestCapsulePoint).SizeSquared()));
        const FVector Entry = BestPoint + Back * (StartLocation - EndTrace).GetSafeNormal();
        if (!NCFrameShot::AllowOrdered(*Observed, UTOwner, BestTarget, Entry, false, 0.f))
        {
            BestTarget = nullptr;
            bBlockedFrame = true;
            bLastUnclaimedRenderDemoted = true;
            LastHitscanPaddedRadius = 0.f;
        }
    }
    // Retry only the original claim with an independent lift history.
    // An intervening player or a broken movement bracket still vetoes it.
    bool bLiftContact=false;
    if(!BestTarget && bLiftCandidate && NCFrameShot::LiftRetryAllowed(Observed->Order,bBlockedFrame) &&
       NCFrameShot::TryLiftContact(*Observed,UTOwner,ReceivedHitScanHitChar,EndTrace,Hit,
           RayCapsuleEntryDistance,BestPoint,BestCapsulePoint,BestCollisionRadius))
    {
        BestTarget=ReceivedHitScanHitChar;
        LastHitscanPaddedRadius=BestCollisionRadius;
        bBlockedFrame=bLastUnclaimedRenderDemoted=false;
        bLiftContact=true;
    }
    if (BestTarget)
    {
        // we found a player to hit, so update hit result
        // first find proper hit location on surface of capsule
        float ClosestDistSq = (BestPoint - BestCapsulePoint).SizeSquared();
        float BackDist = bLiftContact ? 0.f : FMath::Sqrt(FMath::Max(0.f, BestCollisionRadius * BestCollisionRadius - ClosestDistSq));

        Hit.Location = BestPoint + BackDist * (StartLocation - EndTrace).GetSafeNormal();
        Hit.Normal = (Hit.Location - BestCapsulePoint).GetSafeNormal();
        Hit.ImpactNormal = Hit.Normal;
        Hit.Actor = BestTarget;
        Hit.bBlockingHit = true;
        Hit.Component = BestTarget->GetCapsuleComponent();
        Hit.ImpactPoint = BestPoint;
        Hit.Time = (BestPoint - StartLocation).Size() / (EndTrace - StartLocation).Size();
    }

    // [HitAttrib] one line per validated hitscan: who fired at what ping, what
    // was claimed, which acceptance route decided the shot, and how far the
    // validation-time rewound capsule leads a render-latency-estimate rewind
    // (leadUU > 0 = validation capsule AHEAD of the estimated rendered image
    // along the target's velocity — the "gifted shot" direction).
    if (bHitAttrib)
    {
        auto AttribName = [](const AUTCharacter* C) -> FString
        {
            if (C == nullptr)
            {
                return FString(TEXT("none"));
            }
            return C->PlayerState ? C->PlayerState->PlayerName : C->GetName();
        };

        const float ClientReportedPing = (UTOwner && UTOwner->PlayerState)
            ? UTOwner->PlayerState->ExactPing : 0.f;
        const AUTPlayerController* ShooterPC = UTOwner
            ? Cast<AUTPlayerController>(UTOwner->Controller) : nullptr;
        float ShooterRTTMs = 0.f;
        bool bShooterTimingValid = false;
        if (AnchorDispatch)
        {
            ShooterRTTMs = AnchorDispatch->Anchor->ObservedRTTMs;
            bShooterTimingValid = true;
        }
        else if (RateDispatch)
        {
            ShooterRTTMs = RateDispatch->Context->RateObservedRTTMs;
            bShooterTimingValid = RateDispatch->Context->bRateObservedRTTValid;
        }
        else if (ShooterPC != nullptr && !ShooterPC->IsLocalController())
        {
            bShooterTimingValid =
                GetServerObservedRTTMs(ShooterPC, ShooterRTTMs);
        }
        else
        {
            // Listen host/bot timing is not supplied by a remote client.
            ShooterRTTMs = ClientReportedPing;
            bShooterTimingValid = true;
        }
        const FString ClaimStr = (ReceivedHitScanHitChar == nullptr)
            ? TEXT("none")
            : (!ReceivedHeadOffset.IsZero() ? TEXT("head") : TEXT("body"));

        const TCHAR* Route = TEXT("miss");
        if (BestTarget != nullptr)
        {
            if (bLiftContact)
            {
                Route = TEXT("lift-rewind");
            }
            else if (bAttribTimeSearchHit)
            {
                Route = TEXT("timesearch-rescue");
            }
            else if (ReceivedHitScanHitChar != nullptr && BestTarget == ReceivedHitScanHitChar)
            {
                Route = (AttribClaimMissBy <= 0.f) ? TEXT("primary-rewind") : TEXT("padding-rescue");
            }
            else if (ReceivedHitScanHitChar != nullptr)
            {
                Route = TEXT("primary-rewind-otherthanclaim");
            }
            else
            {
                Route = TEXT("primary-rewind-unclaimed");
            }
        }

        AUTCharacter* AttribTarget = BestTarget ? BestTarget
            : (RenderChkDemotedTarget ? RenderChkDemotedTarget : ReceivedHitScanHitChar);
        bool bRenderEstimateValid = bShooterTimingValid;
        const float RenderEstMs = (AnchorDispatch || RateDispatch)
            ? GetHitValidationRenderTime(CVarHitAttribRenderExtraMs.GetValueOnGameThread(), bRenderEstimateValid) * 1000.f
            : (bShooterTimingValid ? ShooterRTTMs * 0.5f + FMath::Max(0.f, CVarHitAttribRenderExtraMs.GetValueOnGameThread()) : 0.f);
        FString LeadStr(TEXT("na"));
        FString DeltaMagStr(TEXT("na"));
        if (AttribTarget != nullptr && bShooterTimingValid)
        {
            const float RenderEstTime = FMath::Clamp(RenderEstMs * 0.001f, 0.f, 0.25f);
            const FVector ValPos = (ActualPredictionTime > 0.f)
                ? AttribTarget->GetRewindLocation(ActualPredictionTime) : AttribTarget->GetActorLocation();
            const FVector RenPos = (RenderEstTime > 0.f)
                ? AttribTarget->GetRewindLocation(RenderEstTime) : AttribTarget->GetActorLocation();
            const FVector ValMinusRender = ValPos - RenPos;
            LeadStr = FString::Printf(TEXT("%.1f"),
                FVector::DotProduct(ValMinusRender, AttribTarget->GetVelocity().GetSafeNormal()));
            DeltaMagStr = FString::Printf(TEXT("%.1f"), ValMinusRender.Size());
        }

        const FString ClaimMissStr = (AttribClaimMissBy < BIG_NUMBER)
            ? FString::Printf(TEXT("%.1f"), AttribClaimMissBy) : TEXT("na");
        const FString TsRungStr = bAttribTimeSearchHit
            ? FString::Printf(TEXT("%.0f"), AttribTimeSearchRungMs) : TEXT("na");
        const FString TsMissStr = bAttribTimeSearchHit
            ? FString::Printf(TEXT("%.1f"), AttribTimeSearchMissBy) : TEXT("na");
        const FString RenderChkStr = !bRenderChkApplicable ? TEXT("na")
            : (bRenderChkPass ? TEXT("pass") : (bRenderChkDemoted ? TEXT("fail-demoted") : TEXT("fail")));
        auto RenderSampleMissString = [](const FUnclaimedRenderSample& Sample) -> FString
        {
            return Sample.bMeasured ? FString::Printf(TEXT("%.1f"), Sample.MissBy) : TEXT("na");
        };
        const FString RenderChkMissStr = RenderSampleMissString(RenderSample);
        const FString RenderChkHalfHeightStr = RenderSample.bMeasured
            ? FString::Printf(TEXT("%.1f"), RenderSample.HalfHeight) : TEXT("na");
        const FString RenderChkRadiusStr = RenderSample.bMeasured
            ? FString::Printf(TEXT("%.1f"), RenderSample.Radius) : TEXT("na");
        const FString RenderChkSlackStr = bRenderChkApplicable
            ? FString::Printf(TEXT("%.1f"), RenderChkSlack) : TEXT("na");
        const TCHAR* RenderChkPosture = !RenderSample.bMeasured ? TEXT("na")
            : (RenderSample.bFloorSliding ? TEXT("slide") : TEXT("non-slide"));

        // Rescue lead gate verdict (appended fields — existing parsers anchor on
        // earlier tokens and are unaffected). Taxonomy:
        //   pass        accepted rescue, credited lead within cap
        //   shadow-fail accepted rescue OVER the cap (shadow only — the
        //               enforcement headline; enforce never accepts one)
        //   blocked     enforce denied >=1 geometrically-hitting rung and no
        //               rung was accepted (rescueSkips carries the count)
        //   nohit       search found nothing on its own; gate irrelevant
        //   no-timing / blocked-no-timing   RTT unmeasured (never counted as a
        //               measured over-cap rescue; enforce fails closed)
        // rescueLeadUU is the ACCEPTED rung's credited lead (vs the render-epoch
        // estimate along historical motion) and describes the CLAIMED target —
        // it equals the legacy leadUU field only on route=timesearch-rescue
        // rows (rescueSame flags target identity for every other row).
        const FString RescueLeadStr = !bRescueLeadApplicable ? TEXT("na")
            : (!bRescueLeadTimingValid
                ? (bRescueLeadSearchBlockedNoTiming ? TEXT("blocked-no-timing") : TEXT("no-timing"))
                : (bRescueLeadAcceptedValid
                    ? ((RescueLeadAcceptedUU <= RescueLeadCapApplied) ? TEXT("pass") : TEXT("shadow-fail"))
                    : (RescueLeadRungsSkipped > 0 ? TEXT("blocked") : TEXT("nohit"))));
        const FString RescueLeadUUStr = bRescueLeadAcceptedValid
            ? FString::Printf(TEXT("%.1f"), RescueLeadAcceptedUU) : TEXT("na");
        const FString RescueRayAheadStr = bRescueLeadRayValid
            ? FString::Printf(TEXT("%.1f"), RescueLeadRayAheadUU) : TEXT("na");
        const FString RescueRenderMissStr = (bRescueLeadApplicable && bRescueLeadTimingValid)
            ? FString::Printf(TEXT("%.1f"), RescueLeadRenderMissUU) : TEXT("na");
        const FString RescueDMagStr = (bRescueLeadApplicable && bRescueLeadTimingValid)
            ? FString::Printf(TEXT("%.1f"), RescueLeadHistDMag) : TEXT("na");
        const int32 RescueSame = (AttribTarget != nullptr &&
            AttribTarget == ReceivedHitScanHitChar) ? 1 : 0;

        // UE4.15's FMsg::Logf_Internal overload set has a fixed argument-count
        // ceiling. Assemble the record in bounded chunks, then emit the exact
        // same single searchable line through a one-argument UE_LOG call.
        FString HitAttribLog = FString::Printf(
            TEXT("[HitAttrib] shooter=%s ping=%.0f clientPing=%.0f timingValid=%d wep=%s mode=%d rewindMs=%.1f claim=%s target=%s speed=%.0f route=%s"),
            *AttribName(UTOwner), ShooterRTTMs, ClientReportedPing,
            bShooterTimingValid ? 1 : 0, *GetClass()->GetName(), CurrentFireMode,
            ActualPredictionTime * 1000.f, *ClaimStr, *AttribName(AttribTarget),
            AttribTarget ? AttribTarget->GetVelocity().Size() : 0.f,
            Route);
        HitAttribLog += FString::Printf(
            TEXT(" claimMissBy=%s pad=%.0f tsRungMs=%s tsMissBy=%s renderEstMs=%.1f leadUU=%s dMag=%s renderChk=%s renderChkMissBy=%s"),
            *ClaimMissStr, AttribClaimPad, *TsRungStr, *TsMissStr,
            RenderEstMs, *LeadStr, *DeltaMagStr, *RenderChkStr, *RenderChkMissStr);
        HitAttribLog += FString::Printf(
            TEXT(" rescueLead=%s rescueLeadUU=%s rescueRayAheadUU=%s rescueRenderMissUU=%s rescueDMag=%s rescueSkips=%d rescueSame=%d"),
            *RescueLeadStr, *RescueLeadUUStr, *RescueRayAheadStr,
            *RescueRenderMissStr, *RescueDMagStr, RescueLeadRungsSkipped, RescueSame);
        HitAttribLog += FString::Printf(
            TEXT(" renderChkReason=%s renderChkPosture=%s renderChkHalfHeight=%s renderChkRadius=%s renderChkSlack=%s"),
            RenderSample.Reason, RenderChkPosture, *RenderChkHalfHeightStr,
            *RenderChkRadiusStr, *RenderChkSlackStr);
        HitAttribLog += FString::Printf(
            TEXT(" renderProbeMs=%.1f renderProbe=%s renderYounger=%s renderYoungerMissBy=%s renderOlder=%s renderOlderMissBy=%s"),
            RenderProbeMs, RenderProbeVerdict,
            RenderYoungerSample.Reason, *RenderSampleMissString(RenderYoungerSample),
            RenderOlderSample.Reason, *RenderSampleMissString(RenderOlderSample));
        UE_LOG(LogUTWeaponFix, Log, TEXT("%s"), *HitAttribLog);
    }

    if (Role == ROLE_Authority)
    {
        if (Observed && Observed->Weapon == this && Observed->Decision && !Observed->bLogged)
        {
            Observed->bLogged = true;
            Observed->Result = Cast<AUTCharacter>(Hit.Actor.Get());
            Observed->bBlocked = bBlockedFrame;
        }
        OnServerHitScanResult(Hit, ActualPredictionTime);
    }
}


void AUTWeaponFix::OnServerHitScanResult(const FHitResult& Hit, float PredictionTime)
{
    // Default: do nothing. Custom weapons (Shock/Sniper) override this.
}


FRotator AUTWeaponFix::GetAdjustedAim_Implementation(FVector StartFireLoc)
{
    // Buffered Shock uses the explicit scope because exact ZeroRotator is a
    // legitimate +X aim. Other weapons retain the pre-existing transaction
    // gate and non-zero sentinel behavior.
    FRotator BaseAim;

    if (HasScopedTransactionalAim(this)
        || (Role == ROLE_Authority && bIsTransactionalFire && !CachedTransactionalRotation.IsZero()))
    {
        BaseAim = CachedTransactionalRotation;
    }
    else
    {
        BaseAim = GetBaseFireRotation();
    }

    // CRITICAL: We do NOT call GuessPlayerTarget().
    // The base implementation calls GuessPlayerTarget(), which traces 
    // and updates 'LastShotTargetGuess', causing the magnetism loop.
    // By skipping it, we ensure the weapon fires exactly where the crosshair is.

    // 2. Apply Spread (If applicable)
    // We must re-implement the spread logic since we aren't calling Super.
    if (Spread.IsValidIndex(CurrentFireMode) && Spread[CurrentFireMode] > 0.0f)
    {
        FRotationMatrix Mat(BaseAim);
        FVector X, Y, Z;
        Mat.GetScaledAxes(X, Y, Z);

        // Deterministic spread syncing
        NetSynchRandomSeed();

        float RandY = 0.5f * (FMath::FRand() + FMath::FRand() - 1.f);
        float RandZ = FMath::Sqrt(0.25f - FMath::Square(RandY)) * (FMath::FRand() + FMath::FRand() - 1.f);

        return (X + RandY * Spread[CurrentFireMode] * Y + FMath::Clamp(RandZ * VerticalSpreadScaling, -1.f * MaxVerticalSpread, MaxVerticalSpread) * Spread[CurrentFireMode] * Z).Rotation();
    }

    // 3. Return Raw Aim
    return BaseAim;
}



FRotator AUTWeaponFix::GetBaseFireRotation()
{
    // Buffered Shock uses scoped validity for exact ZeroRotator. Preserve the
    // existing non-zero cache behavior for every other logical shot.
    if (HasScopedTransactionalAim(this)
        || (Role == ROLE_Authority && bIsTransactionalFire && !CachedTransactionalRotation.IsZero())
        || (Role < ROLE_Authority && !CachedTransactionalRotation.IsZero()))
    {
        return CachedTransactionalRotation;
    }

    return Super::GetBaseFireRotation();
}



FVector AUTWeaponFix::GetFireStartLoc(uint8 FireMode)
{
    if (const FFireAnchorScope* Anchor = FindFireAnchor(this)) return Anchor->Anchor->Origin;
	// AUTWeapon's default argument is the 255 sentinel for CurrentFireMode. Resolve
	// it for the stock origin calculation and for the opt-in projectile-origin
	// experiment below; the experiment remains disabled by default.
	const uint8 ResolvedFireMode = (FireMode == 255) ? CurrentFireMode : FireMode;
    if (NCFrameShot::IsFrameTrace(this) && NCFrameShot::Trace->Mode == ResolvedFireMode)
        return NCFrameShot::Trace->Start;
    if (const FServerRateDispatchScope* Rate = FindServerRateDispatch(this))
    {
        if (Rate->Context->FireMode == ResolvedFireMode) return Rate->Context->RateFireOrigin;
    }

    // Only label queries made inside a real precision FireShot. Removed() also
    // queries this method, and projectile/zoom modes are outside this probe.
    FNCFireObservation* OriginObservation = nullptr;
    if (ShotOriginDebug() && Role == ROLE_Authority && UTOwner
        && (Cast<AUTPlusShockRifle>(this) || Cast<AUTPlusSniper>(this))
        && bTrackHitScanReplication && InstantHitInfo.IsValidIndex(ResolvedFireMode)
        && InstantHitInfo[ResolvedFireMode].DamageType != nullptr
        && InstantHitInfo[ResolvedFireMode].ConeDotAngle <= 0.f
        && (!ProjClass.IsValidIndex(ResolvedFireMode) || ProjClass[ResolvedFireMode] == nullptr))
    {
        FNCFireObservation** Entry = FireObservations.Find(this);
        if (Entry && (*Entry)->Mode == ResolvedFireMode)
        {
            FNCFireObservation* Candidate = *Entry;
            if (++Candidate->OriginQueries <= 8) OriginObservation = Candidate;
            else if (Candidate->OriginQueries == 9)
            {
                UE_LOG(LogUTWeaponFix, Warning,
                    TEXT("[NCShotOrigin] LIMIT weapon=%s event=%d generation=%u maxQueries=8"),
                    *GetName(), Candidate->Event, Candidate->Generation);
            }
        }
    }
    FNCShotOriginScope OriginScope(OriginObservation ? UTOwner : nullptr);
    const FVector CurrentBody = OriginObservation ? UTOwner->GetActorLocation() : FVector::ZeroVector;

    // 1. Get the standard start location (Muzzle offset, etc applied to CURRENT Actor Location)
    FVector StartLoc = Super::GetFireStartLoc(ResolvedFireMode);

    // 2. PARALLAX FIX (PROJECTILES ONLY)
        // We check if a Projectile Class is assigned to this mode. 
        // If ProjClass is NULL, it's likely a Hitscan mode (Sniper, Shock Beam), so we skip.
    bool bIsProjectile = (ProjClass.IsValidIndex(ResolvedFireMode) && ProjClass[ResolvedFireMode] != nullptr);

    // Buffered/deferred requests use the explicit scope; other projectiles retain
    // the existing transactional/non-zero gate. Stock already applies
    // GetDelayedShotPosition() when bNetDelayedShot is set, so never rewind twice.
    if (bIsProjectile && Role == ROLE_Authority && !bNetDelayedShot
		&& CVarProjectileOriginRewind.GetValueOnGameThread() > 0
        && (HasScopedTransactionalAim(this)
            || (bIsTransactionalFire && !CachedTransactionalRotation.IsZero()))
        && UTOwner)
    {
        // Keep projectile-origin timing on the legacy per-weapon field. The
        // server-live hitscan cvar must not alter projectile presentation.
        float PredictionTime = GetPredictionTimeWithFudgeMs(FudgeFactorMs);

        // Rewind the shooter to where they were when they clicked
        FVector RewoundShooterLoc = UTOwner->GetRewindLocation(PredictionTime);

        // Calculate the shift (Parallax Error)
        FVector MovementDelta = (RewoundShooterLoc - UTOwner->GetActorLocation());

        // Shift the muzzle origin back to that spot
        StartLoc += MovementDelta;
    }
    if (OriginObservation)
    {
        const bool bObservedOnce = OriginScope.LookupCount == 1;
        const TCHAR* Lookup = !bNetDelayedShot && OriginScope.LookupCount == 0 ? TEXT("current_pawn")
            : !bObservedOnce ? TEXT("unobserved_or_multiple")
            : !OriginScope.bResultMatches ? TEXT("stock_result_mismatch")
            : OriginScope.MarkerIndex != INDEX_NONE ? TEXT("stock_marker") : TEXT("current_fallback");
        const FVector BodyShift = bObservedOnce ? OriginScope.LookupPosition - CurrentBody : FVector::ZeroVector;
        const float Now = GetWorld()->GetTimeSeconds();
        // UE4.15 Windows vararg wrappers support at most 26 format arguments.
        // Build bounded chunks, then write one row for this origin query.
        FString OriginLog = FString::Printf(
            TEXT("[NCShotOrigin] ORIGIN t=%.6f player=\"%s\" owner=%s weapon=%s mode=%d event=%d generation=%u query=%d source=%s acceptedRoute=%s acceptT=%.6f queueMs=%.3f delayed=%d"),
            Now, UTOwner->PlayerState ? *UTOwner->PlayerState->PlayerName : TEXT("?"),
            *UTOwner->GetName(), *GetName(), ResolvedFireMode, OriginObservation->Event,
            OriginObservation->Generation, OriginObservation->OriginQueries, OriginObservation->Source,
            OriginObservation->AcceptedRoute, OriginObservation->AcceptTime,
            OriginObservation->AcceptTime >= 0.f ? 1000.f * (Now - OriginObservation->AcceptTime) : -1.f,
            bNetDelayedShot ? 1 : 0);
        OriginLog += FString::Printf(
            TEXT(" lookup=%s lookupCount=%d saved=%d marker=%d markerT=%.6f moveStamp=%.6f markerAgeMs=%.3f maxAgeMs=%.3f overAge=%d ageCutoff=%d newerTeleport=%d markerTeleport=%d"),
            Lookup, OriginScope.LookupCount, OriginScope.SavedCount,
            OriginScope.MarkerIndex, OriginScope.MarkerServerTime, OriginScope.MarkerMoveStamp,
            OriginScope.MarkerAgeMs, 1000.f * UTOwner->MaxShotSynchDelay,
            OriginScope.bMarkerOverAge ? 1 : 0, OriginScope.bReachedAgeCutoff ? 1 : 0,
            OriginScope.bNewerTeleport ? 1 : 0, OriginScope.bMarkerTeleported ? 1 : 0);
        OriginLog += FString::Printf(
            TEXT(" body=(%.3f,%.3f,%.3f) lookupPos=(%.3f,%.3f,%.3f) bodyShift=(%.3f,%.3f,%.3f) origin=(%.3f,%.3f,%.3f) fireZ=%.3f zFresh=%d"),
            CurrentBody.X, CurrentBody.Y, CurrentBody.Z,
            OriginScope.LookupPosition.X, OriginScope.LookupPosition.Y, OriginScope.LookupPosition.Z,
            BodyShift.X, BodyShift.Y, BodyShift.Z, StartLoc.X, StartLoc.Y, StartLoc.Z,
            FireZOffset, Now - FireZOffsetTime < 0.06f ? 1 : 0);
        UE_LOG(LogUTWeaponFix, Warning, TEXT("%s"), *OriginLog);
    }
    return StartLoc;
}


void AUTWeaponFix::SpawnDelayedFakeProjectile()
{
    NCFireDiagnostics::Record(this, TEXT("LOCAL_PROJECTILE"), CurrentFireMode, INDEX_NONE, 0,
        TEXT("reason=legacy_timer_callback identityKnown=0"), TEXT("local"));
	// Legacy non-Flak path. Kept unchanged while ncp.RocketPrimaryDiag establishes
	// whether the M1 symptom is cosmetic prediction delay or authoritative cadence loss.
	if (RocketPrimaryDiagFor(this, 0, 2))
	{
		UE_LOG(LogUTWeaponFix, Warning,
			TEXT("[RocketM1Diag] FAKE_DELAY_CALLBACK frame=%u t=%.4f role=%d net=%d currentMode=%d class=%s timerActive=%d timerRate=%.4f timerRemain=%.4f pendingFakes=%d"),
			(uint32)GFrameCounter, GetWorld() ? GetWorld()->GetTimeSeconds() : -1.f,
			(int32)Role, (int32)GetNetMode(), CurrentFireMode,
			NetcodeDelayedProjectile.ProjectileClass ? *NetcodeDelayedProjectile.ProjectileClass->GetName() : TEXT("null"),
			GetWorldTimerManager().IsTimerActive(SpawnDelayedFakeProjHandle) ? 1 : 0,
			GetWorldTimerManager().GetTimerRate(SpawnDelayedFakeProjHandle),
			GetWorldTimerManager().GetTimerRemaining(SpawnDelayedFakeProjHandle),
			PendingFakeProjectiles.Num());
	}
	if (NetcodeDelayedProjectile.ProjectileClass != nullptr)
	{
		SpawnNetPredictedProjectile(NetcodeDelayedProjectile.ProjectileClass, NetcodeDelayedProjectile.SpawnLocation, NetcodeDelayedProjectile.SpawnRotation);
	}
}

void AUTWeaponFix::SpawnDelayedFlakFakeProjectile(uint32 ReservationId)
{
    int32 RequestIndex = INDEX_NONE;
    for (int32 i = 0; i < DelayedFlakProjectiles.Num(); ++i)
    {
        if (DelayedFlakProjectiles[i].ReservationId == ReservationId)
        {
            RequestIndex = i;
            break;
        }
    }

    if (RequestIndex == INDEX_NONE)
    {
        if (NCFireDiagnostics::Enabled()) NCFireDiagnostics::Record(this, TEXT("LOCAL_PROJECTILE"), CurrentFireMode, INDEX_NONE, 0,
            FString::Printf(TEXT("reason=reservation_missing reservation=%u"), ReservationId), TEXT("local"));
        return; // ACK/cleanup won the race and cancelled this request.
    }

    // Copy before RemoveAtSwap: timer delegates carry only the stable ID, never an array
    // element reference that could have been invalidated by another shard reservation.
    const FNetcodeDelayedFlakProjectile Request = DelayedFlakProjectiles[RequestIndex];
    if (NCFireDiagnostics::Enabled()) NCFireDiagnostics::Record(this, TEXT("LOCAL_PROJECTILE"), Request.FireMode, Request.EventIndex, 0,
        FString::Printf(TEXT("reason=reservation_callback reservation=%u"), Request.ReservationId), TEXT("local"));
    DelayedFlakProjectiles.RemoveAtSwap(RequestIndex, 1, false);

    AUTProjectile* const Result = SpawnNetPredictedProjectileInternal(
        Request.ProjectileClass,
        Request.SpawnLocation,
        Request.SpawnRotation,
        Request.FireMode,
        Request.EventIndex,
        false); // direct spawn: the callback never re-enters the excess-ping decision
    if (NCFireDiagnostics::Enabled()) NCFireDiagnostics::Record(this, TEXT("LOCAL_PROJECTILE"), Request.FireMode, Request.EventIndex, 0,
        FString::Printf(TEXT("reason=callback_result reservation=%u result=%s"), Request.ReservationId, Result ? TEXT("ok") : TEXT("null")), TEXT("local"));
}

void AUTWeaponFix::ClearDelayedFlakFakeProjectiles()
{
    for (FNetcodeDelayedFlakProjectile& Request : DelayedFlakProjectiles)
    {
        if (NCFireDiagnostics::Enabled()) NCFireDiagnostics::Record(this, TEXT("LOCAL_PROJECTILE"), Request.FireMode, Request.EventIndex, 0,
            FString::Printf(TEXT("reason=cleanup_cancel reservation=%u"), Request.ReservationId), TEXT("local"));
        GetWorldTimerManager().ClearTimer(Request.TimerHandle);
    }
    DelayedFlakProjectiles.Empty();
}


AUTProjectile* AUTWeaponFix::SpawnNetPredictedProjectile(
	TSubclassOf<AUTProjectile> ProjectileClass,
	FVector SpawnLocation,
	FRotator SpawnRotation)
{
	const uint8 CapturedFireMode = CurrentFireMode;
	const int32 CapturedEventIndex = ClientFireEventIndex.IsValidIndex(CapturedFireMode)
		? ClientFireEventIndex[CapturedFireMode]
		: INDEX_NONE;

	return SpawnNetPredictedProjectileInternal(
		ProjectileClass,
		SpawnLocation,
		SpawnRotation,
		CapturedFireMode,
		CapturedEventIndex,
		true);
}

AUTProjectile* AUTWeaponFix::SpawnNetPredictedProjectileInternal(
	TSubclassOf<AUTProjectile> ProjectileClass,
	FVector SpawnLocation,
	FRotator SpawnRotation,
	uint8 CapturedFireMode,
	int32 CapturedEventIndex,
	bool bAllowDelay)
{
	// Pitch clamp for shells/rockets firing straight down
	FRotator AdjustedRot = SpawnRotation;
	AdjustedRot.Normalize();
    bool bIsShockCore = ProjectileClass &&
        ProjectileClass->IsChildOf(AUTPlusProj_ShockBall::StaticClass());
    bool bIsFlakShell = ProjectileClass &&
        ProjectileClass->IsChildOf(AUTProj_FlakShell::StaticClass());
    const bool bIsPrimaryFlakShard = CapturedFireMode == 0 && ProjectileClass &&
        ProjectileClass->IsChildOf(AUTProj_FlakShard::StaticClass());

    // Preserve the existing Shock guard exactly. Flak shell duplicate prevention is
    // intentionally deferred until the actor is actually about to spawn below.
    if (bIsShockCore)
    {
        float CurrentTime = GetWorld()->GetTimeSeconds();
        float TimeSinceLast = CurrentTime - LastShockCoreSpawnTime;
        if (TimeSinceLast < 0.2f)
        {
            if (FireDbg()) UE_LOG(LogUTWeaponFix, Warning, TEXT("ShockCore anti-dup guard BLOCKED spawn. TimeSinceLast=%.4f Role=%d"), TimeSinceLast, (int32)Role);
            ObserveFireProjectile(this, CapturedFireMode, ProjectileClass.Get(), nullptr, TEXT("suppressed"));
            return nullptr;
        }
        LastShockCoreSpawnTime = CurrentTime;
    }
	bool bIsShellOrRocket = ProjectileClass &&
		(ProjectileClass->GetName().Contains(TEXT("Shell")) ||
			ProjectileClass->GetName().Contains(TEXT("Rocket")));
	if (bIsShellOrRocket && AdjustedRot.Pitch < -83.5f)
	{
		SpawnRotation.Pitch = -85.0f;
	}

	AUTPlayerController* OwningPlayer = UTOwner ? Cast<AUTPlayerController>(UTOwner->GetController()) : nullptr;
	// --- ADDED: Needed for Team Checks during Tunnel Sweep ---
	AUTGameState* GS = GetWorld()->GetGameState<AUTGameState>();

	// ----------------------------------------
	if (NCProjectileTrace.GetValueOnGameThread())
		UE_LOG(LogUTWeaponFix,Log,TEXT("[NCProj] SPAWN weapon=%s mode=%d event=%d server=%d angle=%.4f,%.4f"),
			*GetName(), CapturedFireMode, CapturedEventIndex, int(Role==ROLE_Authority), SpawnRotation.Pitch, SpawnRotation.Yaw);
	// 1) Get Current Ping
	// ----------------------------------------
	float CurrentPing = 0.0f;
	if (UTOwner && UTOwner->PlayerState)
	{
		CurrentPing = UTOwner->PlayerState->ExactPing;
	}

	// ----------------------------------------
	// 2) Compute CatchupTickDelta (Half RTT)
	// ----------------------------------------
	float CatchupTickDelta = 0.0f;

	if (CurrentPing >= 20.0f)
	{
		float AdjustedPing = CurrentPing; // -FudgeFactorMs;
		float CappedPing = FMath::Clamp(AdjustedPing, 0.0f, ProjectilePredictionCapMs);
		CatchupTickDelta = CappedPing * 0.0005f;  // Half RTT in seconds
	}

    if (const FServerRateDispatchScope* Rate = FindServerRateDispatch(this))
    {
        CatchupTickDelta = FMath::Clamp(Rate->Context->RateObservedRTTMs * 0.0005f + Rate->QueueAge,
            0.f, FMath::Max(0.f, ProjectilePredictionCapMs) * 0.0005f);
    }

	// ----------------------------------------
	// 3) Client: Check if we should delay spawn for extreme ping
	// ----------------------------------------
	if (bAllowDelay && (Role != ROLE_Authority) && OwningPlayer)
	{
		float ExcessPing = CurrentPing - FudgeFactorMs - ProjectilePredictionCapMs;

		if (ExcessPing > 10.0f)  // More than 10ms over cap
		{
			float SleepTime = ExcessPing * 0.001f;

			if (bIsPrimaryFlakShard || bIsFlakShell)
			{
				// One shell reservation per logical event; unlike the shell, every primary
				// shard is intentional and must receive its own request despite sharing the
				// same event index.
				if (bIsFlakShell)
				{
					for (const FNetcodeDelayedFlakProjectile& Existing : DelayedFlakProjectiles)
					{
						if (Existing.Kind == ENetcodeDelayedFlakKind::SecondaryShell
							&& Existing.FireMode == CapturedFireMode
							&& Existing.EventIndex == CapturedEventIndex
							&& Existing.ProjectileClass == ProjectileClass)
						{
                        if (NCFireDiagnostics::Enabled()) NCFireDiagnostics::Record(this, TEXT("LOCAL_PROJECTILE"), CapturedFireMode, CapturedEventIndex, 0,
                            FString::Printf(TEXT("reason=duplicate_reservation reservation=%u"), Existing.ReservationId), TEXT("local"));
							return nullptr;
						}
					}
				}

				int32 ProjectileOrdinal = 0;
				const ENetcodeDelayedFlakKind Kind = bIsFlakShell
					? ENetcodeDelayedFlakKind::SecondaryShell
					: ENetcodeDelayedFlakKind::PrimaryShard;
				for (const FNetcodeDelayedFlakProjectile& Existing : DelayedFlakProjectiles)
				{
					if (Existing.Kind == Kind
						&& Existing.FireMode == CapturedFireMode
						&& Existing.EventIndex == CapturedEventIndex)
					{
						ProjectileOrdinal = FMath::Max(ProjectileOrdinal, Existing.ProjectileOrdinal + 1);
					}
				}

				const int32 AddedIndex = DelayedFlakProjectiles.AddDefaulted();
				FNetcodeDelayedFlakProjectile& Request = DelayedFlakProjectiles[AddedIndex];
				Request.ProjectileClass = ProjectileClass;
				Request.SpawnLocation = SpawnLocation;
				Request.SpawnRotation = SpawnRotation;
				Request.FireMode = CapturedFireMode;
				Request.EventIndex = CapturedEventIndex;
				Request.ReservationId = NextDelayedFlakReservationId++;
				if (NextDelayedFlakReservationId == 0)
				{
					NextDelayedFlakReservationId = 1;
				}
				Request.ProjectileOrdinal = ProjectileOrdinal;
				Request.RequestTime = GetWorld()->GetTimeSeconds();
				Request.Kind = Kind;

				FTimerDelegate DelayedDelegate = FTimerDelegate::CreateUObject(
					this,
					&AUTWeaponFix::SpawnDelayedFlakFakeProjectile,
					Request.ReservationId);
				GetWorldTimerManager().SetTimer(Request.TimerHandle, DelayedDelegate, SleepTime, false);
                if (NCFireDiagnostics::Enabled()) NCFireDiagnostics::Record(this, TEXT("LOCAL_PROJECTILE"), CapturedFireMode, CapturedEventIndex, 0,
                    FString::Printf(TEXT("reason=scheduled reservation=%u delay=%.6f"), Request.ReservationId, SleepTime), TEXT("local"));
				return nullptr;
			}

			// Legacy non-Flak behavior remains available for the rocket diagnostic run.
			const bool bLegacyTimerAlreadyActive = GetWorldTimerManager().IsTimerActive(SpawnDelayedFakeProjHandle);
            NCFireDiagnostics::Record(this, TEXT("LOCAL_PROJECTILE"), CapturedFireMode, CapturedEventIndex, 0,
                bLegacyTimerAlreadyActive ? TEXT("reason=suppress_shared_timer_busy") : TEXT("reason=arm_shared_timer"), TEXT("local"));
			if (RocketPrimaryDiagFor(this, CapturedFireMode, 2))
			{
				UE_LOG(LogUTWeaponFix, Warning,
					TEXT("[RocketM1Diag] FAKE_DELAY_DECISION frame=%u t=%.4f event=%d mode=%d ping=%.1f excess=%.1f sleep=%.4f action=%s existingClass=%s newClass=%s timerRate=%.4f timerRemain=%.4f"),
					(uint32)GFrameCounter, GetWorld()->GetTimeSeconds(), CapturedEventIndex, CapturedFireMode,
					CurrentPing, ExcessPing, SleepTime,
					bLegacyTimerAlreadyActive ? TEXT("SUPPRESS_SHARED_TIMER_BUSY") : TEXT("ARM_SHARED_TIMER"),
					NetcodeDelayedProjectile.ProjectileClass ? *NetcodeDelayedProjectile.ProjectileClass->GetName() : TEXT("null"),
					ProjectileClass ? *ProjectileClass->GetName() : TEXT("null"),
					GetWorldTimerManager().GetTimerRate(SpawnDelayedFakeProjHandle),
					GetWorldTimerManager().GetTimerRemaining(SpawnDelayedFakeProjHandle));
			}
			if (!bLegacyTimerAlreadyActive)
			{
				NetcodeDelayedProjectile.ProjectileClass = ProjectileClass;
				NetcodeDelayedProjectile.SpawnLocation = SpawnLocation;
				NetcodeDelayedProjectile.SpawnRotation = SpawnRotation;

				GetWorldTimerManager().SetTimer(
					SpawnDelayedFakeProjHandle,
					this,
					&AUTWeaponFix::SpawnDelayedFakeProjectile,
					SleepTime,
					false);
			}
			return nullptr;
		}
	}

	// The reservation is the pre-spawn duplicate guard. Only an actual spawn may
	// consume the wall-clock guard; scheduling or a failed SpawnActor must not.
	if (bIsFlakShell)
	{
		const float CurrentTime = GetWorld()->GetTimeSeconds();
		const float TimeSinceLast = CurrentTime - LastFlakShellSpawnTime;
		if (LastFlakShellSpawnTime > 0.f && TimeSinceLast < 0.2f)
		{
			if (FireDbg())
			{
				UE_LOG(LogUTWeaponFix, Warning,
					TEXT("FlakShell anti-dup guard BLOCKED actual spawn. TimeSinceLast=%.4f Role=%d mode=%d event=%d"),
					TimeSinceLast, (int32)Role, CapturedFireMode, CapturedEventIndex);
			}
            ObserveFireProjectile(this, CapturedFireMode, ProjectileClass.Get(), nullptr, TEXT("suppressed"));
			return nullptr;
		}
	}

	// ----------------------------------------
	// 4) Spawn the projectile
	// ----------------------------------------
    /*
	FActorSpawnParameters Params;
	Params.Instigator = UTOwner;
	Params.Owner = UTOwner;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
    Params.bDeferConstruction = true;

	AUTProjectile* NewProjectile = GetWorld()->SpawnActor<AUTProjectile>(
		ProjectileClass,
		SpawnLocation,
		SpawnRotation,
		Params);
    */

    // ----------------------------------------
    // 4) Spawn the projectile (standard SpawnActor)
    // ----------------------------------------
    // We use regular SpawnActor instead of SpawnActorDeferred because:
    // - SpawnActorDeferred separates construction from BeginPlay, which causes
    //   ProjectileMovement to initialize velocity from the instigator's stale
    //   rotation instead of the spawn transform. This made shock cores and flak
    //   balls fly in the wrong direction on the server at high FPS.
    // - Regular SpawnActor lets BeginPlay run immediately with the correct
    //   transform, so velocity initializes correctly from the start.
    // - Tick intervals are set AFTER spawn — they take effect on the next frame.
    //   One tick at the default interval is acceptable.
    FActorSpawnParameters Params;
    Params.Instigator = UTOwner;
    Params.Owner = UTOwner;
    Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;

    AUTProjectile* NewProjectile = GetWorld()->SpawnActor<AUTProjectile>(
        ProjectileClass,
        SpawnLocation,
        SpawnRotation,
        Params);

    ObserveFireProjectile(this, CapturedFireMode, ProjectileClass.Get(), NewProjectile,
        NewProjectile ? TEXT("ok") : TEXT("null"));
    if (NewProjectile)
        if (AUTPlusWeap_RocketLauncher* Launcher = Cast<AUTPlusWeap_RocketLauncher>(this))
            Launcher->CaptureLoadedRocketSpawn(NewProjectile);
    if (CapturedFireMode == 1)
        CaptureFlakShellSpawn(Cast<AUTPlusProj_FlakShell>(NewProjectile));

	if (!NewProjectile)
	{
		if (RocketPrimaryDiagFor(this, CapturedFireMode, 2))
		{
			UE_LOG(LogUTWeaponFix, Warning,
				TEXT("[RocketM1Diag] PROJECTILE_SPAWN_FAIL frame=%u t=%.4f wep=%p player=%s role=%d net=%d event=%d capturedEvent=%d mode=%d class=%s allowDelay=%d"),
				(uint32)GFrameCounter, GetWorld() ? GetWorld()->GetTimeSeconds() : -1.f,
				this, RocketPrimaryDiagPlayer(this), (int32)Role, (int32)GetNetMode(),
				Role == ROLE_Authority && AuthoritativeFireEventIndex.IsValidIndex(CapturedFireMode)
					? AuthoritativeFireEventIndex[CapturedFireMode] : CapturedEventIndex,
				CapturedEventIndex, CapturedFireMode,
				ProjectileClass ? *ProjectileClass->GetName() : TEXT("null"), bAllowDelay ? 1 : 0);
		}
		return nullptr;
	}
	if (RocketPrimaryDiagFor(this, CapturedFireMode, 2))
	{
		UE_LOG(LogUTWeaponFix, Warning,
			TEXT("[RocketM1Diag] PROJECTILE_SPAWN_OK frame=%u t=%.4f wep=%p player=%s role=%d net=%d local=%d event=%d capturedEvent=%d mode=%d projectile=%s class=%s allowDelay=%d ping=%.1f catchup=%.4f"),
			(uint32)GFrameCounter, GetWorld() ? GetWorld()->GetTimeSeconds() : -1.f,
			this, RocketPrimaryDiagPlayer(this), (int32)Role, (int32)GetNetMode(),
			(UTOwner && UTOwner->IsLocallyControlled()) ? 1 : 0,
			Role == ROLE_Authority && AuthoritativeFireEventIndex.IsValidIndex(CapturedFireMode)
				? AuthoritativeFireEventIndex[CapturedFireMode] : CapturedEventIndex,
			CapturedEventIndex, CapturedFireMode, *NewProjectile->GetName(), *NewProjectile->GetClass()->GetName(),
			bAllowDelay ? 1 : 0, CurrentPing, CatchupTickDelta);
	}

	if (bIsFlakShell)
	{
		LastFlakShellSpawnTime = GetWorld()->GetTimeSeconds();
	}

    // ----------------------------------------
    // 4b) High-FPS stability (Fixed Tick Rate)
    // ----------------------------------------
    // Set after spawn — takes effect starting next frame.
    if (NewProjectile->ProjectileMovement)
    {
        if (Role == ROLE_Authority)
        {
            const float ServerRate = 1.f / 240.f;
            NewProjectile->PrimaryActorTick.TickInterval = ServerRate;
            NewProjectile->ProjectileMovement->PrimaryComponentTick.TickInterval = ServerRate;
        }
        else if (GetNetMode() != NM_DedicatedServer)
        {
            const int32 ClientHz = GetClampedProjectileHz();
            const float ClientInterval = 1.f / static_cast<float>(ClientHz);
            NewProjectile->PrimaryActorTick.TickInterval = ClientInterval;
            NewProjectile->ProjectileMovement->PrimaryComponentTick.TickInterval = ClientInterval;
        }
    }

    // Safety belt: enforce velocity to match SpawnRotation.
    // With regular SpawnActor this should already be correct (BeginPlay initializes
    // from the spawn transform), but we enforce it to be absolutely sure.
    if (NewProjectile->ProjectileMovement && NewProjectile->ProjectileMovement->InitialSpeed > 0.f)
    {
        FVector CorrectVelocity = SpawnRotation.Vector() * NewProjectile->ProjectileMovement->InitialSpeed;
        // Preserve TossZ applied during BeginPlay (e.g., FlakShell TossZ=430 for its arc).
        CorrectVelocity.Z += NewProjectile->TossZ;
        NewProjectile->ProjectileMovement->Velocity = CorrectVelocity;
        NewProjectile->ProjectileMovement->UpdateComponentVelocity();

        // Re-cache drift correction direction so it matches enforced velocity.
        // BeginPlay cached OriginalFireDirection before this enforcement ran;
        // if they differ (rotation quantization), the drift correction in Tick()
        // would snap the ball back to the stale direction, causing a check-mark.
        AUTPlusProj_ShockBall* ShockBall = Cast<AUTPlusProj_ShockBall>(NewProjectile);
        if (ShockBall)
        {
            ShockBall->SetOriginalFireDirection(NewProjectile->ProjectileMovement->Velocity.GetSafeNormal());
        }
    }

	// ----------------------------------------
	// 5) Visual offsets (weapon hand)
	// ----------------------------------------
	if (NewProjectile->OffsetVisualComponent)
	{
		switch (GetWeaponHand())
		{
		case EWeaponHand::HAND_Center:
			NewProjectile->InitialVisualOffset = NewProjectile->InitialVisualOffset + LowMeshOffset;
			NewProjectile->OffsetVisualComponent->RelativeLocation = NewProjectile->InitialVisualOffset;
			break;
		case EWeaponHand::HAND_Hidden:
			NewProjectile->InitialVisualOffset = NewProjectile->InitialVisualOffset + VeryLowMeshOffset;
			NewProjectile->OffsetVisualComponent->RelativeLocation = NewProjectile->InitialVisualOffset;
			break;
		default:
			break;
		}
	}

	if (UTOwner)
	{
		UTOwner->LastFiredProjectile = NewProjectile;
		NewProjectile->ShooterLocation = UTOwner->GetActorLocation();
		NewProjectile->ShooterRotation = UTOwner->GetActorRotation();
	}

	// Record what this weapon fires, on whichever side we are. The claim route and the hitsound
	// prediction both need to get from a projectile back to the weapon that launched it, and
	// GetWeapon() cannot answer that once the shooter has switched weapons mid-flight.
	if (NewProjectile != nullptr)
	{
		NCPFiredProjClasses.AddUnique(NewProjectile->GetClass());
	}

	// ----------------------------------------
	// 6) SERVER: Fast-forward authoritative projectile
	// ----------------------------------------
	if (Role == ROLE_Authority)
	{
		NewProjectile->HitsStatsName = HitsStatsName;

		// Track server projectile for rewind validation (if enabled).
		// Only claim-capable projectiles are tracked; tracking e.g. flak shards
		// (9/shot) would FIFO-evict the shell/rocket from the 10-entry list before
		// its claim RPC arrives. The minigun stinger shard IS claim-capable
		// (AUTPlusProj_StingerShard) and is included: alt-fire is ~0.45s cadence
		// with a 5s lifespan, so up to ~11 could co-exist and clip the 10-cap, but
		// shards air-explode on approach and rarely live out their lifespan, so
		// steady-state concurrency stays well under the cap. If eviction shows up
		// in ProjRewind logs for the shard, raise the per-weapon cap below.
		const bool bTrackForRewind = bEnableProjectileRewind && NewProjectile &&
			(NewProjectile->IsA(AUTPlusProj_Rocket::StaticClass())
			 || NewProjectile->IsA(AUTPlusProj_FlakShell::StaticClass())
			 || NewProjectile->IsA(AUTPlusProj_StingerShard::StaticClass()));
		if (bTrackForRewind)
		{
			FActiveServerProjectile Entry(NewProjectile, CapturedFireMode);
			Entry.FiringPawn = UTOwner;
			if (const AUTPlusProj_Rocket* Rocket = Cast<AUTPlusProj_Rocket>(NewProjectile))
			{
				Entry.LoadedOwnershipEpoch = Rocket->LoadedOwnershipEpoch;
				Entry.LoadedVolleyId = Rocket->LoadedVolleyId;
				Entry.LoadedRocketOrdinal = Rocket->LoadedRocketOrdinal;
			}
			if (const AUTPlusProj_FlakShell* Shell = Cast<AUTPlusProj_FlakShell>(NewProjectile))
				Entry.FlakShotId = Shell->ShotId;
			ActiveServerProjectiles.Add(Entry);
			PruneTrackedProjectiles(GetWorld()->GetTimeSeconds());
		}

		// GUARD RAIL: Minimum Threshold (prevents 0-ping PIE physics bugs)
		const float MinCatchupThreshold = 0.005f;

		if ((CatchupTickDelta > MinCatchupThreshold) && NewProjectile->ProjectileMovement)
		{
			// =========================================================================
			// LAG COMPENSATION: REWIND CHECK
			// 
			// Because clients don't predict enemy positions (GetClientVisualPredictionTime = 0),
			// targets on the client's screen are behind their actual server position.
			// 
			// This check rewinds enemies to where they were when the client fired,
			// then tests if the projectile path would have hit them. This provides
			// lag compensation for both:
			// - Fast projectiles that could tunnel through targets
			// - Projectiles aimed at where the enemy appeared on screen
			// =========================================================================

			FVector CatchupStart = SpawnLocation;
			// Use SpawnRotation directly — velocity was already enforced after FinishSpawning,
			// but deriving from SpawnRotation is authoritative and avoids any edge cases.
			FVector CatchupVelocity = SpawnRotation.Vector() * NewProjectile->ProjectileMovement->InitialSpeed;
			FVector CatchupEnd = CatchupStart + (CatchupVelocity * CatchupTickDelta);

			const bool bArc = bIsFlakShell && NCFlakArc.GetValueOnGameThread() == 1;
			NCProjectileArc::FPath Arc;
			if (bArc)
			{
				NewProjectile->ProjectileMovement->MaxSimulationTimeStep = 1.f / 240.f;
				Arc.Preview(NewProjectile->ProjectileMovement, NewProjectile->GetActorLocation(),
					CatchupTickDelta * NewProjectile->CustomTimeDilation);
			}
			if (bIsFlakShell && NCProjectileTrace.GetValueOnGameThread())
				UE_LOG(LogUTWeaponFix,Log,TEXT("[NCProj] ARC enabled=%d dt=%.6f steps=%d dz=%.4f"),
					int(bArc), CatchupTickDelta, Arc.Points.Num()-1, bArc ? Arc.Points.Last().Z-CatchupEnd.Z : 0.f);

			// Get projectile's effective hit detection radius
			// Priority: CollisionComp > PawnOverlapSphere > fallback
			float ProjHitRadius = 0.f;
			if (NewProjectile->CollisionComp)
			{
				ProjHitRadius = NewProjectile->CollisionComp->GetScaledSphereRadius();
			}
			// Flak shards have CollisionComp = 0 but use PawnOverlapSphere (36 units) for hit detection
			if (ProjHitRadius <= 0.f && NewProjectile->PawnOverlapSphere)
			{
				ProjHitRadius = NewProjectile->PawnOverlapSphere->GetScaledSphereRadius();
			}
			// Final fallback for projectiles with neither
			if (ProjHitRadius <= 0.f)
			{
				ProjHitRadius = 10.f;
			}

			// Optimize Search Area — expanded to 350 to cover dodge-speed targets
			// (1700 u/s * 60ms = 102u, plus capsule radius)
			FVector MinVec = CatchupStart.ComponentMin(CatchupEnd);
			FVector MaxVec = CatchupStart.ComponentMax(CatchupEnd);
			FBox PathBounds(MinVec, MaxVec);
			for (const FVector& Point : Arc.Points) PathBounds += Point;
			PathBounds = PathBounds.ExpandBy(350.0f);

			// CatchupTickDelta is already capped by ProjectilePredictionCapMs (120ms -> 60ms half-RTT).
			// No additional cap needed.
			float RewindTime = CatchupTickDelta;
			bool bHitRegistered = false;

			// =========================================================================
			// MULTI-TIME-SAMPLE REWIND CHECK
			//
			// Same pattern as hitscan (HitScanTrace lines 1378-1454): if the primary
			// rewind time misses, try nearby timestamps. This handles clock drift and
			// SavedPosition gaps without expanding hitboxes (no ghost hits).
			// =========================================================================
			static const float RewindOffsets[] = { 0.0f, 0.015f, -0.015f, 0.030f, -0.030f };
			static const int32 NumRewindSamples = ARRAY_COUNT(RewindOffsets);

			for (int32 SampleIdx = 0; SampleIdx < NumRewindSamples && !bHitRegistered; ++SampleIdx)
			{
				NCProjectileArc::FContact Contact;
				float SampleRewindTime = FMath::Max(0.0f, RewindTime + RewindOffsets[SampleIdx]);
				// Skip duplicate zero-offset samples
				if (SampleIdx > 0 && SampleRewindTime <= 0.0f) continue;

				for (FConstPawnIterator It = GetWorld()->GetPawnIterator(); It; ++It)
				{
					AUTCharacter* Target = Cast<AUTCharacter>(*It);

					if (Target && Target != UTOwner && !Target->IsDead() &&
						PathBounds.IsInside(Target->GetActorLocation()))
					{
						// Skip teammates
						if (GS && GS->OnSameTeam(UTOwner, Target)) continue;

						// 1. REWIND: Where was the target when the client fired?
						FVector RewoundLoc = Target->GetRewindLocation(SampleRewindTime);

						// 2. GEOMETRY: Construct Rewound Capsule centerline
						float CapRadius = Target->GetCapsuleComponent()->GetScaledCapsuleRadius();
						float CapHeight = Target->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();

						// Posture at the REWOUND moment, not now: a target who started a
						// floor slide between the client's shot and this validation must be
						// tested with the same slide-grace envelope hitscan uses, or the
						// shrunken live capsule turns their rendered torso into a false
						// miss. Mutates RewoundLoc/CapHeight in place; no-op unless sliding.
						ApplySlidePostureForValidation(Target, SampleRewindTime, RewoundLoc, CapHeight);

						FVector CapsuleTop = RewoundLoc + FVector(0, 0, CapHeight - CapRadius);
						FVector CapsuleBot = RewoundLoc - FVector(0, 0, CapHeight - CapRadius);

						if (bArc)
						{
							Arc.Consider(Target, CapsuleBot, CapsuleTop, CapRadius + ProjHitRadius, Contact);
							continue;
						}

						// 3. MATH: Find closest points between projectile path and capsule centerline
						FVector PointOnPath, PointOnCapsule;
						FMath::SegmentDistToSegmentSafe(
							CatchupStart, CatchupEnd,
							CapsuleBot, CapsuleTop,
							PointOnPath, PointOnCapsule
						);

						float DistSqr = FVector::DistSquared(PointOnPath, PointOnCapsule);

						// 4. COLLISION CHECK: exact capsule dimensions (no expansion)
						float CombinedRadius = CapRadius + ProjHitRadius;

						if (DistSqr < (CombinedRadius * CombinedRadius))
						{
							FVector DirToPath = (PointOnPath - PointOnCapsule).GetSafeNormal();
							FVector HitLocation = PointOnCapsule + (DirToPath * CapRadius);
							FVector HitNormal = (CatchupStart - CatchupEnd).GetSafeNormal();

							// ProcessHit handles all projectile types correctly:
							// direct damage (flak: FUTPointDamageEvent) and
							// splash damage (rockets: FUTRadialDamageEvent)
							NewProjectile->ProcessHit(Target, Target->GetCapsuleComponent(), HitLocation, HitNormal);

							bHitRegistered = true;
							break;
						}
					}
				}
				if (Contact.Target)
				{
					if (!Arc.Clear(NewProjectile, UTOwner, Contact)) break;
					// Direct damage reads the current velocity. Keep ProcessHit in
					// charge of ignoring contacts and applying damage exactly once.
					auto* Motion = NewProjectile->ProjectileMovement;
					const FVector BeforeHit = Motion->Velocity;
					Motion->Velocity = Contact.Velocity;
					Motion->UpdateComponentVelocity();
					NewProjectile->ProcessHit(Contact.Target, Contact.Target->GetCapsuleComponent(), Contact.Center, Contact.Normal);
					bHitRegistered = NewProjectile->IsPendingKillPending() || NewProjectile->bExploded;
					if (!bHitRegistered)
					{
						Motion->Velocity = BeforeHit;
						Motion->UpdateComponentVelocity();
						break; // Ignored contact. Let normal movement run from the muzzle.
					}
					// UT replicates the actor location for the tear-off explosion.
					// Move only an inert shell so this cannot trigger another hit.
					if (!NewProjectile->IsPendingKillPending() && !NewProjectile->GetActorEnableCollision())
						NewProjectile->SetActorLocation(Contact.Center, false, nullptr, ETeleportType::TeleportPhysics);
				}
			}

			// Only fast-forward if we didn't hit a rewound target
			if (!bHitRegistered)
			{
				const float ScaledDelta = CatchupTickDelta * NewProjectile->CustomTimeDilation;

				// FIX: Only tick ProjectileMovement, NOT TickActor.
				// TickActor ticks all components (including ProjectileMovement), so calling
				// both TickActor + TickComponent moves the projectile at 2x speed, causing
				// tunneling and overshooting. ProjectileMovement::TickComponent handles
				// substeps internally via MaxSimulationTimeStep.
				NewProjectile->ProjectileMovement->MaxSimulationTimeStep = 1.f / 240.f;
				NewProjectile->ProjectileMovement->TickComponent(ScaledDelta, LEVELTICK_All, nullptr);
				NewProjectile->SetForwardTicked(true);

				// =========================================================================
				// POST-FAST-FORWARD OVERLAP CHECK
				//
				// Catches mid-range hits where the spawn-time rewind check missed because
				// the projectile hadn't reached the target yet. Now that the projectile has
				// been fast-forwarded, check if its new position overlaps a rewound capsule.
				// Uses exact capsule dimensions (no expansion) — just checks at a new point.
				// =========================================================================
				// The shell preview already includes the endpoint. Do not retry
				// a blocked arc at the new position after the real movement sweep.
				FVector PostTickLoc = NewProjectile->GetActorLocation();
				for (FConstPawnIterator It = GetWorld()->GetPawnIterator(); !bArc && It; ++It)
				{
					AUTCharacter* Target = Cast<AUTCharacter>(*It);
					if (Target && Target != UTOwner && !Target->IsDead())
					{
						if (GS && GS->OnSameTeam(UTOwner, Target)) continue;

						FVector RewoundLoc = Target->GetRewindLocation(RewindTime);
						float CapRadius = Target->GetCapsuleComponent()->GetScaledCapsuleRadius();
						float CapHeight = Target->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();

						// Same slide-posture correction as the spawn sweep above.
						ApplySlidePostureForValidation(Target, RewindTime, RewoundLoc, CapHeight);

						// Point-to-capsule distance check
						FVector CapsuleTop = RewoundLoc + FVector(0, 0, CapHeight - CapRadius);
						FVector CapsuleBot = RewoundLoc - FVector(0, 0, CapHeight - CapRadius);
						FVector ClosestOnCapsule = FMath::ClosestPointOnSegment(PostTickLoc, CapsuleBot, CapsuleTop);
						float DistSqr = FVector::DistSquared(PostTickLoc, ClosestOnCapsule);

						float CombinedRadius = CapRadius + ProjHitRadius;
						if (DistSqr < (CombinedRadius * CombinedRadius))
						{
							FVector DirToProj = (PostTickLoc - ClosestOnCapsule).GetSafeNormal();
							FVector HitLocation = ClosestOnCapsule + (DirToProj * CapRadius);
							FVector HitNormal = -CatchupVelocity.GetSafeNormal();

							NewProjectile->ProcessHit(Target, Target->GetCapsuleComponent(), HitLocation, HitNormal);
							bHitRegistered = true;
							break;
						}
					}
				}

				if (bHitRegistered)
				{
					return nullptr;
				}

				// Subtract the fast-forward time from the projectile's remaining
				// lifespan so its total flight matches what it would have been
				// without the catchup. Clamped to a 0.1s floor so a heavily
				// fast-forwarded projectile (e.g., spawned during a server stall
				// where CatchupTickDelta > original lifespan) doesn't expire on
				// the same frame it spawned, and never goes negative — engine
				// behavior on negative LifeSpan is treated as "never expire" in
				// some paths, which would leak immortal projectiles.
				if (NewProjectile->GetLifeSpan() > 0.f)
				{
					const float Remaining = NewProjectile->GetLifeSpan() - CatchupTickDelta;
					NewProjectile->SetLifeSpan(FMath::Max(0.1f, Remaining));
				}
			}
			else
			{
				// Hit registered via rewind check - projectile already processed
				return nullptr;
			}
		}
		else
		{
			NewProjectile->SetForwardTicked(false);
		}
	}
	// ----------------------------------------
	// 7) CLIENT: Setup fake projectile
	// ----------------------------------------
    /*
    else
    {
        NewProjectile->InitFakeProjectile(OwningPlayer);

        // Shock cores need pristine trajectories - don't mess with their lifespan
        // or track them for fake projectile confirmation
        if (!bIsShockCore)
        {
            
            if (CatchupTickDelta > 0.f)
            {
                //NewProjectile->SetLifeSpan(
                //    FMath::Min(NewProjectile->GetLifeSpan(), 2.f * FMath::Max(0.f, CatchupTickDelta))
                //);
                float PingSeconds = (OwningPlayer->PlayerState) ? OwningPlayer->PlayerState->ExactPing * 0.001f : 0.0f;
                NewProjectile->SetLifeSpan(PingSeconds + 0.10f);
            }
            

            PendingFakeProjectile = NewProjectile;
            PendingFakeProjectileEventIndex = ClientFireEventIndex.IsValidIndex(CurrentFireMode)
                ? ClientFireEventIndex[CurrentFireMode] : -1;
        }
    }
    */
else
{
    NewProjectile->InitFakeProjectile(OwningPlayer);

    if (CapturedFireMode == 1 && bIsFlakShell)
    {
        if (auto* Shell = Cast<AUTPlusProj_FlakShell>(NewProjectile))
            Shell->MarkPrediction(this, CapturedEventIndex);
    }

    // Track against the immutable logical shot captured before any high-ping delay.
    // CurrentFireMode and ClientFireEventIndex may have moved on while the timer slept.
    PendingFakeProjectiles.Add(FPendingFakeProjectile(NewProjectile, CapturedEventIndex, CapturedFireMode));

    // Cleanup: Remove stale entries (destroyed projectiles or old indices)
    // Keep array from growing indefinitely
    for (int32 i = PendingFakeProjectiles.Num() - 1; i >= 0; i--)
    {
        if (!PendingFakeProjectiles[i].Projectile.IsValid())
        {
            PendingFakeProjectiles.RemoveAt(i);
        }
    }

    // Safety cap - if somehow we have too many pending, trim oldest
    while (PendingFakeProjectiles.Num() > 10)
    {
        PendingFakeProjectiles.RemoveAt(0);
    }
}



	return NewProjectile;
}




void AUTWeaponFix::FireInstantHit(bool bDealDamage, FHitResult* OutHit)
{
    // COMPLETE REIMPLEMENTATION - Don't call Super!
    // Calculate aim ONCE and use those values throughout

    checkSlow(InstantHitInfo.IsValidIndex(CurrentFireMode));

    // 1. Calculate aim ONCE - these values will be used for the entire function
    const FVector SpawnLocation = GetFireStartLoc();
    const FRotator SpawnRotation = GetAdjustedAim(SpawnLocation);
    const FVector FireDir = SpawnRotation.Vector();
    const FVector EndTrace = SpawnLocation + FireDir * InstantHitInfo[CurrentFireMode].TraceRange;

    // DEBUG: Log what we calculated


    // 2. Do the hit trace
    FHitResult Hit;
    AUTPlayerController* UTPC = UTOwner ? Cast<AUTPlayerController>(UTOwner->Controller) : nullptr;
    AUTPlayerState* PS = (UTOwner && UTOwner->Controller) ? Cast<AUTPlayerState>(UTOwner->Controller->PlayerState) : nullptr;
    float PredictionTime = GetHitValidationPredictionTime();
    HitScanTrace(SpawnLocation, EndTrace, InstantHitInfo[CurrentFireMode].TraceHalfSize, Hit, PredictionTime);



    // --------------------------------------------------------------------------
// START DEBUG LOGGING
// --------------------------------------------------------------------------
    if (Role == ROLE_Authority)
    {
        // Case 1: Client claimed a hit, but Server disagrees
        if (ReceivedHitScanHitChar != nullptr && Hit.Actor != ReceivedHitScanHitChar)
        {
            // Calculate how close the shot actually came on the Server
            float ClosestDist = 9999.f;
            FVector ClosestPointOnRay, ClosestPointOnCapsule;

            // Rewind the claimed target to where the Server thinks it was
            FVector RewoundLoc = ReceivedHitScanHitChar->GetRewindLocation(PredictionTime);
            float CapRadius = ReceivedHitScanHitChar->GetCapsuleComponent()->GetScaledCapsuleRadius();
            float CapHeight = ReceivedHitScanHitChar->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();

            // Math: Distance between the Shot Ray and the Rewound Capsule Segment
            FVector CapsuleSegTop = RewoundLoc + FVector(0, 0, CapHeight - CapRadius);
            FVector CapsuleSegBot = RewoundLoc - FVector(0, 0, CapHeight - CapRadius);

            FMath::SegmentDistToSegmentSafe(
                SpawnLocation, EndTrace,
                CapsuleSegBot, CapsuleSegTop,
                ClosestPointOnRay, ClosestPointOnCapsule
            );

            ClosestDist = FVector::Dist(ClosestPointOnRay, ClosestPointOnCapsule);
            float MissMargin = ClosestDist - CapRadius; // How far off the "skin" of the capsule
            /*
            UE_LOG(LogUTWeaponFix, Warning, TEXT("[DEBUG] HIT REJECTED! Client Claimed: %s | Server Hit: %s | RewindTime: %.3fms | Missed Capsule By: %.2f units"),
                *ReceivedHitScanHitChar->GetName(),
                Hit.Actor.Get() ? *Hit.Actor->GetName() : TEXT("None"),
                PredictionTime * 1000.f,
                MissMargin); 
			*/
        }

        // Case 2: Ghost Miss (Both missed, but maybe it was close?)
        // Useful for checking if your Rewind Math is aligning the hitbox correctly
        else if (ReceivedHitScanHitChar == nullptr && Hit.Actor == nullptr)
        {
            // Scan for nearest player to see how close we were
            float BestDist = 9999.f;
            AUTCharacter* NearestChar = nullptr;

            for (FConstPawnIterator It = GetWorld()->GetPawnIterator(); It; ++It)
            {
                AUTCharacter* TestChar = Cast<AUTCharacter>(*It);
                if (TestChar && TestChar != UTOwner && !TestChar->IsDead())
                {
                    FVector TestRewind = TestChar->GetRewindLocation(PredictionTime);
                    // Simple point-to-line check for debug speed
                    float Dist = FMath::PointDistToLine(TestRewind, EndTrace - SpawnLocation, SpawnLocation);
                    if (Dist < BestDist) { BestDist = Dist; NearestChar = TestChar; }
                }
            }

            if (NearestChar && BestDist < 80.0f) // Only log if reasonably close (e.g. < 80 units)
            {
                //UE_LOG(LogUTWeaponFix, Log, TEXT("[DEBUG] NEAR MISS. Nearest: %s | Dist: %.2f | RewindTime: %.3fms"),
                //    *NearestChar->GetName(), BestDist, PredictionTime * 1000.f);
            }
        }
    }



    // 3. Check for headshot (using the SAME SpawnLocation and FireDir)
    // bLastUnclaimedRenderDemoted: HitScanTrace demoted this ray's pawn hit at
    // the render check — the head-sphere fallback must not resurrect it.
    if (UTPC && bCheckHeadSphere && !bLastUnclaimedRenderDemoted &&
        (Cast<AUTCharacter>(Hit.Actor.Get()) == nullptr) &&
        ((Spread.Num() <= GetCurrentFireMode()) || (Spread[GetCurrentFireMode()] == 0.f)) &&
        (UTOwner->GetVelocity().IsNearlyZero() || bCheckMovingHeadSphere))
    {
        AUTCharacter* AltTarget = Cast<AUTCharacter>(UUTGameplayStatics::ChooseBestAimTarget(
            UTPC, SpawnLocation, FireDir, 0.7f, (Hit.Location - SpawnLocation).Size(),
            150.f, AUTCharacter::StaticClass()));
        if (IsLiveHitscanTarget(AltTarget) && IsServerRateTargetHistoryValid(AltTarget, PredictionTime) &&
            (AltTarget->GetVelocity().IsNearlyZero() || bCheckMovingHeadSphere) &&
            AltTarget->IsHeadShot(SpawnLocation, FireDir, 1.1f, UTOwner, PredictionTime) &&
            NCFrameAllowHead(this, AltTarget, AltTarget->GetHeadLocation(PredictionTime),
                1.1f * AltTarget->HeadRadius * AltTarget->HeadScale))
        {
            Hit = FHitResult(AltTarget, AltTarget->GetCapsuleComponent(),
                SpawnLocation + FireDir * ((AltTarget->GetHeadLocation() - SpawnLocation).Size() -
                    AltTarget->GetCapsuleComponent()->GetUnscaledCapsuleRadius()), -FireDir);
        }
    }

    // 4. Server-side processing
    if (Role == ROLE_Authority)
    {
        if (PS && (ShotsStatsName != NAME_None))
        {
            PS->ModifyStatsValue(ShotsStatsName, 1);
        }
        UTOwner->SetFlashLocation(Hit.Location, CurrentFireMode);
        UTOwner->SetFlashExtra(0, CurrentFireMode);
        UTOwner->ForceNetUpdate();
        // Bot warnings
        if (UTPC != nullptr)
        {
            APawn* PawnTarget = Cast<APawn>(Hit.Actor.Get());
            if (PawnTarget != nullptr)
            {
                // DON'T cache this! That's what causes the ghost hits
                // UTPC->LastShotTargetGuess = PawnTarget;
            }
            if (bDealDamage && PawnTarget != nullptr)
            {
                AUTBot* EnemyBot = Cast<AUTBot>(PawnTarget->Controller);
                if (EnemyBot != nullptr)
                {
                    EnemyBot->ReceiveInstantWarning(UTOwner, FireDir);
                }
            }
        }
        else if (bDealDamage)
        {
            AUTBot* B = Cast<AUTBot>(UTOwner->Controller);
            if (B != nullptr)
            {
                APawn* PawnTarget = Cast<APawn>(Hit.Actor.Get());
                if (PawnTarget == nullptr)
                {
                    PawnTarget = Cast<APawn>(B->GetTarget());
                }
                if (PawnTarget != nullptr)
                {
                    AUTBot* EnemyBot = Cast<AUTBot>(PawnTarget->Controller);
                    if (EnemyBot != nullptr)
                    {
                        EnemyBot->ReceiveInstantWarning(UTOwner, FireDir);
                    }
                }
            }
        }
    }
    else
    {
        // CLIENT SIDE:
        // If we have prediction time (delayed shot), queue the effect.
        if (PredictionTime > 0.f)
        {
            PlayPredictedImpactEffects(Hit.Location);
        }
        // If Prediction is 0 (Instant Hit / Your Setup), set it NOW.
        // This was missing! Without this, the local beam never draws.
        else
        {
            UTOwner->SetFlashLocation(Hit.Location, CurrentFireMode);
        }
    }
    // 5. Deal damage
    AUTCharacter* HitCharacter = Cast<AUTCharacter>(Hit.Actor.Get());
    if (Hit.Actor != nullptr && Hit.Actor->bCanBeDamaged && bDealDamage &&
        (HitCharacter == nullptr || IsLiveHitscanTarget(HitCharacter)))
    {
        // Only a pawn is a landed hit. Anything else damageable (a shock core
        // detonated for a combo, a rocket shot down, forcefields, glass,
        // destructibles) still takes the damage below but earns no accuracy
        // credit. Same rule in every hitscan credit site (cone sweep below,
        // UTPlusSniper, link beam, UTWeap_LinkGun_Plus).
        if ((Role == ROLE_Authority) && PS && (HitsStatsName != NAME_None)
            && Cast<APawn>(Hit.Actor.Get()) != nullptr)
        {
            PS->ModifyStatsValue(HitsStatsName, 1);
        }
        // Cache impact point for ServerShield hitbox analysis (server only, read in ModifyDamage)
        LastHitscanImpactPoint = Hit.ImpactPoint;
        OnHitScanDamage(Hit, FireDir);
        Hit.Actor->TakeDamage(InstantHitInfo[CurrentFireMode].Damage,
            FUTPointDamageEvent(InstantHitInfo[CurrentFireMode].Damage, Hit, FireDir,
                InstantHitInfo[CurrentFireMode].DamageType, FireDir * GetImpartedMomentumMag(Hit.Actor.Get())),
            UTOwner->Controller, this);
    }

    NCFireDiagnostics::Hitscan(this, CurrentFireMode, Hit, bDealDamage);
    if (OutHit != nullptr)
    {
        *OutHit = Hit;
    }

    // 6. Clear caches
    if (UTOwner)
    {
        if (UTPC)
        {
            UTPC->LastShotTargetGuess = nullptr;
        }
        TargetedCharacter = nullptr;
    }
}


void AUTWeaponFix::DetachFromOwner_Implementation()
{
    NCFireAnchor::InvalidateWeapon(this);
	StopShockInputTrace();
	ClearDeferredEquipFireContext(true, TEXT("detach"));
    ClearDeferredActiveState();
    GetWorldTimerManager().ClearTimer(DelayedPutDownHandle);
	ClearFireEventsFixed();
	ClearDelayedFlakFakeProjectiles();
    // Safety: Kill timers if the weapon is destroyed or dropped
    for (int32 i = 0; i < 2; i++)
    {
        GetWorldTimerManager().ClearTimer(RetryFireHandle[i]);
        bBufferedClickPending[i] = false;
    }
    ScopedTransactionalAimWeapons.Remove(this);
    CachedTransactionalRotation = FRotator::ZeroRotator;
    ClearPendingFakeProjectiles();
	DestroyFirstPersonHologramDepthMesh();
    // Call the base class implementation (which does the unregistering/holstering logic you pasted)
    Super::DetachFromOwner_Implementation();
}




bool AUTWeaponFix::PutDown()
{
    NCFireDiagnostics::Record(this, TEXT("SWITCH_ATTEMPT"), CurrentFireMode, INDEX_NONE, 0, FString(), TEXT("state"));
    // NOTE: Do NOT clear DeferredActiveStateHandle here.
    // The deferred timer keeps us in FiringState so Super::PutDown() routes to
    // UUTWeaponStateFiring_Transactional::PutDown(), which has cooldown-aware
    // weapon switch timing. Clearing it would bypass that logic.
    // The timer firing later is harmless — DeferredGotoActiveState guards against
    // running in wrong states (UnequippingState, InactiveState, ActiveState).
    // 1. Try to put the weapon down via the base class
    bool bPutDownResult = Super::PutDown();
    NCFireDiagnostics::Record(this, TEXT("SWITCH_RESULT"), CurrentFireMode, INDEX_NONE, 0,
        bPutDownResult ? TEXT("accepted=1") : TEXT("accepted=0"), TEXT("state"));
    // 2. If it succeeded, kill the timers immediately.
    // This prevents the "Backpack Fire" bug where a buffered shot 
    // goes off 0.1s after you switched weapons.
    if (bPutDownResult)
    {
        NCFireAnchor::InvalidateWeapon(this);
		StopShockInputTrace();
		ClearDeferredEquipFireContext(true, TEXT("switch_before_commit"));
		// The original fixed fire RPCs are Reliable. Stop only NetcodePlus's
		// application-level retry copies at the outgoing equip boundary.
		ClearFireEventsFixed();

        // If we have a Retry Timer running, it means the user is holding Fire 
        // waiting for cooldown. Since we are putting this gun away, we must 
        // tell the Pawn "User is holding fire" so the NEXT gun picks it up.
        if (UTOwner)
        {
            for (int32 i = 0; i < 2; i++)
            {
                if (GhostFix())
                {
                    // GHOST FIX: carry the REAL held state across the switch instead of
                    // graduating a stale cooldown-retry. Locally-controlled (client / listen
                    // host): held -> new weapon auto-fires (feature kept); tap/released ->
                    // cleared, no phantom rocket. Dedicated-server remote players: PendingFire
                    // is owned by Server{Start,Stop}FireFixed, never graduated here.
                    if (UTOwner->IsLocallyControlled())
                    {
                        UTOwner->SetPendingFire(i, bFireHeldByPlayer[i]);
                    }
                    if (FireDbg())
                    {
                        UE_LOG(LogUTWeaponFix, Warning, TEXT("[FireDbg] PutDown graduate mode=%d role=%d local=%d held=%d retryActive=%d -> pending=%d"),
                            i, (int32)Role, (UTOwner->IsLocallyControlled() ? 1 : 0),
                            (bFireHeldByPlayer[i] ? 1 : 0),
                            (GetWorldTimerManager().IsTimerActive(RetryFireHandle[i]) ? 1 : 0),
                            (UTOwner->IsPendingFire(i) ? 1 : 0));
                    }
                }
                else if (GetWorldTimerManager().IsTimerActive(RetryFireHandle[i]))
                {
                    // LEGACY (ncp.GhostFix=0): graduate the local retry timer to a Pawn flag.
                    // A cross-mode retry reaches PutDown only while its physical press is
                    // still live: genuine StopFire clears this timer unconditionally. Transfer
                    // it HERE, at the actual switch boundary, instead of at retry-arm time;
                    // that prevents ActiveState from bypassing the target mode's cooldown when
                    // no weapon switch occurs. Buffered clicks are spent input and never carry.
                    if (!bBufferedClickPending[i])
                    {
                        UTOwner->SetPendingFire(i, true);
                        UE_LOG(LogUTWeaponFix, Verbose,
                            TEXT("PutDown: Transferring %s Retry %d to Pawn PendingFire"),
                            bCrossModeRetryArmed[i] ? TEXT("cross-mode") : TEXT("cooldown"), i);
                    }
                    else if (FireDbg())
                    {
                        UE_LOG(LogUTWeaponFix, Warning,
                            TEXT("[FireDbg] PutDown SKIP graduation of buffered click mode=%d"), i);
                    }
                }
            }
        }
        // A) Kill any pending retry timers (a buffered click dies with the switch)
        for (int32 i = 0; i < 2; i++)
        {
            GetWorldTimerManager().ClearTimer(RetryFireHandle[i]);
            bBufferedClickPending[i] = false;
        }
        ScopedTransactionalAimWeapons.Remove(this);
        CachedTransactionalRotation = FRotator::ZeroRotator;
        // B) Reset the Gatekeeper Flags
        // This fixes the "Jam" bug where the weapon remembers it was firing Mode 1.
        CurrentlyFiringMode = 255;
        // C) Clear Replication Flags
        // Ensures the server state is clean for this weapon instance.
        for (int32 i = 0; i < FireModeActiveState.Num(); i++)
        {
            FireModeActiveState[i] = 0;
        }
        // --- FIX: CLEAR PAWN INPUT ---
            // This stops the "PendingFire" flag from bleeding into the next weapon
            // causing it to auto-fire immediately upon equip.
        //if (UTOwner)
        //{
        //    UTOwner->SetPendingFire(0, false);
        //    UTOwner->SetPendingFire(1, false);
        //}
    }
    return bPutDownResult;
}


void AUTWeaponFix::FireCone()
{
    //UE_LOG(LogUTWeapon, Verbose, TEXT("%s::FireCone()"), *GetName());

    checkSlow(InstantHitInfo.IsValidIndex(CurrentFireMode));
    checkSlow(InstantHitInfo[CurrentFireMode].ConeDotAngle > 0.0f);

    const FVector SpawnLocation = GetFireStartLoc();
    const FRotator SpawnRotation = GetAdjustedAim(SpawnLocation);
    const FVector FireDir = SpawnRotation.Vector();
    const FVector EndTrace = SpawnLocation + FireDir * InstantHitInfo[CurrentFireMode].TraceRange;

    AUTPlayerController* UTPC = UTOwner ? Cast<AUTPlayerController>(UTOwner->Controller) : NULL;
    AUTPlayerState* PS = (UTOwner && UTOwner->Controller) ? Cast<AUTPlayerState>(UTOwner->Controller->PlayerState) : NULL;
    AUTGameState* GS = GetWorld()->GetGameState<AUTGameState>();

    // --- FIX START ---
    // Use custom prediction time logic (Transactional 120ms cap logic)
    float PredictionTime = GetHitValidationPredictionTime();
    // --- FIX END ---

    // --- FIX START ---
    // Use DefaultResponseParam instead of the private global 'WorldResponseParams'
    FCollisionResponseParams TraceResponseParams = FCollisionResponseParams::DefaultResponseParam;
    // --- FIX END ---

    TraceResponseParams.CollisionResponse.SetResponse(COLLISION_PROJECTILE_SHOOTABLE, ECR_Block);
    TArray<FOverlapResult> OverlapHits;
    TArray<FHitResult> RealHits;
    GetWorld()->OverlapMultiByChannel(OverlapHits, SpawnLocation, FQuat::Identity, COLLISION_TRACE_WEAPONNOCHARACTER, FCollisionShape::MakeSphere(InstantHitInfo[CurrentFireMode].TraceRange));
    for (const FOverlapResult& Overlap : OverlapHits)
    {
        // Characters are validated exactly once by the rewind-aware pawn pass
        // below. In particular, never let a retained corpse's mesh/component
        // re-enter through this generic shootable-object overlap.
        if (Overlap.GetActor() != nullptr &&
            Cast<AUTCharacter>(Overlap.GetActor()) == nullptr)
        {
            FVector ObjectLoc = Overlap.GetComponent()->Bounds.Origin;
            if (((ObjectLoc - SpawnLocation).GetSafeNormal() | FireDir) >= InstantHitInfo[CurrentFireMode].ConeDotAngle)
            {
                bool bClear;
                int32 Retries = 2;
                FCollisionQueryParams QueryParams(NAME_None, true, UTOwner);
                do
                {
                    FHitResult Hit;
                    if (InstantHitInfo[CurrentFireMode].TraceHalfSize <= 0.0f)
                    {
                        bClear = !GetWorld()->LineTraceSingleByChannel(Hit, SpawnLocation, ObjectLoc, COLLISION_TRACE_WEAPONNOCHARACTER, QueryParams, TraceResponseParams);
                    }
                    else
                    {
                        bClear = !GetWorld()->SweepSingleByChannel(Hit, SpawnLocation, ObjectLoc, FQuat::Identity, COLLISION_TRACE_WEAPONNOCHARACTER, FCollisionShape::MakeSphere(InstantHitInfo[CurrentFireMode].TraceHalfSize), QueryParams, TraceResponseParams);
                    }
                    if (bClear || Hit.GetActor() == nullptr || !ShouldTraceIgnore(Hit.GetActor()))
                    {
                        break;
                    }
                    else
                    {
                        QueryParams.AddIgnoredActor(Hit.GetActor());
                    }
                } while (Retries-- > 0);
                if (bClear)
                {
                    // trace only against target to get good hit info
                    FHitResult Hit;
                    if (!Overlap.GetComponent()->LineTraceComponent(Hit, SpawnLocation, ObjectLoc, FCollisionQueryParams(NAME_None, true, UTOwner)))
                    {
                        Hit = FHitResult(Overlap.GetActor(), Overlap.GetComponent(), ObjectLoc, -FireDir);
                    }
                    RealHits.Add(Hit);
                }
            }
        }
    }
    // do characters separately to handle forward prediction
    for (FConstPawnIterator Iterator = GetWorld()->GetPawnIterator(); Iterator; ++Iterator)
    {
        AUTCharacter* Target = Cast<AUTCharacter>(*Iterator);
        if (Target != UTOwner && IsLiveHitscanTarget(Target) &&
            (bTeammatesBlockHitscan || !GS || !GS->OnSameTeam(UTOwner, Target)))
        {
            // find appropriate rewind position, and test against trace from StartLocation to Hit.Location
            // NOTE: This uses GetRewindLocation, which in your Character override respects 'PredictionTime' on the server
            FVector TargetLocation = ((PredictionTime > 0.f) && (Role == ROLE_Authority)) ? Target->GetRewindLocation(PredictionTime) : Target->GetActorLocation();

            const FVector Diff = TargetLocation - SpawnLocation;
            if (Diff.Size() <= InstantHitInfo[CurrentFireMode].TraceRange && (Diff.GetSafeNormal() | FireDir) >= InstantHitInfo[CurrentFireMode].ConeDotAngle)
            {
                // now see if trace would hit the capsule
                float CollisionHeight = Target->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
                ApplySlidePostureForValidation(Target,
                    ((PredictionTime > 0.f) && (Role == ROLE_Authority)) ? PredictionTime : 0.f,
                    TargetLocation, CollisionHeight);
                float CollisionRadius = Target->GetCapsuleComponent()->GetScaledCapsuleRadius();
                const float CapsuleSurfaceRadius =
                    FMath::Min(CollisionRadius, CollisionHeight);

                bool bHitTarget = false;
                FVector ClosestPoint(0.f);
                FVector ClosestCapsulePoint = TargetLocation;
                if (CollisionRadius >= CollisionHeight)
                {
                    ClosestPoint = TargetLocation;
                }
                else
                {
                    FVector CapsuleSegment = FVector(0.f, 0.f, CollisionHeight - CollisionRadius);
                    FMath::SegmentDistToSegmentSafe(SpawnLocation, TargetLocation, TargetLocation - CapsuleSegment, TargetLocation + CapsuleSegment, ClosestPoint, ClosestCapsulePoint);
                }
                // first find proper hit location on surface of capsule
                float ClosestDistSq = (ClosestPoint - ClosestCapsulePoint).SizeSquared();
                float BackDist = FMath::Sqrt(FMath::Max(0.f,
                    CapsuleSurfaceRadius * CapsuleSurfaceRadius - ClosestDistSq));
                const FVector HitLocation = ClosestPoint + BackDist * (SpawnLocation - EndTrace).GetSafeNormal();

                bool bClear;
                int32 Retries = 2;
                FCollisionQueryParams QueryParams(NAME_None, true, UTOwner);
                do
                {
                    FHitResult Hit;
                    if (InstantHitInfo[CurrentFireMode].TraceHalfSize <= 0.0f)
                    {
                        bClear = !GetWorld()->LineTraceTestByChannel(SpawnLocation, HitLocation, COLLISION_TRACE_WEAPONNOCHARACTER, QueryParams, TraceResponseParams);
                    }
                    else
                    {
                        bClear = !GetWorld()->SweepTestByChannel(SpawnLocation, HitLocation, FQuat::Identity, COLLISION_TRACE_WEAPONNOCHARACTER, FCollisionShape::MakeSphere(InstantHitInfo[CurrentFireMode].TraceHalfSize), QueryParams, TraceResponseParams);
                    }
                    if (bClear || Hit.GetActor() == nullptr || !ShouldTraceIgnore(Hit.GetActor()))
                    {
                        break;
                    }
                    else
                    {
                        QueryParams.AddIgnoredActor(Hit.GetActor());
                    }
                } while (Retries-- > 0);
                if (bClear)
                {
                    FHitResult* NewHit = new(RealHits) FHitResult;
                    NewHit->Location = HitLocation;
                    NewHit->Normal = (EndTrace - ClosestCapsulePoint).GetSafeNormal();
                    NewHit->ImpactNormal = NewHit->Normal;
                    NewHit->Actor = Target;
                    NewHit->bBlockingHit = true;
                    NewHit->Component = Target->GetCapsuleComponent();
                    NewHit->ImpactPoint = ClosestPoint; //FIXME
                    NewHit->Time = (ClosestPoint - SpawnLocation).Size() / (EndTrace - SpawnLocation).Size();
                }
            }
        }
    }
    RealHits.Sort([](const FHitResult& A, const FHitResult& B) { return A.Time < B.Time; });

    if (Role == ROLE_Authority)
    {
        if (PS && (ShotsStatsName != NAME_None))
        {
            PS->ModifyStatsValue(ShotsStatsName, 1);
        }
        //UTOwner->IncrementFlashCount(CurrentFireMode);
        // fix projectile spawning of flak shards for others
        FVector FlashLoc = RealHits.Num() > 0 ? RealHits[0].Location : EndTrace;
        UTOwner->SetFlashLocation(FlashLoc, CurrentFireMode);
        // warn bot target, if any
        if (UTPC != nullptr)
        {
            APawn* PawnTarget = RealHits.Num() > 0 ? Cast<APawn>(RealHits[0].Actor.Get()) : nullptr;
            if (PawnTarget != nullptr)
            {
                // UTPC->LastShotTargetGuess = PawnTarget; // Disabled for transactional accuracy
            }
            if (PawnTarget) // Added check to prevent crash if cast failed
            {
                AUTBot* EnemyBot = Cast<AUTBot>(PawnTarget->Controller);
                if (EnemyBot != nullptr)
                {
                    EnemyBot->ReceiveInstantWarning(UTOwner, FireDir);
                }
            }
        }
        else
        {
            AUTBot* B = Cast<AUTBot>(UTOwner->Controller);
            if (B != NULL)
            {
                APawn* PawnTarget = RealHits.Num() > 0 ? Cast<APawn>(RealHits[0].Actor.Get()) : nullptr;
                if (PawnTarget == NULL)
                {
                    PawnTarget = Cast<APawn>(B->GetTarget());
                }
                if (PawnTarget != nullptr)
                {
                    AUTBot* EnemyBot = Cast<AUTBot>(PawnTarget->Controller);
                    if (EnemyBot != nullptr)
                    {
                        EnemyBot->ReceiveInstantWarning(UTOwner, FireDir);
                    }
                }
            }
        }
    }
    for (const FHitResult& Hit : RealHits)
    {
        AUTCharacter* HitCharacter = Cast<AUTCharacter>(Hit.Actor.Get());
        if (UTOwner && Hit.Actor != NULL && Hit.Actor->bCanBeDamaged &&
            (HitCharacter == nullptr || IsLiveHitscanTarget(HitCharacter)))
        {
            // Pawns only — see FireInstantHit.
            if ((Role == ROLE_Authority) && PS && (HitsStatsName != NAME_None)
                && Cast<APawn>(Hit.Actor.Get()) != nullptr)
            {
                PS->ModifyStatsValue(HitsStatsName, 1);
            }
            Hit.Actor->TakeDamage(InstantHitInfo[CurrentFireMode].Damage, FUTPointDamageEvent(InstantHitInfo[CurrentFireMode].Damage, Hit, FireDir, InstantHitInfo[CurrentFireMode].DamageType, FireDir * GetImpartedMomentumMag(Hit.Actor.Get())), UTOwner->Controller, this);
        }
    }
    NCFireDiagnostics::Hitscan(this, CurrentFireMode, FHitResult(), Role == ROLE_Authority);

}





void AUTWeaponFix::PrepareConfiguredWeaponSkin()
{
	if (!bSkinsEnabled || UTOwner == nullptr)
	{
		ApplyResolvedWeaponSkin(nullptr);
		return;
	}

	// The replicated Character array is the acknowledgement for every viewer,
	// including the owner. Never let an unaccepted local config remain visible.
	ApplyResolvedWeaponSkin(FindWeaponSkinForClass(UTOwner->WeaponSkins, GetClass()));
}

uint32 AUTWeaponFix::GetWeaponSkinTargetSlotMask(FName WeaponSkinCustomizationTag,
	bool bFirstPersonMesh)
{
	// Verified in-editor (328-rc) by matching each shipped skin material's texture set
	// against the mesh slot it replaces:
	//   Flak — FlakVoid 1P M_Flak_Skin_Void01_P / 3P M_Flak_Skin_Void01 replace
	//     M_Flak_Gun_Inst / M_Flak_Gun_3P_Inst, and Flak_Cannon_1p AND _3p each carry
	//     that body material on slot 0 AND slot 1 -> {0,1} in both views.
	//   Lightning Gun — the one-material FALLBACK is asymmetric. PinkLG 1P
	//     MAT_INS_LG_Pink_E0_1p uses the PartTWO
	//     textures (T_LightingGunTwo_*), which Lightning_Gun_1p carries on slot 0.
	//     PinkLG 3P MAT_INS_LG_Pink_E1_3p uses the PartONE textures
	//     (T_LightingGun_one_*), which Lightning_Gun_3p carries on slot 1. The authored
	//     E0/E1 names are the element indices -> 1P {0}, 3P {1}. Writing the other slot
	//     would paint that section with the wrong part's textures. The resolved-skin
	//     layer expands exact PinkLG to {0,1} and supplies the complementary material.
	//   Everything else keeps stock behaviour: slot 0 only.
	// Normal skins do not write slots outside this base mask, so ammo counters, decals,
	// glass, and SetupSpecialMaterials()' Shock Rifle screen keep their originals. Slot
	// NAMES on these meshes are unreliable (scrambled/generic), which is why these are
	// explicit verified indices.
	static const FName NAME_FlakCannonSkins(TEXT("FlakCannon_Skins"));
	// Accept both legacy/current spellings while existing cooked content is harmonised.
	static const FName NAME_LGSkins(TEXT("LG_Skins"));
	static const FName NAME_LightningRifleSkins(TEXT("LightningRifle_Skins"));

	if (WeaponSkinCustomizationTag == NAME_FlakCannonSkins)
	{
		return 0x3u;
	}
	if (WeaponSkinCustomizationTag == NAME_LGSkins ||
		WeaponSkinCustomizationTag == NAME_LightningRifleSkins)
	{
		return bFirstPersonMesh ? 0x1u : 0x2u;
	}
	return 0x1u;
}

static bool UsesAuthenticInvisibilityMaterial(const UMaterialInterface* Material)
{
	static const FString InvisibilityBaseMaterialPath(
		TEXT("/Game/RestrictedAssets/Pickups/Powerups/Assets/M_Invis_Skin.M_Invis_Skin"));
	static const FString NCPInvisibilityBaseMaterialPath(
		TEXT("/Game/NetcodePlusOptional/M_Invis_SkinNCP.M_Invis_SkinNCP"));
	const UMaterial* const BaseMaterial = (Material != nullptr) ? Material->GetMaterial() : nullptr;
	if (BaseMaterial == nullptr)
	{
		return false;
	}

	const FString BaseMaterialPath = BaseMaterial->GetPathName();
	return BaseMaterialPath == InvisibilityBaseMaterialPath ||
		BaseMaterialPath == NCPInvisibilityBaseMaterialPath;
}

static bool UsesPickupHologramMaterial(const UMaterialInterface* Material)
{
	static const FString PickupHologramBaseMaterialPath(
		TEXT("/Game/RestrictedAssets/Weapons/Weapon_Base_Effects/Materials/M_HoloEffect.M_HoloEffect"));
	const UMaterial* const BaseMaterial = (Material != nullptr) ? Material->GetMaterial() : nullptr;
	return BaseMaterial != nullptr && BaseMaterial->GetPathName() == PickupHologramBaseMaterialPath;
}

static bool IsFirstPersonHologramWeaponSkin(const UUTWeaponSkin* Skin)
{
	if (Skin == nullptr)
	{
		return false;
	}

	// Exact allow-list: these DataAssets are clones of the established Invisible*
	// entries so their weapon class/tag compatibility and stock 3P material stay
	// intact. C++ replaces only their 1P material with the stock pickup hologram.
	const FString Path = Skin->GetPathName();
	return Path == TEXT("/Game/NetcodePlusOptional/GhostBio.GhostBio") ||
		Path == TEXT("/Game/NetcodePlusOptional/GhostFlak.GhostFlak") ||
		Path == TEXT("/Game/NetcodePlusOptional/GhostIGRifle.GhostIGRifle") ||
		Path == TEXT("/Game/NetcodePlusOptional/GhostLG.GhostLG") ||
		Path == TEXT("/Game/NetcodePlusOptional/GhostLinkElim.GhostLinkElim");
}

static UMaterialInterface* GetPickupHologramMaterial()
{
	static TWeakObjectPtr<UMaterialInterface> CachedMaterial;
	if (!CachedMaterial.IsValid())
	{
		// BP_UDamage supplies the inventory/mesh, while PowerupBase supplies this
		// lavender M_HoloEffect child for its unavailable pickup ghost. That is the
		// exact visual reference used for the five held-weapon variants.
		static const TCHAR* const MaterialPath =
			TEXT("/Game/RestrictedAssets/Weapons/Weapon_Base_Effects/Materials/M_HoloEffect_Powerup.M_HoloEffect_Powerup");
		CachedMaterial = LoadObject<UMaterialInterface>(nullptr, MaterialPath);
		if (!CachedMaterial.IsValid())
		{
			static bool bLoggedMissingMaterial = false;
			if (!bLoggedMissingMaterial)
			{
				bLoggedMissingMaterial = true;
				UE_LOG(LogUTWeaponFix, Warning,
					TEXT("First-person hologram material is missing: %s"), MaterialPath);
			}
		}
	}
	return CachedMaterial.Get();
}

static bool IsPinkLGWeaponSkin(const UUTWeaponSkin* Skin)
{
	static const FString PinkLGPath(TEXT("/Game/NetcodePlusOptional/PinkLG.PinkLG"));
	return Skin != nullptr && Skin->GetPathName() == PinkLGPath;
}

static uint32 MakeLowestMaterialSlotMask(int32 MaterialSlotCount)
{
	const int32 ClampedSlotCount = FMath::Clamp(MaterialSlotCount, 0,
		AUTWeaponFix::MaxWeaponSkinTargetSlots);
	return (ClampedSlotCount == AUTWeaponFix::MaxWeaponSkinTargetSlots)
		? MAX_uint32
		: ((ClampedSlotCount > 0) ? ((1u << ClampedSlotCount) - 1u) : 0u);
}

uint32 AUTWeaponFix::GetResolvedWeaponSkinTargetSlotMask(const UUTWeaponSkin* Skin,
	FName WeaponSkinCustomizationTag, bool bFirstPersonMesh, int32 MaterialSlotCount)
{
	if (IsFirstPersonHologramWeaponSkin(Skin))
	{
		// Ghost skins are deliberately first-person only. Returning zero for the
		// attachment path restores its captured stock materials, while every live
		// 1P slot participates in the hologram/depth pair.
		return (bFirstPersonMesh && GetPickupHologramMaterial() != nullptr)
			? MakeLowestMaterialSlotMask(MaterialSlotCount)
			: 0u;
	}

	const UMaterialInterface* const ViewMaterial = (Skin == nullptr)
		? nullptr
		: (bFirstPersonMesh ? Skin->FPSMaterial : Skin->Material);
	if ((UsesAuthenticInvisibilityMaterial(ViewMaterial) ||
		 (bFirstPersonMesh && UsesPickupHologramMaterial(ViewMaterial))) &&
		MaterialSlotCount > 0)
	{
		return MakeLowestMaterialSlotMask(MaterialSlotCount);
	}
	if (IsPinkLGWeaponSkin(Skin))
	{
		return MakeLowestMaterialSlotMask(FMath::Min(MaterialSlotCount, 2));
	}

	return GetWeaponSkinTargetSlotMask(WeaponSkinCustomizationTag, bFirstPersonMesh);
}

UMaterialInterface* AUTWeaponFix::GetResolvedWeaponSkinMaterialForSlot(
	const UUTWeaponSkin* Skin, bool bFirstPersonMesh, int32 MaterialSlot)
{
	if (IsFirstPersonHologramWeaponSkin(Skin))
	{
		return bFirstPersonMesh ? GetPickupHologramMaterial() : nullptr;
	}

	UMaterialInterface* const ViewMaterial = (Skin == nullptr)
		? nullptr
		: (bFirstPersonMesh ? Skin->FPSMaterial : Skin->Material);
	if (!IsPinkLGWeaponSkin(Skin) || UsesAuthenticInvisibilityMaterial(ViewMaterial))
	{
		return ViewMaterial;
	}

	// PinkLG's data asset supplies E0_1p and E1_3p. MutAnnouncers holds the cook
	// references for the opposite elements; load them only after mounted selection.
	if (bFirstPersonMesh && MaterialSlot == 1)
	{
		static const TCHAR* const MaterialPath =
			TEXT("/Game/Blueprints/UT+/UT+/UTPlusNew/MAT_INS_LG_Pink_E1_1p.MAT_INS_LG_Pink_E1_1p");
		UMaterialInstance* const Material =
			LoadObject<UMaterialInstance>(nullptr, MaterialPath);
		if (Material == nullptr)
		{
			static bool bLoggedMissingFirstPersonMaterial = false;
			if (!bLoggedMissingFirstPersonMaterial)
			{
				bLoggedMissingFirstPersonMaterial = true;
				UE_LOG(LogUTWeaponFix, Warning,
					TEXT("PinkLG missing E1_1p material: %s"), MaterialPath);
			}
		}
		return Material;
	}
	if (!bFirstPersonMesh && MaterialSlot == 0)
	{
		static const TCHAR* const MaterialPath =
			TEXT("/Game/Blueprints/UT+/UT+/UTPlusNew/MAT_INS_LG_Pink_E0_3p.MAT_INS_LG_Pink_E0_3p");
		UMaterialInstance* const Material =
			LoadObject<UMaterialInstance>(nullptr, MaterialPath);
		if (Material == nullptr)
		{
			static bool bLoggedMissingThirdPersonMaterial = false;
			if (!bLoggedMissingThirdPersonMaterial)
			{
				bLoggedMissingThirdPersonMaterial = true;
				UE_LOG(LogUTWeaponFix, Warning,
					TEXT("PinkLG missing E0_3p material: %s"), MaterialPath);
			}
		}
		return Material;
	}

	return ViewMaterial;
}

void AUTWeaponFix::ApplyResolvedWeaponSkin(UUTWeaponSkin* Skin)
{
	const bool bFirstPersonHologramSelection =
		IsFirstPersonHologramWeaponSkin(Skin);
	UMaterialInterface* const FirstPersonSkinMaterial =
		(GetNetMode() != NM_DedicatedServer)
		? (bFirstPersonHologramSelection
			? GetPickupHologramMaterial()
			: ((Skin != nullptr) ? Skin->FPSMaterial : nullptr))
		: nullptr;
	bFirstPersonHologramSkinActive = bSkinsEnabled && FirstPersonSkinMaterial != nullptr &&
		(bFirstPersonHologramSelection ||
		 UsesPickupHologramMaterial(FirstPersonSkinMaterial));

	// Only authority needs the weapon-level identity: it is copied to a dropped
	// pickup. Viewers resolve their materials from the replicated Character array.
	if (Role == ROLE_Authority)
	{
		// Ghost skins are a local 1P presentation. Do not copy their cloned
		// DataAsset material to a dropped pickup; dropped and remote weapons stay
		// stock, while the replicated Character selection re-applies 1P on equip.
		WeaponSkin = bFirstPersonHologramSelection ? nullptr : Skin;
	}
	if (!bSkinsEnabled || GetNetMode() == NM_DedicatedServer || Mesh == nullptr ||
		Mesh->GetNumMaterials() < 1)
	{
		UpdateFirstPersonHologramDepthMesh(false);
		if (GetNetMode() != NM_DedicatedServer && Mesh != nullptr && Mesh->IsRegistered())
		{
			UpdateOutline();
		}
		return;
	}

	const int32 MaterialSlotCount = FMath::Min(Mesh->GetNumMaterials(),
		MaxWeaponSkinTargetSlots);
	const uint32 TargetSlotMask = GetResolvedWeaponSkinTargetSlotMask(Skin,
		WeaponSkinCustomizationTag, /*bFirstPersonMesh=*/true, MaterialSlotCount);

	// Capture every original once. Ordinary skins still write only their family mask;
	// the full cache is needed so an invisibility skin can cover every mesh section and
	// later restore counters, decals, glass, screens, and multipart weapon sections.
	while (SavedMeshMaterials.Num() < Mesh->GetNumMaterials())
	{
		SavedMeshMaterials.Add(Mesh->GetMaterial(SavedMeshMaterials.Num()));
	}
	if (!bCapturedOriginalFPSMaterials ||
		OriginalFPSMaterials.Num() != MaterialSlotCount)
	{
		OriginalFPSMaterials.Empty(MaterialSlotCount);
		for (int32 Slot = 0; Slot < MaterialSlotCount; ++Slot)
		{
			UMaterialInterface* Original = SavedMeshMaterials.IsValidIndex(Slot)
				? SavedMeshMaterials[Slot]
				: Mesh->GetMaterial(Slot);
			if (Original != nullptr && Cast<UMaterialInstanceDynamic>(Original) == nullptr)
			{
				if (UMaterialInstanceDynamic* DefaultMID =
					UMaterialInstanceDynamic::Create(Original, Mesh))
				{
					Original = DefaultMID;
				}
			}
			OriginalFPSMaterials.Add(Original);
		}
		AppliedFPSMaterialInstances.Empty();
		AppliedFPSMaterialParents.Empty();
		AppliedFPSMaterialSlotMask = 0u;
		bCapturedOriginalFPSMaterials = true;
	}

	TArray<UMaterialInterface*> DesiredParents;
	DesiredParents.AddZeroed(MaterialSlotCount);
	if (Skin != nullptr)
	{
		for (int32 Slot = 0; Slot < MaterialSlotCount; ++Slot)
		{
			if (((TargetSlotMask >> Slot) & 0x1u) != 0u)
			{
				DesiredParents[Slot] = GetResolvedWeaponSkinMaterialForSlot(
					Skin, /*bFirstPersonMesh=*/true, Slot);
			}
		}
	}
	const uint32 PreviousSlotMask = AppliedFPSMaterialSlotMask;
	bool bMaterialParentsChanged =
		AppliedFPSMaterialParents.Num() != DesiredParents.Num();
	for (int32 Slot = 0; !bMaterialParentsChanged && Slot < MaterialSlotCount; ++Slot)
	{
		bMaterialParentsChanged =
			AppliedFPSMaterialParents[Slot] != DesiredParents[Slot];
	}
	if (bMaterialParentsChanged || TargetSlotMask != AppliedFPSMaterialSlotMask ||
		AppliedFPSMaterialInstances.Num() != MaterialSlotCount)
	{
		AppliedFPSMaterialParents = DesiredParents;
		AppliedFPSMaterialInstances.Empty(MaterialSlotCount);
		AppliedFPSMaterialInstances.AddZeroed(MaterialSlotCount);
		for (int32 Slot = 0; Slot < MaterialSlotCount; ++Slot)
		{
			if (((TargetSlotMask >> Slot) & 0x1u) != 0u &&
				DesiredParents[Slot] != nullptr)
			{
				AppliedFPSMaterialInstances[Slot] =
					UMaterialInstanceDynamic::Create(DesiredParents[Slot], Mesh);
				if (bFirstPersonHologramSkinActive &&
					AppliedFPSMaterialInstances[Slot] != nullptr)
				{
					static const FName NAME_Normal(TEXT("Normal"));
					UTexture* NormalTexture = nullptr;
					UMaterialInterface* const OriginalMaterial =
						OriginalFPSMaterials.IsValidIndex(Slot)
						? OriginalFPSMaterials[Slot]
						: nullptr;
					if (OriginalMaterial != nullptr &&
						OriginalMaterial->GetTextureParameterValue(NAME_Normal, NormalTexture))
					{
						AppliedFPSMaterialInstances[Slot]->SetTextureParameterValue(
							NAME_Normal, NormalTexture);
					}
				}
			}
		}
	}
	AppliedFPSMaterialSlotMask = TargetSlotMask;

	// Restore every slot owned by the previous skin but not the new one. This is what
	// makes invisibility -> PinkLG/ordinary/Default transitions lossless.
	const uint32 SlotsToUpdate = PreviousSlotMask | TargetSlotMask;
	const bool bBodyOverrideActive = (UTOwner != nullptr && UTOwner->GetSkin() != nullptr);
	static const FName NAME_Scale(TEXT("Scale"));
	for (int32 Slot = 0; Slot < MaterialSlotCount; ++Slot)
	{
		if (((SlotsToUpdate >> Slot) & 0x1u) == 0u)
		{
			continue;
		}
		const bool bTargetedByNewSkin = ((TargetSlotMask >> Slot) & 0x1u) != 0u;
		UMaterialInterface* const DesiredSlotParent = bTargetedByNewSkin
			? DesiredParents[Slot]
			: nullptr;
		UMaterialInstanceDynamic* const DesiredSlotMID =
			(DesiredSlotParent != nullptr &&
			 AppliedFPSMaterialInstances.IsValidIndex(Slot))
			? AppliedFPSMaterialInstances[Slot]
			: Cast<UMaterialInstanceDynamic>(OriginalFPSMaterials[Slot]);
		UMaterialInterface* const DesiredSlotMaterial =
			(DesiredSlotParent != nullptr)
			? ((DesiredSlotMID != nullptr)
				? Cast<UMaterialInterface>(DesiredSlotMID)
				: DesiredSlotParent)
			: OriginalFPSMaterials[Slot];
		if (SavedMeshMaterials.IsValidIndex(Slot))
		{
			SavedMeshMaterials[Slot] = DesiredSlotMaterial;
		}
		if (DesiredSlotMID != nullptr)
		{
			DesiredSlotMID->SetScalarParameterValue(NAME_Scale, WeaponRenderScale);
		}
		// Character body overrides own every visible weapon slot while active.
		if (bBodyOverrideActive)
		{
			continue;
		}
		Mesh->SetMaterial(Slot, DesiredSlotMaterial);
		// MeshMIDs is compact; index i is slot i's MID whenever slot i has a
		// material. Avoid touching it for the null-slot edge case.
		if (DesiredSlotMID != nullptr && MeshMIDs.IsValidIndex(Slot))
		{
			MeshMIDs[Slot] = DesiredSlotMID;
		}
	}
	// A screen/counter slot may have runtime state created by SetupSpecialMaterials().
	// Rebuild that state after an all-slot invisibility skin gives ownership back to an
	// ordinary family mask. Do not call this while applying invisibility: its purpose is
	// to cover those special sections too.
	if (!bBodyOverrideActive && (PreviousSlotMask & ~TargetSlotMask) != 0u)
	{
		SetupSpecialMaterials();
	}
	ApplyFirstPersonHologramProjectionParams();
	UpdateFirstPersonHologramDepthMesh(
		bFirstPersonHologramSkinActive && !bBodyOverrideActive);
	if (Mesh->IsRegistered())
	{
		UpdateOutline();
	}
	if (!bBodyOverrideActive && SkinTiming())
	{
		UE_LOG(LogUTWeaponFix, Warning,
			TEXT("[SkinTiming] %s applied skin=%s slot-mask=0x%x"), *GetName(),
			Skin != nullptr ? *Skin->GetName() : TEXT("Default"), TargetSlotMask);
	}
}

void AUTWeaponFix::UpdateOutline()
{
	if (bFirstPersonHologramSkinActive)
	{
		// The stock outline mesh would occupy the same custom-depth pixels with a
		// different stencil and Panini/material projection. Keep that 1P-only mesh
		// dormant while the Ghost depth slave owns the silhouette. Remote players'
		// stock 3P weapon attachment/outline is a separate actor and is untouched.
		if (CustomDepthMesh != nullptr && CustomDepthMesh->IsRegistered())
		{
			CustomDepthMesh->UnregisterComponent();
		}
		return;
	}

	Super::UpdateOutline();
}

void AUTWeaponFix::ApplyFirstPersonHologramProjectionParams()
{
	if (!bFirstPersonHologramSkinActive)
	{
		return;
	}

	// M_HoloEffect deliberately has no first-person Panini material graph. The
	// viewport nevertheless reads these names from slot zero when it projects
	// muzzle flashes and other weapon children. Store identity values in every
	// actor-local MID so those children stay aligned with the raw hologram mesh.
	// The Holo shader ignores the otherwise-unused scalar overrides.
	static const FName NAME_PaniniD(TEXT("d"));
	static const FName NAME_PaniniS(TEXT("s"));
	static const FName NAME_FOVMulti(TEXT("FOV Multi"));
	static const FName NAME_Scale(TEXT("Scale"));
	for (int32 Slot = 0; Slot < AppliedFPSMaterialInstances.Num(); ++Slot)
	{
		if (((AppliedFPSMaterialSlotMask >> Slot) & 0x1u) == 0u)
		{
			continue;
		}
		UMaterialInstanceDynamic* const MID = AppliedFPSMaterialInstances[Slot];
		if (MID != nullptr)
		{
			MID->SetScalarParameterValue(NAME_PaniniD, 0.f);
			MID->SetScalarParameterValue(NAME_PaniniS, 0.f);
			MID->SetScalarParameterValue(NAME_FOVMulti, 0.f);
			MID->SetScalarParameterValue(NAME_Scale, 1.f);
		}
	}
}

void AUTWeaponFix::DestroyFirstPersonHologramDepthMesh()
{
	if (FirstPersonHologramDepthMesh != nullptr)
	{
		FirstPersonHologramDepthMesh->SetMasterPoseComponent(nullptr);
		FirstPersonHologramDepthMesh->DestroyComponent(false);
		FirstPersonHologramDepthMesh = nullptr;
	}
}

void AUTWeaponFix::UpdateFirstPersonHologramDepthMesh(bool bEnable)
{
	if (!bEnable || GetNetMode() == NM_DedicatedServer || Mesh == nullptr ||
		Mesh->SkeletalMesh == nullptr)
	{
		DestroyFirstPersonHologramDepthMesh();
		return;
	}

	if (FirstPersonHologramDepthMesh == nullptr)
	{
		// Build a fresh slave instead of DuplicateObject(Mesh). Epic's stock helper
		// is not exported to plugins, and duplicating a live component also copies its
		// transient AttachChildren pointers; destroying that copy can then walk/log
		// the real weapon's muzzle and beam children.
		FirstPersonHologramDepthMesh = NewObject<USkeletalMeshComponent>(this);
		if (FirstPersonHologramDepthMesh == nullptr)
		{
			return;
		}

		FirstPersonHologramDepthMesh->SetSkeletalMesh(Mesh->SkeletalMesh);
		FirstPersonHologramDepthMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		FirstPersonHologramDepthMesh->SetSimulatePhysics(false);
		FirstPersonHologramDepthMesh->SetCastShadow(false);
		FirstPersonHologramDepthMesh->SetOnlyOwnerSee(true);
		FirstPersonHologramDepthMesh->bRenderInMainPass = false;
		FirstPersonHologramDepthMesh->bRenderCustomDepth = true;
		// Stencil zero is the stock pickup-ghost contract: M_HoloEffect samples
		// depth, while TacCom/team outlines reserve nonzero stencil values.
		FirstPersonHologramDepthMesh->CustomDepthStencilValue = 0;
		FirstPersonHologramDepthMesh->bReceivesDecals = false;
		FirstPersonHologramDepthMesh->bShouldUpdatePhysicsVolume = false;
		FirstPersonHologramDepthMesh->bUseAttachParentBound = true;
		// The stock 1P originals include Panini projection, but M_HoloEffect does
		// not. Using those originals for depth would bend only the depth carrier
		// and produce doubled/broken hologram edges. A plain opaque depth material
		// keeps both passes in the same raw mesh space until a dedicated
		// Panini-aware NCP hologram master is authored.
		for (int32 MaterialIndex = 0;
			MaterialIndex < FirstPersonHologramDepthMesh->GetNumMaterials();
			++MaterialIndex)
		{
			FirstPersonHologramDepthMesh->SetMaterial(
				MaterialIndex, UMaterial::GetDefaultMaterial(MD_Surface));
		}
		FirstPersonHologramDepthMesh->BoundsScale = 15000.f;
		FirstPersonHologramDepthMesh->SetMasterPoseComponent(Mesh);
		FirstPersonHologramDepthMesh->UpdateMasterBoneMap();
		FirstPersonHologramDepthMesh->AttachToComponent(
			Mesh, FAttachmentTransformRules::SnapToTargetNotIncludingScale);
		FirstPersonHologramDepthMesh->RelativeLocation = FVector::ZeroVector;
		FirstPersonHologramDepthMesh->RelativeRotation = FRotator::ZeroRotator;
		FirstPersonHologramDepthMesh->RelativeScale3D = FVector(1.f);
	}

	// The main weapon mesh owns every muzzle/beam child. This depth-only slave has
	// none, so never propagate visibility beyond the component itself.
	FirstPersonHologramDepthMesh->SetVisibility(Mesh->bVisible, false);
	FirstPersonHologramDepthMesh->SetHiddenInGame(Mesh->bHiddenInGame, false);
	if (FirstPersonHologramDepthMesh->GetAttachParent() != Mesh)
	{
		FirstPersonHologramDepthMesh->SetMasterPoseComponent(Mesh);
		FirstPersonHologramDepthMesh->AttachToComponent(
			Mesh, FAttachmentTransformRules::SnapToTargetNotIncludingScale);
		FirstPersonHologramDepthMesh->RelativeLocation = FVector::ZeroVector;
		FirstPersonHologramDepthMesh->RelativeRotation = FRotator::ZeroRotator;
		FirstPersonHologramDepthMesh->RelativeScale3D = FVector(1.f);
	}
	if (Mesh->IsRegistered() && !FirstPersonHologramDepthMesh->IsRegistered())
	{
		FirstPersonHologramDepthMesh->RegisterComponent();
		FirstPersonHologramDepthMesh->LastRenderTime = Mesh->LastRenderTime;
		FirstPersonHologramDepthMesh->bRecentlyRendered = Mesh->bRecentlyRendered;
	}
}

TArray<UMeshComponent*> AUTWeaponFix::Get1PMeshes_Implementation() const
{
	TArray<UMeshComponent*> Result = Super::Get1PMeshes_Implementation();
	Result.Add(FirstPersonHologramDepthMesh);
	return Result;
}

void AUTWeaponFix::BringUp(float OverflowTime)
{
    NCFireAnchor::InvalidateWeapon(this);
    FireProtocolController.Reset();
    ClearDeferredActiveState();
    if (NCFireDiagnostics::Enabled()) NCFireDiagnostics::Record(this, TEXT("EQUIP_BEGIN"), CurrentFireMode, INDEX_NONE, 0,
        FString::Printf(TEXT("overflow=%.6f"), OverflowTime), TEXT("state"));
	// New equip lifetime: neither a queued payload nor a pending release callback
	// from an older owner/switch may be allowed to commit here.
	ClearDeferredEquipFireContext(true, TEXT("bringup"));
	const bool bLogSkinTiming = SkinTiming();
	const double BringUpStartTime = bLogSkinTiming ? FPlatformTime::Seconds() : 0.0;
 


    
    float CurrentTime = GetWorld()->GetTimeSeconds();
	float MaxBlockTime = 0.f;

	// =======================================================================
	// FIX #1: CHECK THIS WEAPON'S OWN COOLDOWN DEBT FIRST
	// =======================================================================
	// When switching Sniper → Shock → Sniper, the Sniper's own LastFireTime
	// still has the cooldown debt from before the switch.
	for (int32 i = 0; i < LastFireTime.Num(); i++)
	{
		if (LastFireTime[i] > 0.f)
		{
			float RefireEnd = CurrentTime + NCClientFireTiming::Remaining(this, uint8(i));

			// If cooldown hasn't expired yet, we must wait
			if (RefireEnd > CurrentTime && RefireEnd > MaxBlockTime)
			{
				MaxBlockTime = RefireEnd;
			}
		}
	}

	// =======================================================================
	// FIX #2: CHECK OTHER WEAPONS 
	// =======================================================================
	// This handles the case where you fire Shock → switch to Sniper
	// The Sniper inherits the Shock's remaining cooldown (scaled)
	if (UTOwner)
	{
		for (TInventoryIterator<AUTWeapon> It(UTOwner); It; ++It)
		{
			AUTWeapon* OtherWeapon = *It;

			// Only check OTHER valid AUTWeaponFix weapons
			if (OtherWeapon && OtherWeapon != this && OtherWeapon->IsA(AUTWeaponFix::StaticClass()))
			{
				AUTWeaponFix* FixWeapon = Cast<AUTWeaponFix>(OtherWeapon);
				if (FixWeapon)
				{
					// Back-calculate when the switch actually started
					float PutDownDuration = FixWeapon->GetPutDownTime();
					float SwitchStartTime = CurrentTime - OverflowTime - PutDownDuration;

					for (int32 i = 0; i < FixWeapon->LastFireTime.Num(); i++)
					{
						if (FixWeapon->LastFireTime[i] > 0.f)
						{
							float RefireEnd = CurrentTime + NCClientFireTiming::Remaining(FixWeapon, uint8(i));
							float RemainingAtSwitch = RefireEnd - SwitchStartTime;

							// Only penalize if there was actual debt at moment of switch
							if (RemainingAtSwitch > 0.f)
							{
								// Apply scaling (e.g., 0.65 for fast-switch gamemodes)
								float ScaledRemaining = RemainingAtSwitch * FixWeapon->RefirePutDownTimePercent;
								float TheoreticalReadyTime = SwitchStartTime + ScaledRemaining;

								if (TheoreticalReadyTime > MaxBlockTime)
								{
									MaxBlockTime = TheoreticalReadyTime;
								}
							}
						}
					}
				}
			}
		}
	}

	// =======================================================================
	// APPLY THE RESTRICTION
	// =======================================================================
	if (MaxBlockTime > CurrentTime)
	{
		if (MaxBlockTime > EarliestFireTime)
		{
			EarliestFireTime = MaxBlockTime;
			UE_LOG(LogUTWeaponFix, Verbose,
				TEXT("[BringUp] %s: EarliestFireTime set to %.3f (blocks for %.3fms)"),
				*GetName(), EarliestFireTime, (MaxBlockTime - CurrentTime) * 1000.f);
			// DIAGNOSTIC (net-safe, survives Shipping): flag an ABNORMAL bring-up block (>1s) — the
			// prime suspect for the silent multi-second rocket fire stall. Shows what set it + how far.
			if (Role == ROLE_Authority && (MaxBlockTime - CurrentTime) > 1.0f)
			{
				UE_LOG(LogUTWeaponFix, Warning,
					TEXT("[FireBlock] %s BringUp set EarliestFireTime %.2fs ahead (=%.2f, now=%.2f)"),
					*GetName(), MaxBlockTime - CurrentTime, EarliestFireTime, CurrentTime);
			}
		}
	}

	PrepareConfiguredWeaponSkin();
	const double SuperStartTime = bLogSkinTiming ? FPlatformTime::Seconds() : 0.0;
	Super::BringUp(OverflowTime);
#if !UE_SERVER
	RefreshShockInputTrace();
#endif
	const double SuperEndTime = bLogSkinTiming ? FPlatformTime::Seconds() : 0.0;

	// Per-weapon hide (BP-parity, 2026-07-19): visibility-only — see
	// ApplyWeaponHideState. Applied BOTH ways every equip so the shared arm
	// bones, and a mesh left invisible by a previous owner's local hide, are
	// restored when this weapon is NOT hidden. Local viewer only: this is pure
	// render state; hiding bones server-side would be wasted work.
	if (UTOwner && GetNetMode() != NM_DedicatedServer && UTOwner->IsLocallyControlled())
	{
		ApplyWeaponHideState(this, UTOwner, IsWeaponHiddenBySettings(this, UTOwner));
	}
	// Super::BringUp/AttachToOwner writes WeaponRenderScale after material setup.
	// Restore the identity projection required by the non-Panini Holo material.
	ApplyFirstPersonHologramProjectionParams();
	// Refresh after the hide policy so the depth-only companion mirrors both
	// BP-parity bVisible propagation and classic bHiddenInGame on this frame.
	UpdateFirstPersonHologramDepthMesh(
		bFirstPersonHologramSkinActive && UTOwner != nullptr &&
		UTOwner->GetSkin() == nullptr);

	if (bLogSkinTiming)
	{
		const double BringUpEndTime = FPlatformTime::Seconds();
		UE_LOG(LogUTWeaponFix, Warning,
			TEXT("[SkinTiming] %s BringUp: pre-super=%.3fms super=%.3fms post=%.3fms total=%.3fms skin=%s"),
			*GetName(),
			(SuperStartTime - BringUpStartTime) * 1000.0,
			(SuperEndTime - SuperStartTime) * 1000.0,
			(BringUpEndTime - SuperEndTime) * 1000.0,
			(BringUpEndTime - BringUpStartTime) * 1000.0,
			WeaponSkin != nullptr ? *WeaponSkin->GetName() : TEXT("None"));
	}
}



bool AUTWeaponFix::IsWeaponHiddenBySettings(const AUTWeapon* Weapon, const AUTCharacter* Char)
{
	if (Weapon == nullptr) { return false; }
	const FName WeaponKey(*Weapon->GetClass()->GetName());
	if (const bool* Exact = HiddenWeaponsByTag.Find(WeaponKey)) { return *Exact; }

	// Trainer variants reuse the normal weapon's preference without creating
	// an override, changing ordinary play, or overriding an explicit show choice.
	if (Char != nullptr && Char->IsA(ANCAimTrainerCharacter::StaticClass()))
	{
		if (WeaponKey == FName(TEXT("N+InstagibRifle_C")))
		{
			const bool* Shock = HiddenWeaponsByTag.Find(FName(TEXT("UTNPShockRifle_C")));
			return Shock != nullptr && *Shock;
		}
		if (WeaponKey == FName(TEXT("UTNPShaftLink_C")))
		{
			const bool* Link = HiddenWeaponsByTag.Find(FName(TEXT("NCPLinkGun_C")));
			return Link != nullptr && *Link;
		}
	}
	return false;
}

void AUTWeaponFix::GetImpactSpawnPosition(const FVector& TargetLoc, FVector& SpawnLocation, FRotator& SpawnRotation)
{
	// CLASSIC hide only: spawn beam effects from camera center instead of the
	// muzzle socket (while classic-hidden the 1P rig is parked at its default
	// archetype seat, so the socket is nowhere near the crosshair). Makes beams
	// fire straight from the crosshair, matching projectile behavior. The default
	// BP-parity hide never enters this branch — its muzzle socket stays live at
	// the centergun seat, so Super's socket origin is correct.
	if (bClassicWeaponHide)
	{
		if (IsWeaponHiddenBySettings(this, UTOwner) && UTOwner && UTOwner->CharacterCameraComponent)
		{
			SpawnRotation = UTOwner->CharacterCameraComponent->GetComponentRotation();
			// Offset back+down from camera so the beam is visible (spawning at exact
			// camera position makes the beam edge-on/invisible when stationary).
			// Magnitudes come from Mod.ini [NetcodePlus.WeaponSettings] HiddenBeamBack
			// + HiddenBeamDown via LoadWeaponSettings; the weaponskins menu has
			// sliders. Defaults (10 / 35) reproduce the original hardcoded behavior.
			const FVector Forward = SpawnRotation.Vector();
			const FVector Down(0.f, 0.f, -1.f);
			SpawnLocation = UTOwner->CharacterCameraComponent->GetComponentLocation()
				+ Forward * -HiddenBeamBackOffset   // pulls particles back into body
				+ Down    *  HiddenBeamDownOffset;   // drop below eye line
			return;
		}
	}

	Super::GetImpactSpawnPosition(TargetLoc, SpawnLocation, SpawnRotation);
}

void AUTWeaponFix::PlayFiringEffects()
{
	// CLASSIC hide only: the muzzle flash PSC is still attached to the (hidden)
	// muzzle socket while the beam/impact spawns from the camera-adjusted origin
	// (see GetImpactSpawnPosition). That mismatch produces a visible puff at the
	// hand while the beam comes from chest height. Suppress only the muzzle flash
	// for the current fire mode — sound, anim, kickback, and beam all still fire.
	// The default BP-parity hide needs none of this: SetVisibility(propagate)
	// already silenced the PSC children.
	UParticleSystemComponent* SavedPSC = nullptr;
	int32 SavedIndex = INDEX_NONE;
	if (bClassicWeaponHide && UTOwner)
	{
		if (IsWeaponHiddenBySettings(this, UTOwner))
		{
			const uint8 EffectFiringMode = (Role == ROLE_Authority || UTOwner->Controller != nullptr) ? CurrentFireMode : UTOwner->FireMode;
			if (MuzzleFlash.IsValidIndex(EffectFiringMode))
			{
				SavedPSC = MuzzleFlash[EffectFiringMode];
				SavedIndex = EffectFiringMode;
				MuzzleFlash[EffectFiringMode] = nullptr;
			}
		}
	}

	Super::PlayFiringEffects();

	if (SavedIndex != INDEX_NONE && MuzzleFlash.IsValidIndex(SavedIndex))
	{
		MuzzleFlash[SavedIndex] = SavedPSC;
	}
}

// BP-parity hidden-weapon apply (2026-07-19). The old HiddenWeaponsUTPL BP hid
// weapons by turning off RENDERING only — SetVisibility(false, propagate) on the
// gun mesh + HideBoneByName(upperarm_l/r) on the arms — leaving every transform
// and the weapon-hand pipeline untouched, so stock GetImpactSpawnPosition kept
// spawning beams from the live muzzle socket. Constraints that shape this:
//  - bVisible is OURS here; stock code owns bHiddenInGame (zoom, OverlayMesh
//    parking, spectate paths all toggle it) — using SetHiddenInGame gets fought.
//  - propagate=true also silences the muzzle-flash PSC children for free
//    (UE4.15 ActivateSystem never forces visibility back on).
//  - Arms are hidden per-BONE, not per-component: the component keeps rendering
//    (zero-scaled) and ticking, so the hand socket the weapon hangs from stays
//    live, and stock behind-view/spectate visibility logic is never fought.
// Per-component attribution of what THIS code hid (ComponentTags on the meshes it
// touched), so the show path only heals its own residue. The old UT+ content
// (HiddenWeaponsUTPL / WeaponSkinsPlus BPs, Mod.ini [UTPL] HideGun) hides with the
// SAME primitives (bVisible + bone hiding) on its own poll — force-showing state
// we didn't set wins or loses against that poll by tick order and intermittently
// un-hides guns/arms those players expect hidden (seq-51 never fought them; it
// only ever touched bHiddenInGame). Tags rather than session statics: they live
// and die with the component instance, so a hidden weapon dropped on death still
// heals on re-pickup, a respawned pawn's fresh arms are untagged (no one-shot
// reveal of bones a BP hid), and nothing cross-talks between local players.
static const FName NAME_NCPHidGun(TEXT("NCP_HidGun"));
static const FName NAME_NCPHidArms(TEXT("NCP_HidArms"));

// Remove-and-report: true if WE had hidden this component (tag present).
static bool TakeNCPHideTag(UActorComponent* Comp, const FName& Tag)
{
	return Comp != nullptr && Comp->ComponentTags.Remove(Tag) > 0;
}

void AUTWeaponFix::ApplyWeaponHideState(AUTWeapon* Weapon, AUTCharacter* Char, bool bHide)
{
	USkeletalMeshComponent* WeapMesh = (Weapon != nullptr) ? Weapon->GetMesh() : nullptr;
	AUTWeaponFix* const FixWeapon = Cast<AUTWeaponFix>(Weapon);
	USkeletalMeshComponent* const HologramDepthMesh = (FixWeapon != nullptr)
		? FixWeapon->FirstPersonHologramDepthMesh
		: nullptr;
	AUTDualWeapon* Dual = Cast<AUTDualWeapon>(Weapon);
	USkeletalMeshComponent* LeftMesh = (Dual != nullptr) ? Dual->LeftMesh : nullptr;
	USkeletalMeshComponent* ArmsMesh = (Char != nullptr) ? Char->FirstPersonMesh : nullptr;
	// Bone names verified against the HiddenWeaponsUTPL export; missing bones
	// on a custom hands skeleton just log a warning.
	static const FName NAME_UpperArmL(TEXT("upperarm_l"));
	static const FName NAME_UpperArmR(TEXT("upperarm_r"));

	if (bHide && bClassicWeaponHide)
	{
		// CLASSIC hide (pre-2026-07-19 behavior, selectable in the weaponskins
		// menu): SetHiddenInGame both meshes; the beam comes from the camera via
		// the GetImpactSpawnPosition override. Heal BP-style residue first (style
		// flipped while hidden) — but only where the tag says it's ours.
		if (WeapMesh != nullptr)
		{
			if (TakeNCPHideTag(WeapMesh, NAME_NCPHidGun))
			{
				WeapMesh->SetVisibility(true, true);
			}
			WeapMesh->SetHiddenInGame(true);
			WeapMesh->ComponentTags.AddUnique(NAME_NCPHidGun);
		}
		if (LeftMesh != nullptr)
		{
			// Diverges from the gun mesh's pure-bHiddenInGame classic hide on
			// purpose: a mid-wield dual upgrade runs AttachLeftMesh's
			// SetHiddenInGame(false) with no BringUp and no weapon-pointer change
			// (no re-apply fires), so the hide must ALSO ride bVisible, which
			// AttachLeftMesh never touches. The show path restores both, tag-gated.
			LeftMesh->SetVisibility(false, true);
			LeftMesh->SetHiddenInGame(true);
			LeftMesh->ComponentTags.AddUnique(NAME_NCPHidGun);
		}
		if (ArmsMesh != nullptr)
		{
			if (TakeNCPHideTag(ArmsMesh, NAME_NCPHidArms))
			{
				ArmsMesh->UnHideBoneByName(NAME_UpperArmL);
				ArmsMesh->UnHideBoneByName(NAME_UpperArmR);
			}
			ArmsMesh->SetHiddenInGame(true);
			ArmsMesh->ComponentTags.AddUnique(NAME_NCPHidArms);

			// seq-51 parity: reset the 1P rig to its default seat while hidden.
			// Behaviorally inert in classic — the beam origin is computed from the
			// camera, not this seat, and the mesh is hidden; the show path re-seats
			// via UpdateWeaponHand. Kept so classic matches seq-51 exactly.
			USkeletalMeshComponent* FPMeshArchetype = Cast<USkeletalMeshComponent>(ArmsMesh->GetArchetype());
			if (FPMeshArchetype != nullptr)
			{
				ArmsMesh->SetRelativeLocationAndRotation(
					FPMeshArchetype->RelativeLocation,
					FPMeshArchetype->RelativeRotation);
			}
		}
		if (HologramDepthMesh != nullptr)
		{
			// SetHiddenInGame does not propagate by default. Mirror classic hide on
			// the depth-only companion or it can leave a post-process silhouette.
			HologramDepthMesh->SetHiddenInGame(true, false);
		}
		return;
	}

	if (WeapMesh != nullptr)
	{
		if (bHide)
		{
			// One-shot pose bake: a weapon hidden from BringUp may never render,
			// and the ctor's OnlyTickPoseWhenRendered would leave its bones at REF
			// pose — the BP's poll always hid after a rendered frame, freezing at
			// idle. Bake once so the muzzle socket freezes at idle too. A direct
			// RefreshBoneTransforms has no rendered/update-flag gate in 4.15; only
			// the per-frame tick path is gated.
			WeapMesh->TickAnimation(0.f, false);
			WeapMesh->RefreshBoneTransforms();
			// Heal classic-style residue (style flipped while hidden, ours only):
			// this hide works through bVisible; a stuck bHiddenInGame would stop
			// the 1P rig rendering and break the muzzle socket the beam rides on.
			if (WeapMesh->ComponentTags.Contains(NAME_NCPHidGun))
			{
				WeapMesh->SetHiddenInGame(false);
			}
			WeapMesh->SetVisibility(false, true);
			WeapMesh->ComponentTags.AddUnique(NAME_NCPHidGun);
			// Dual-wield second gun — the BP toggled LeftMesh alongside Mesh.
			// bVisible=false must survive a later single→dual upgrade so the left
			// gun comes up hidden too; bHiddenInGame stays stock's (true while
			// single-wielding, cleared by AttachLeftMesh on going dual).
			if (LeftMesh != nullptr)
			{
				LeftMesh->SetVisibility(false, true);
				LeftMesh->ComponentTags.AddUnique(NAME_NCPHidGun);
			}
		}
		else
		{
			// Show heals ONLY components WE tagged — force-showing anything else
			// would fight the old UT+ BP hide (see NAME_NCPHidGun above).
			if (TakeNCPHideTag(WeapMesh, NAME_NCPHidGun))
			{
				WeapMesh->SetVisibility(true, true);
				WeapMesh->SetHiddenInGame(false);   // classic residue
			}
			if (TakeNCPHideTag(LeftMesh, NAME_NCPHidGun))
			{
				LeftMesh->SetVisibility(true, true);
				// Stock keeps LeftMesh bHiddenInGame=true while single-wielding
				// (cleared only by AttachLeftMesh on going dual) — clearing it
				// here would reveal a phantom second gun to a single-wield user.
				if (Dual->bDualWeaponMode)
				{
					LeftMesh->SetHiddenInGame(false);
				}
			}
		}
	}

	if (ArmsMesh != nullptr)
	{
		if (bHide)
		{
			// Heal classic residue (ours only), then the BP hide chain.
			if (ArmsMesh->ComponentTags.Contains(NAME_NCPHidArms))
			{
				ArmsMesh->SetHiddenInGame(false);
			}
			ArmsMesh->HideBoneByName(NAME_UpperArmL, PBO_None);
			ArmsMesh->HideBoneByName(NAME_UpperArmR, PBO_None);
			ArmsMesh->ComponentTags.AddUnique(NAME_NCPHidArms);
			// BP parity: the BP's hide chain then re-seated the arms rig at an
			// ABSOLUTE relative transform — loc (-10,-20,-10), rot (0,-90,0) — i.e.
			// ~20uu left + 10 down of the stock (-15,0,0) hands seat: its
			// "centergun" position (same values its `mutate centergun` used on
			// visible guns). The 1P weapon Mesh hangs off FirstPersonMesh, so the
			// muzzle socket — and therefore the hidden BEAM ORIGIN — rides this
			// seat: center-low and bobbing, NOT the right-hand muzzle.
			ArmsMesh->SetRelativeLocationAndRotation(
				FVector(-10.f, -20.f, -10.f), FRotator(0.f, -90.f, 0.f));
		}
		else
		{
			// Only undo arm state WE tagged — the old UT+ BP hides these same
			// bones on its own schedule for its own users (see NAME_NCPHidArms).
			if (TakeNCPHideTag(ArmsMesh, NAME_NCPHidArms))
			{
				ArmsMesh->UnHideBoneByName(NAME_UpperArmL);
				ArmsMesh->UnHideBoneByName(NAME_UpperArmR);
				ArmsMesh->SetHiddenInGame(false);
			}
			// Re-seat through stock UpdateWeaponHand, NOT a bare archetype reset:
			// the archetype seat is only correct for HAND_Right. UpdateWeaponHand
			// re-applies the viewer's weapon-position preference on top — Lowered =
			// LowMeshOffset, Very Low (HAND_Hidden) = VeryLowMeshOffset — which
			// stock only applies at equip time, so stomping it here made visible
			// guns render at the normal seat and ignore the preference (the
			// seq-52 "very low is gone / guns look huge" regression). It also
			// covers the case this reset was for: a mid-equip `weaponhand show`
			// no longer parks the arms at the hidden (-10,-20,-10) seat.
			if (Weapon != nullptr)
			{
				Weapon->UpdateWeaponHand();
			}
		}
	}

	if (HologramDepthMesh != nullptr && WeapMesh != nullptr)
	{
		HologramDepthMesh->SetVisibility(WeapMesh->bVisible, false);
		HologramDepthMesh->SetHiddenInGame(WeapMesh->bHiddenInGame, false);
	}
}

void AUTWeaponFix::SetSkin(UMaterialInterface* NewSkin)
{
	const bool bLogSkinTiming = SkinTiming();
	const double SetSkinStartTime = bLogSkinTiming ? FPlatformTime::Seconds() : 0.0;
	const uint32 TargetSlotMask = bCapturedOriginalFPSMaterials
		? AppliedFPSMaterialSlotMask
		: 0u;
	UMaterialInterface* SlotZeroBefore = (Mesh != nullptr && Mesh->GetNumMaterials() > 0)
		? Mesh->GetMaterial(0)
		: nullptr;

	// Patch stock's restore array first so clearing a character-body override brings
	// back the configured weapon skin, including every slot of invisibility skins.
	if (bCapturedOriginalFPSMaterials)
	{
		for (int32 Slot = 0; Slot < OriginalFPSMaterials.Num(); ++Slot)
		{
			if (((TargetSlotMask >> Slot) & 0x1u) != 0u && SavedMeshMaterials.IsValidIndex(Slot))
			{
				UMaterialInstanceDynamic* const SelectedMID =
					AppliedFPSMaterialInstances.IsValidIndex(Slot)
					? AppliedFPSMaterialInstances[Slot]
					: nullptr;
				UMaterialInterface* const SelectedParent =
					AppliedFPSMaterialParents.IsValidIndex(Slot)
					? AppliedFPSMaterialParents[Slot]
					: nullptr;
				SavedMeshMaterials[Slot] = (SelectedParent != nullptr)
					? ((SelectedMID != nullptr)
						? Cast<UMaterialInterface>(SelectedMID)
						: SelectedParent)
					: OriginalFPSMaterials[Slot];
			}
		}
	}

	Super::SetSkin(NewSkin);

	bool bReassertedWeaponSkin = false;
	if (NewSkin == nullptr && bCapturedOriginalFPSMaterials && Mesh != nullptr)
	{
		// Stock's MeshMIDs rebuild should already preserve existing MIDs, but reassert
		// the exact actor-local selected/default instance for every targeted slot.
		static const FName NAME_Scale(TEXT("Scale"));
		const int32 MaterialSlotCount = FMath::Min(OriginalFPSMaterials.Num(),
			Mesh->GetNumMaterials());
		for (int32 Slot = 0; Slot < MaterialSlotCount; ++Slot)
		{
			if (((TargetSlotMask >> Slot) & 0x1u) == 0u)
			{
				continue;
			}
			UMaterialInstanceDynamic* const SelectedMID =
				AppliedFPSMaterialInstances.IsValidIndex(Slot)
				? AppliedFPSMaterialInstances[Slot]
				: nullptr;
			UMaterialInterface* const SelectedParent =
				AppliedFPSMaterialParents.IsValidIndex(Slot)
				? AppliedFPSMaterialParents[Slot]
				: nullptr;
			UMaterialInterface* const DesiredSlotMaterial = (SelectedParent != nullptr)
				? ((SelectedMID != nullptr)
					? Cast<UMaterialInterface>(SelectedMID)
					: SelectedParent)
				: OriginalFPSMaterials[Slot];
			UMaterialInstanceDynamic* const DesiredSlotMID =
				Cast<UMaterialInstanceDynamic>(DesiredSlotMaterial);
			Mesh->SetMaterial(Slot, DesiredSlotMaterial);
			if (SavedMeshMaterials.IsValidIndex(Slot))
			{
				SavedMeshMaterials[Slot] = DesiredSlotMaterial;
			}
			if (DesiredSlotMID != nullptr)
			{
				DesiredSlotMID->SetScalarParameterValue(NAME_Scale, WeaponRenderScale);
				if (MeshMIDs.IsValidIndex(Slot))
				{
					MeshMIDs[Slot] = DesiredSlotMID;
				}
			}
			bReassertedWeaponSkin = true;
		}
	}
	ApplyFirstPersonHologramProjectionParams();
	UpdateFirstPersonHologramDepthMesh(
		bFirstPersonHologramSkinActive && NewSkin == nullptr);

	if (bLogSkinTiming)
	{
		UMaterialInterface* SlotZeroAfter = (Mesh != nullptr && Mesh->GetNumMaterials() > 0)
			? Mesh->GetMaterial(0)
			: nullptr;
		UE_LOG(LogUTWeaponFix, Warning,
			TEXT("[SkinTiming] %s SetSkin: body-override=%d slots=%d slot-mask=0x%x unchanged=%d skin-reasserted=%d time=%.3fms"),
			*GetName(), NewSkin != nullptr ? 1 : 0,
			Mesh != nullptr ? Mesh->GetNumMaterials() : 0, TargetSlotMask,
			SlotZeroBefore != nullptr && SlotZeroBefore == SlotZeroAfter ? 1 : 0,
			bReassertedWeaponSkin ? 1 : 0,
			(FPlatformTime::Seconds() - SetSkinStartTime) * 1000.0);
	}
}

// ============================================================================
// UTWeaponFix.cpp - Transactional Retry System Implementation
// ============================================================================

// 1. QUEUE LOGIC (Client Side)
void AUTWeaponFix::QueueResendStartFireFixed(uint8 FireModeNum, int32 InFireEventIndex,
    float ClientTimestamp, FRotator ClientViewRot, AUTCharacter* ClientHitChar,
    uint8 ZOffset, FVector ClientHeadOffset, float ClientMoveTime, const FVector& ClientFireLoc)
{
    QueueResendFireEventFixed(FPendingFireEventFix(FireModeNum, InFireEventIndex,
        ClientTimestamp, ClientViewRot, ClientHitChar, ZOffset, ClientHeadOffset, ClientMoveTime, ClientFireLoc));
}

void AUTWeaponFix::QueueResendStopFireFixed(uint8 FireModeNum, int32 InFireEventIndex)
{
    QueueResendFireEventFixed(FPendingFireEventFix(FireModeNum, InFireEventIndex));
}

void AUTWeaponFix::QueueResendFireEventFixed(const FPendingFireEventFix& Event)
{
    // Only the owning client needs to queue retries
    if (Role == ROLE_Authority && GetNetMode() != NM_Standalone) return;

	// Never let duplicate retries cross into another weapon's equip lifetime.
	if (!UTOwner || UTOwner->IsPendingKillPending() || UTOwner->GetWeapon() != this
		|| UTOwner->GetPendingWeapon() != nullptr
		|| CurrentState == UnequippingState || CurrentState == InactiveState)
	{
		return;
	}

    // Queue 2 copies. This gives us 2 retry attempts (spaced by the timer delay)
    // before we give up. This prevents infinite network flooding if the connection is dead.
    ResendFireEvents.Add(Event);
    ResendFireEvents.Add(Event);

    // Start the heartbeat timer if it's not running
    if (!GetWorldTimerManager().IsTimerActive(ResendFireHandle))
    {
        GetWorldTimerManager().SetTimer(ResendFireHandle, this, &AUTWeaponFix::ResendNextFireEventFixed, 0.04f, true);
    }
}

// 2. TIMER LOOP (Client Side)
// This runs every 0.04s (40ms) to check if we need to resend
void AUTWeaponFix::ResendNextFireEventFixed()
{
    // Safety Check: If weapon is invalid or owner is dead, abort everything
	if (!UTOwner || UTOwner->IsPendingKillPending() || UTOwner->GetWeapon() != this
		|| UTOwner->GetPendingWeapon() != nullptr
		|| CurrentState == UnequippingState || CurrentState == InactiveState)
    {
        ClearFireEventsFixed();
        return;
    }

    if (ResendFireEvents.Num() > 0)
    {
        // Get the next event in the queue
        FPendingFireEventFix Event = ResendFireEvents[0];
        ResendFireEvents.RemoveAt(0);
        if (NCFireDiagnostics::Enabled()) NCFireDiagnostics::Record(this, Event.bIsStartFire ? TEXT("SEND_RETRY") : TEXT("SEND_STOP_RETRY"),
            Event.FireModeNum, Event.FireEventIndex, 0,
            Event.bIsStartFire ? NCFireDiagnostics::WireTimestamp(Event.ClientTimestamp) : FString(),
            Event.bIsStartFire ? TEXT("fixed") : TEXT("fixed_stop"));

        // SEND THE PACKET
        // NOTE: calling this Server function from the Client ONLY sends a packet.
        // It does NOT execute the fire logic locally again.
        if (Event.bIsStartFire)
        {
            ResendServerStartFireFixed(Event.FireModeNum, Event.FireEventIndex,
                Event.ClientTimestamp, Event.ClientViewRot, Event.HitChar.Get(),
                Event.ZOffset, Event.ClientHeadOffset, Event.ClientMoveTime, Event.ClientFireLoc);
        }
        else
        {
            ResendServerStopFireFixed(Event.FireModeNum, Event.FireEventIndex);
        }
    }

    // If we have drained the queue, stop the timer to save CPU
    if (ResendFireEvents.Num() == 0)
    {
        GetWorldTimerManager().ClearTimer(ResendFireHandle);
    }
}

// 3. CLEANUP (Client Side)
// Call this in DetachFromOwner or PutDown
void AUTWeaponFix::ClearFireEventsFixed()
{
    if (NCFireDiagnostics::Enabled() && ResendFireEvents.Num())
        NCFireDiagnostics::Record(this, TEXT("RETRY_QUEUE_CLEAR"), CurrentFireMode, INDEX_NONE, 0,
            FString::Printf(TEXT("count=%d"), ResendFireEvents.Num()));
    ResendFireEvents.Empty();
    GetWorldTimerManager().ClearTimer(ResendFireHandle);
}


/*
// 4. CONFIRMATION (Client Side)
// When server ACKs a shot, remove it from the retry queue so we stop bothering the server
void AUTWeaponFix::ClientConfirmFireEvent_Implementation(uint8 FireModeNum, int32 InAuthorizedEventIndex)
{
    if (FireModeNum == NCFrameShot::AdvertMode && InAuthorizedEventIndex == NCFrameShot::Advert)
    {
        NCFrameShot::Grant(this, UTOwner);
        if (NCFrameShot::Enabled()) NCFrameView::Start();
        return;
    }
    if (ClientFireEventIndex.IsValidIndex(FireModeNum))
    {
        // Capture expected index BEFORE overwriting
        int32 ExpectedIndex = ClientFireEventIndex[FireModeNum];

        // Update to server's authoritative value
        ClientFireEventIndex[FireModeNum] = InAuthorizedEventIndex;

        // If server sent back an index LESS than what we sent, shots were rejected
        if (InAuthorizedEventIndex < ExpectedIndex)
        {
            // Find and destroy ALL fake projectiles with rejected indices
            for (int32 i = PendingFakeProjectiles.Num() - 1; i >= 0; i--)
            {
                FPendingFakeProjectile& Pending = PendingFakeProjectiles[i];

                // If this projectile's event index is GREATER than what server accepted,
                // it was rejected
                if (Pending.FireMode == FireModeNum && Pending.EventIndex > InAuthorizedEventIndex)
                {
                    if (Pending.Projectile.IsValid())
                    {
                        UE_LOG(LogUTWeaponFix, Verbose,
                            TEXT("Destroying rejected fake projectile (Event %d > Server accepted %d)"),
                            Pending.EventIndex, InAuthorizedEventIndex);
                        Pending.Projectile->Destroy();
                    }
                    PendingFakeProjectiles.RemoveAt(i);
                }
            }
        }
        else
        {
            // Shot was accepted - remove from pending list (let projectile live)
            for (int32 i = PendingFakeProjectiles.Num() - 1; i >= 0; i--)
            {
                FPendingFakeProjectile& Pending = PendingFakeProjectiles[i];

                if (Pending.FireMode == FireModeNum && Pending.EventIndex <= InAuthorizedEventIndex)
                {
                    // This projectile was accepted, stop tracking it
                    PendingFakeProjectiles.RemoveAt(i);
                }
            }
        }
    }

    // Clear retries for confirmed events (unchanged)
    for (int32 i = ResendFireEvents.Num() - 1; i >= 0; i--)
    {
        if (ResendFireEvents[i].FireModeNum == FireModeNum &&
            ResendFireEvents[i].FireEventIndex <= InAuthorizedEventIndex)
        {
            ResendFireEvents.RemoveAt(i);
        }
    }

    if (ResendFireEvents.Num() == 0)
    {
        GetWorldTimerManager().ClearTimer(ResendFireHandle);
    }
}
*/



void AUTWeaponFix::ClientConfirmFireEvent_Implementation(uint8 FireModeNum, int32 InAuthorizedEventIndex)
{
    if (FireModeNum == NCFrameShot::AdvertMode && InAuthorizedEventIndex == NCFrameShot::Advert)
    {
        NCFrameShot::Grant(this, UTOwner);
        if (NCFrameShot::Enabled()) NCFrameView::Start();
        return;
    }
    if(FireModeNum==NCFrameShot::AdvertMode && InAuthorizedEventIndex==NCB6::Advert)
    {
        if(auto* Peer6=NCFrameShot::PeerFor(this,UTOwner))
        {
            Peer6->bSix=true;
            if(NCFrameShot::Debug())UE_LOG(LogUTWeaponFix,Log,TEXT("[NCB6] PEER advertised=1"));
        }
        return;
    }
    if (FireModeNum == 1 && Cast<AUTPlusWeap_RocketLauncher>(this)) return; // 329 volley receipts own charged rockets.
    NCFireDiagnostics::Record(this, TEXT("ACK_RECEIVED"), FireModeNum, InAuthorizedEventIndex);
	if (RocketPrimaryDiagFor(this, FireModeNum))
	{
		UE_LOG(LogUTWeaponFix, Warning,
			TEXT("[RocketM1Diag] CLIENT_ACK frame=%u t=%.4f mode=%d ack=%d localEvent=%d state=%s currentMode=%d tracker=%d pending0=%d pendingFakes=%d resend=%d legacyDelayActive=%d"),
			(uint32)GFrameCounter, GetWorld() ? GetWorld()->GetTimeSeconds() : -1.f,
			FireModeNum, InAuthorizedEventIndex,
			ClientFireEventIndex.IsValidIndex(FireModeNum) ? ClientFireEventIndex[FireModeNum] : -1,
			GetCurrentState() ? *GetCurrentState()->GetClass()->GetName() : TEXT("null"),
			CurrentFireMode, CurrentlyFiringMode,
			(UTOwner && UTOwner->IsPendingFire(0)) ? 1 : 0,
			PendingFakeProjectiles.Num(), ResendFireEvents.Num(),
			GetWorldTimerManager().IsTimerActive(SpawnDelayedFakeProjHandle) ? 1 : 0);
	}

    // FIX 1: Do NOT rollback the local sequence generator.
    // Only update if server is AHEAD (rare resync case).
    if (ClientFireEventIndex.IsValidIndex(FireModeNum))
    {
        if (InAuthorizedEventIndex > ClientFireEventIndex[FireModeNum])
        {
            ClientFireEventIndex[FireModeNum] = InAuthorizedEventIndex;
        }
    }

	// An ACK means the server already spawned the authoritative projectile. Cancel any
	// Flak fake that is still sleeping instead of letting it appear late beside the real.
	// Each primary shard owns an independent request even though all nine share one event.
	for (int32 i = DelayedFlakProjectiles.Num() - 1; i >= 0; --i)
	{
		FNetcodeDelayedFlakProjectile& Request = DelayedFlakProjectiles[i];
		if (Request.FireMode == FireModeNum && Request.EventIndex <= InAuthorizedEventIndex)
		{
            if (NCFireDiagnostics::Enabled()) NCFireDiagnostics::Record(this, TEXT("LOCAL_PROJECTILE"), Request.FireMode, Request.EventIndex, 0,
                FString::Printf(TEXT("reason=ack_cancel reservation=%u watermark=%d"), Request.ReservationId, InAuthorizedEventIndex), TEXT("local"));
			GetWorldTimerManager().ClearTimer(Request.TimerHandle);
			DelayedFlakProjectiles.RemoveAtSwap(i, 1, false);
		}
	}

    // FIX 2: Destroy CONFIRMED fakes only (server spawned the real one).
    // Do NOT touch fakes with index > authorized - those are still in-flight, not rejected.
    for (int32 i = PendingFakeProjectiles.Num() - 1; i >= 0; i--)
    {
        FPendingFakeProjectile& Pending = PendingFakeProjectiles[i];

        if (Pending.FireMode == FireModeNum && Pending.EventIndex <= InAuthorizedEventIndex)
        {
            // Confirmed — server spawned the real projectile.
            // Keep the projectile types whose stock fake/real handoff deliberately leaves
            // the fake responsible for visuals. This is mandatory for Flak primary because
            // AUTProj_FlakShard is bNetTemporary: after pairing, the replicated real destroys
            // itself. Destroying the fake on ACK therefore erases the shard permanently.
            // Flak shells use the normal hidden-real handoff, so destroying their visible fake
            // during the ACK/replication race causes the same cosmetic disappearance.
            if (Pending.Projectile.IsValid())
            {
				AUTProjectile* Fake = Pending.Projectile.Get();
				if (Pending.FireMode == 1 && Pending.EventIndex == InAuthorizedEventIndex)
				{
					if (auto* Shell = Cast<AUTPlusProj_FlakShell>(Fake))
						Shell->AcknowledgePrediction(this, InAuthorizedEventIndex);
				}
				const bool bExistingRetentionType = Fake->IsA(AUTPlusProj_ShockBall::StaticClass())
					|| Fake->IsA(AUTPlusProj_Rocket::StaticClass());
				const bool bFlakRetentionType =
					(Pending.FireMode == 0 && Fake->IsA(AUTProj_FlakShard::StaticClass()))
					|| (Pending.FireMode == 1 && Fake->IsA(AUTProj_FlakShell::StaticClass()));
				// Secondary impact fragments are AUTProj_FlakShard-derived too, but are spawned
				// by the authoritative shell explosion and never enter this weapon-pending list.
				// The exact ACK may arrive before replication/pairing, so preserve that fake.
				// For an older event, retain Flak only if pairing already proved it had a real;
				// otherwise a skipped/rejected old event must not become a permanent ghost.
				const bool bRetainVisualFake = bExistingRetentionType
					|| (bFlakRetentionType
						&& (Pending.EventIndex == InAuthorizedEventIndex || Fake->MasterProjectile != nullptr));
				if (!bRetainVisualFake)
                {
					Fake->Destroy();
                }
            }
            PendingFakeProjectiles.RemoveAt(i);
        }
        // Fakes with EventIndex > InAuthorizedEventIndex: LEAVE ALONE
        // They're not rejected, just not processed yet
    }

    // Clear confirmed retries from queue
    for (int32 i = ResendFireEvents.Num() - 1; i >= 0; i--)
    {
        if (ResendFireEvents[i].FireModeNum == FireModeNum &&
            ResendFireEvents[i].FireEventIndex <= InAuthorizedEventIndex)
        {
            ResendFireEvents.RemoveAt(i);
        }
    }

    if (ResendFireEvents.Num() == 0)
    {
        GetWorldTimerManager().ClearTimer(ResendFireHandle);
    }
}




void AUTWeaponFix::ClearPendingFakeProjectiles()
{
    // Don't destroy - just stop tracking. 
    // Valid projectiles should live, rejected ones will have been destroyed already.
    PendingFakeProjectiles.Empty();
}


// 5. SERVER HANDLER (Start Fire)
// This receives the retry packet
void AUTWeaponFix::ResendServerStartFireFixed_Implementation(uint8 FireModeNum,
    int32 InFireEventIndex, float ClientTimestamp, FRotator ClientViewRot,
    AUTCharacter* ClientHitChar, uint8 ZOffset, FVector ClientHeadOffset,
    float ClientMoveTime, FVector_NetQuantize10 ClientFireLoc)
{
    // DUPLICATE CHECK
    // If the server already processed this index (or a newer one), ignore this packet.
    if (AuthoritativeFireEventIndex.IsValidIndex(FireModeNum))
    {
        int32 LastIdx = AuthoritativeFireEventIndex[FireModeNum];

        // Wrap-around safe check: if the index is <= last seen, it's old.
        if (InFireEventIndex <= LastIdx && (LastIdx - InFireEventIndex) < 100)
        {
            NCFireDiagnostics::Record(this, TEXT("RETRY_IGNORED"), FireModeNum, InFireEventIndex, 0, TEXT("reason=watermark_not_newer"));
            return; // Already processed; this watermark is not proof that a shot spawned.
        }
    }

    // Set flag so internal logic knows this is a delayed/retry shot
    bNetDelayedShot = true;

    // Execute the same implementation with the same logical payload. The retry-only
    // context still lets projectile spawning compensate for network delay.
    const bool bWasRetry = FixedRetryWeapons.Contains(this);
    FixedRetryWeapons.Add(this);
    ServerStartFireFixed_Implementation(FireModeNum, InFireEventIndex, ClientTimestamp,
        ClientViewRot, ClientHitChar, ZOffset, ClientHeadOffset, ClientMoveTime, ClientFireLoc);
    if (!bWasRetry) FixedRetryWeapons.Remove(this);

    bNetDelayedShot = false;
}

// 6. SERVER HANDLER (Stop Fire)
void AUTWeaponFix::ResendServerStopFireFixed_Implementation(uint8 FireModeNum,
    int32 InFireEventIndex)
{
    bNetDelayedShot = true;
    ServerStopFireFixed_Implementation(FireModeNum, InFireEventIndex);
    bNetDelayedShot = false;
}

bool AUTWeaponFix::ResendServerStartFireFixed_Validate(uint8 FireModeNum,
    int32 InFireEventIndex, float ClientTimestamp, FRotator ClientViewRot,
    AUTCharacter* ClientHitChar, uint8 ZOffset, FVector ClientHeadOffset,
    float ClientMoveTime, FVector_NetQuantize10 ClientFireLoc)
{
    return FMath::IsFinite(ClientMoveTime) && !ClientFireLoc.ContainsNaN() && ValidateStartFireFixedPayload(FireModeNum, InFireEventIndex, ClientTimestamp,
        ClientViewRot, ClientHeadOffset);
}

bool AUTWeaponFix::ResendServerStopFireFixed_Validate(uint8 FireModeNum,
    int32 InFireEventIndex)
{
    return FireModeNum < GetNumFireModes() && InFireEventIndex >= 0;
}


// =========================================================================
// PROJECTILE REWIND LAG COMPENSATION
// =========================================================================

void AUTWeaponFix::NotifyFakeProjectileHit(AUTCharacter* HitTarget, const FVector& HitLocation, uint8 FireModeNum,
	AUTProjectile* SourceProj)
{
	// During replay playback, skip all rewind/prediction logic
	UWorld* W = GetWorld();
	if (W && W->DemoNetDriver && W->DemoNetDriver->IsPlaying())
	{
		return;
	}

	if (!bEnableProjectileRewind || !HitTarget)
	{
		return;
	}

	const AUTPlusProj_Rocket* LoadedRocket = Cast<AUTPlusProj_Rocket>(SourceProj);
	const AUTPlusProj_FlakShell* FlakShell = Cast<AUTPlusProj_FlakShell>(SourceProj);
	if (FlakShell)
	{
		// Missing initial replication must never become an ambiguous FIFO claim.
		if (FlakShell->bFakeClientProjectile || FlakShell->ShotId == 0
			|| FlakShell->FiringWeapon != this || FlakShell->GetInstigator() != UTOwner)
			return;
		FireModeNum = 1;
	}
	if (LoadedRocket && LoadedRocket->LoadedVolleyId != 0)
	{
		// Never downgrade an unavailable/stale loaded identity into a primary/FIFO claim.
		if (LoadedRocket->LoadedVolleyWeapon != this || LoadedRocket->LoadedOwnershipEpoch == 0
			|| LoadedRocket->LoadedRocketOrdinal >= NCRocketVolley::MaxRockets
			|| LoadedRocket->GetInstigator() != UTOwner)
			return;
		FireModeNum = 1;
	}
	else
	{
		LoadedRocket = nullptr;
	}

	// Client-side hitsound prediction for projectile weapons.
	// Deliberately AFTER the bEnableProjectileRewind gate: this is the claim
	// path, so a weapon with rewind disabled must not produce a predicted
	// hitsound for a hit it never claims (UTPlusProj_StingerShard's comment
	// already documented that contract — previously the block sat above the
	// gate and broke it).
	if (Role != ROLE_Authority && IsHighConfidencePredictedHitsoundTarget(HitTarget))
	{
		AClientHitsounds* HitsoundsMut = FindClientHitsoundsMutator();
		if (HitsoundsMut)
		{
			AUTGameState* HitsoundGS = GetWorld() ? GetWorld()->GetGameState<AUTGameState>() : nullptr;
			const bool bFriendlyTarget = HitsoundGS && HitsoundGS->OnSameTeam(UTOwner, HitTarget);

			// Prefer the reporting projectile's OWN damage. `this` is the weapon the
			// shooter is holding right now, which is not necessarily the one that fired:
			// ProjClass[FireModeNum] on a swapped-to weapon estimates a completely
			// different projectile (rocket in flight + switch to flak => flak shard's
			// damage). The instance also carries Blueprint-authored overrides, which the
			// C++ CDO of a stock class does not.
			int32 EstDamage = 0;
			if (SourceProj != nullptr)
			{
				EstDamage = SourceProj->DamageParams.BaseDamage;
			}
			else if (ProjClass.IsValidIndex(FireModeNum) && ProjClass[FireModeNum])
			{
				if (AUTProjectile* DefProj = ProjClass[FireModeNum]->GetDefaultObject<AUTProjectile>())
				{
					EstDamage = DefProj->DamageParams.BaseDamage;
				}
			}
			// Mirror the server broadcast's amp scaling (see the hitscan site).
			if (UTOwner != nullptr)
			{
				EstDamage = FMath::TruncToInt(UTOwner->DamageScaling * (float)EstDamage);
			}
			if (bFriendlyTarget || EstDamage > 0)
			{
				HitsoundsMut->PlayClientPredictedHitsound(EstDamage, bFriendlyTarget);
			}
		}
	}

	if (FlakShell)
	{
		ServerFlakShellHitClaim(HitTarget, HitLocation, FlakShell->ShotId);
	}
	else if (LoadedRocket)
	{
		ServerLoadedRocketHitClaim(HitTarget, HitLocation, LoadedRocket->LoadedOwnershipEpoch,
			LoadedRocket->LoadedVolleyId, LoadedRocket->LoadedRocketOrdinal);
	}
	else
	{
		ServerProjectileHitClaim(HitTarget, HitLocation, FireModeNum);
	}
}

void AUTWeaponFix::ClearFlakShellClaims()
{
	// Old identities cannot follow a dropped cannon to a new ownership lifetime,
	// even when the same pawn picks it back up. Do not reset NextFlakShotId.
	// Ordinary weapon switching does not call Removed and keeps live claims valid.
	for (int32 i = ActiveServerProjectiles.Num() - 1; i >= 0; --i)
		if (ActiveServerProjectiles[i].FlakShotId != 0) ActiveServerProjectiles.RemoveAt(i);
}

void AUTWeaponFix::CaptureFlakShellSpawn(AUTPlusProj_FlakShell* Proj)
{
	if (Role != ROLE_Authority || !UTOwner || !Proj || Proj->bFakeClientProjectile
		|| Proj->ShotId != 0 || Proj->GetInstigator() != UTOwner)
		return;
	// Do not wrap and alias a previous identity. Four billion shells exceeds a
	// weapon actor's practical lifetime; exhaustion fails closed for hit claims.
	if (NextFlakShotId == MAX_uint32) return;
	Proj->ShotId = ++NextFlakShotId;
	Proj->FiringWeapon = this;
}

void AUTWeaponFix::PruneTrackedProjectiles(float Now)
{
	const float GraceSec = FMath::Max(0.f, CVarRocketLagCompGraceMs.GetValueOnGameThread() * 0.001f);
	for (int32 i = ActiveServerProjectiles.Num() - 1; i >= 0; --i)
	{
		const FActiveServerProjectile& Entry = ActiveServerProjectiles[i];
		const bool bLive = Entry.Projectile.IsValid() && !Entry.Projectile.Get()->bExploded
			&& !Entry.Projectile.Get()->IsPendingKillPending();
		const bool bWithinGrace = GraceSec > 0.f && Entry.ExpireTime >= 0.f
			&& Now >= Entry.ExpireTime && Now - Entry.ExpireTime <= GraceSec;
		if (!bLive && !bWithinGrace) ActiveServerProjectiles.RemoveAt(i);
	}
	while (ActiveServerProjectiles.Num() > 10) ActiveServerProjectiles.RemoveAt(0);
}

void AUTWeaponFix::OnTrackedProjectileResolved(AUTProjectile* Proj, AUTCharacter* DamagedChar)
{
	// Server-only. Snapshot a tracked projectile's final state at the moment it resolves
	// (explodes), BEFORE the engine destroys it, so the grace buffer can rewind-rescue a
	// claim that arrives after the projectile is gone. Capturing here (vs a per-tick poll)
	// gives the exact explosion position/velocity AND what it actually hit (for the
	// double-damage guard).
	if (Role != ROLE_Authority || !Proj)
	{
		return;
	}
	const float Now = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.f;
	for (FActiveServerProjectile& E : ActiveServerProjectiles)
	{
		if (E.Projectile.Get() != Proj)
		{
			continue;
		}
		E.FinalLoc = Proj->GetActorLocation();
		E.FinalVel = Proj->GetVelocity();
		E.FinalGravityZ = Proj->ProjectileMovement ? Proj->ProjectileMovement->GetGravityZ() : 0.f;
		E.BaseDamage = Proj->DamageParams.BaseDamage;
		E.Momentum = Proj->Momentum;
		E.DamageType = Proj->MyDamageType;
		float R = 0.f;
		if (Proj->CollisionComp) { R = Proj->CollisionComp->GetScaledSphereRadius(); }
		if (R <= 0.f && Proj->PawnOverlapSphere) { R = Proj->PawnOverlapSphere->GetScaledSphereRadius(); }
		E.HitRadius = (R > 0.f) ? R : 10.f;
		E.ExpireTime = Now;
		E.DamagedTarget = DamagedChar;
		break;
	}
}

void AUTWeaponFix::OnTrackedRocketExploding(AUTPlusProj_Rocket* Proj, const FVector& HitLocation,
	const FVector& HitNormal)
{
	if (Role != ROLE_Authority || !Proj || Proj->bFakeClientProjectile || Proj->bExploded
		|| Proj->LoadedVolleyId == 0)
		return;
	for (FActiveServerProjectile& Entry : ActiveServerProjectiles)
	{
		if (Entry.Projectile.Get() != Proj) continue;
		if (Entry.ExpireTime >= 0.f) return; // Snapshot only the first actual terminal transition.
		OnTrackedProjectileResolved(Proj, Cast<AUTCharacter>(Proj->ImpactedActor));
		Entry.FinalLoc = HitLocation;
		const FVector Origin = HitLocation + HitNormal;
		float AdjustedMomentum = Proj->Momentum;
		const FRadialDamageParams Params = (Proj->MasterProjectile ? Proj->MasterProjectile : Proj)
			->GetDamageParams(nullptr, HitLocation, AdjustedMomentum);
		if (Origin.ContainsNaN() || !FMath::IsFinite(Params.OuterRadius) || Params.OuterRadius < 0.f)
			return; // No trusted damage snapshot: deny exact grace, retain normal explosion.
		if (Params.OuterRadius > 0.f)
		{
			// Same candidate query as stock UTHurtRadius. Deliberately omit its LOS filter:
			// a possible splash victim is denied a later full-damage top-up, even if blocked.
			TArray<FOverlapResult> Overlaps;
			FCollisionQueryParams Query(TEXT("LoadedRocketSplashGuard"), true, Proj);
			GetWorld()->OverlapMultiByChannel(Overlaps, Origin, FQuat::Identity,
				COLLISION_TRACE_WEAPON, FCollisionShape::MakeSphere(Params.OuterRadius), Query);
			for (const FOverlapResult& Overlap : Overlaps)
			{
				if (AUTCharacter* Character = Cast<AUTCharacter>(Overlap.GetActor()))
					Entry.PossibleSplashTargets.AddUnique(Character);
			}
		}
		Entry.bLoadedExplosionObserved = true;
		return;
	}
}

void AUTWeaponFix::OnTrackedFlakExploding(AUTPlusProj_FlakShell* Proj, const FVector& HitLocation,
	const FVector& HitNormal)
{
	if (Role != ROLE_Authority || !Proj || Proj->bFakeClientProjectile || Proj->bExploded
		|| Proj->ShotId == 0 || Proj->FiringWeapon != this)
		return;
	for (FActiveServerProjectile& Entry : ActiveServerProjectiles)
	{
		if (Entry.Projectile.Get() != Proj) continue;
		if (Entry.ExpireTime >= 0.f) return;
		OnTrackedProjectileResolved(Proj, Cast<AUTCharacter>(Proj->ImpactedActor));
		Entry.FinalLoc = HitLocation;
		Entry.bFlakExplosionObserved = true;
		// A direct pawn impact has already committed this shell's direct damage.
		// A world explosion with shards can deal damage after this snapshot, well
		// outside its splash radius. Neither can safely receive a later top-up.
		if (Cast<APawn>(Proj->ImpactedActor) || (Proj->ShardClass && Proj->ShardSpawnCount > 0))
			return;
		const FVector Origin = HitLocation + HitNormal;
		float AdjustedMomentum = Proj->Momentum;
		const FRadialDamageParams Params = Proj->GetDamageParams(nullptr, HitLocation, AdjustedMomentum);
		if (Origin.ContainsNaN() || !FMath::IsFinite(Params.OuterRadius) || Params.OuterRadius < 0.f
			|| !FMath::IsFinite(Params.BaseDamage) || Params.BaseDamage < 0.f
			|| !FMath::IsFinite(AdjustedMomentum))
			return;
		Entry.BaseDamage = Params.BaseDamage;
		Entry.Momentum = AdjustedMomentum;
		if (Params.OuterRadius > 0.f)
		{
			TArray<FOverlapResult> Overlaps;
			FCollisionQueryParams Query(TEXT("FlakShellSplashGuard"), true, Proj);
			GetWorld()->OverlapMultiByChannel(Overlaps, Origin, FQuat::Identity,
				COLLISION_TRACE_WEAPON, FCollisionShape::MakeSphere(Params.OuterRadius), Query);
			for (const FOverlapResult& Overlap : Overlaps)
				if (AUTCharacter* Character = Cast<AUTCharacter>(Overlap.GetActor()))
					Entry.PossibleSplashTargets.AddUnique(Character);
		}
		Entry.bFlakGraceEligible = true;
		return;
	}
}

bool AUTWeaponFix::ServerFlakShellHitClaim_Validate(AUTCharacter* ClaimedTarget,
	FVector ClaimedHitLocation, uint32 ShotId)
{
	return true;
}

void AUTWeaponFix::ServerFlakShellHitClaim_Implementation(AUTCharacter* ClaimedTarget,
	FVector ClaimedHitLocation, uint32 ShotId)
{
	if (!Is329FireProtocolReady() || !UTOwner || ShotId == 0) return;
	ProcessProjectileHitClaim(ClaimedTarget, ClaimedHitLocation, 1, 0, 0, 0, ShotId);
}

bool AUTWeaponFix::ServerProjectileHitClaim_Validate(AUTCharacter* ClaimedTarget,
	FVector ClaimedHitLocation, uint8 ClaimedFireMode)
{
	return true;
}

void AUTWeaponFix::ServerProjectileHitClaim_Implementation(AUTCharacter* ClaimedTarget,
	FVector ClaimedHitLocation, uint8 ClaimedFireMode)
{
	ProcessProjectileHitClaim(ClaimedTarget, ClaimedHitLocation, ClaimedFireMode, 0, 0, 0);
}

bool AUTWeaponFix::ServerLoadedRocketHitClaim_Validate(AUTCharacter* ClaimedTarget,
	FVector ClaimedHitLocation, uint32 Epoch, uint32 VolleyId, uint8 Ordinal)
{
	return true;
}

void AUTWeaponFix::ServerLoadedRocketHitClaim_Implementation(AUTCharacter* ClaimedTarget,
	FVector ClaimedHitLocation, uint32 Epoch, uint32 VolleyId, uint8 Ordinal)
{
	const AUTPlusWeap_RocketLauncher* Launcher = Cast<AUTPlusWeap_RocketLauncher>(this);
	if (!Is329FireProtocolReady() || !Launcher || !UTOwner || Epoch == 0 || VolleyId == 0
		|| Ordinal >= NCRocketVolley::MaxRockets || Epoch != Launcher->LoadedOwnershipEpoch)
		return;
	// A completed volley or an ordinary weapon switch does not invalidate an in-flight rocket.
	// The server's spawn snapshot below must still belong to this pawn and exact ownership epoch.
	ProcessProjectileHitClaim(ClaimedTarget, ClaimedHitLocation, 1, Epoch, VolleyId, Ordinal);
}

void AUTWeaponFix::ProcessProjectileHitClaim(AUTCharacter* ClaimedTarget, FVector ClaimedHitLocation,
	uint8 ClaimedFireMode, uint32 ClaimedEpoch, uint32 ClaimedVolleyId, uint8 ClaimedOrdinal,
	uint32 ClaimedFlakShotId)
{
	// Master gates: per-weapon feature flag (also gates the client send) AND server kill-switch.
	if (!bEnableProjectileRewind || CVarRocketLagComp.GetValueOnGameThread() == 0)
	{
		return;
	}

	// 1. Validate target
	if (!ClaimedTarget || ClaimedTarget->IsDead() || ClaimedHitLocation.ContainsNaN())
	{
		return;
	}

	AUTGameState* GS = GetWorld()->GetGameState<AUTGameState>();
	if (GS && GS->OnSameTeam(UTOwner, ClaimedTarget))
	{
		return;
	}

	// 2. Validate shooter, anti-abuse ping cutoff, and the rewind WINDOW (seconds).
	// The window is the lookback into the target's history needed to reach the silhouette
	// the shooter shot at. ClaimedHitLocation IS that silhouette, so the lookback is the
	// shooter's FULL round-trip (snapshot age) - NOT half-RTT, and NOT the target's ping
	// (the target's own lag is already baked into its recorded positions). The window cap
	// bounds 'shot behind cover' and naturally degrades comp once RTT exceeds it.
	if (!UTOwner || !UTOwner->PlayerState)
	{
		return;
	}
	const float PingMs = UTOwner->PlayerState->ExactPing;

	// DIAGNOSTIC: log every claim that reaches here (passed target/team validation), with the
	// shooter ping and how many projectiles are currently tracked. Tells us whether claims are
	// even arriving for high-ping shooters, and whether their rocket got tracked at all.
	const int32 TrackedAtClaim = ActiveServerProjectiles.Num();
	if (RocketLagCompDbg())
	{
		UE_LOG(LogUTWeaponFix, Warning,
			TEXT("ProjRewind CLAIM: tgt=%s fm=%d ping=%.0f tracked=%d epoch=%u volley=%u ordinal=%u flakShot=%u"),
			*ClaimedTarget->GetName(), (int32)ClaimedFireMode, PingMs, TrackedAtClaim,
			ClaimedEpoch, ClaimedVolleyId, (uint32)ClaimedOrdinal, ClaimedFlakShotId);
	}

	if (PingMs > CVarRocketLagCompMaxPingMs.GetValueOnGameThread())
	{
		// DIAGNOSTIC: previously a silent return — now logged so over-cutoff shooters (e.g. Kuj
		// at ~143) show up in the log instead of vanishing.
		if (RocketLagCompDbg())
		{
			UE_LOG(LogUTWeaponFix, Warning,
				TEXT("ProjRewind REJECTED: shooter over ping cutoff (ping=%.0f > %.0f)"),
				PingMs, CVarRocketLagCompMaxPingMs.GetValueOnGameThread());
		}
		return; // shooter too laggy for projectile lag comp
	}
	const float MaxWindowMs = CVarRocketLagCompMaxWindowMs.GetValueOnGameThread();
	float WindowSec = (PingMs * 0.001f) * 1.1f; // ~full RTT + slack
	WindowSec = FMath::Clamp(WindowSec, 0.016f, MaxWindowMs * 0.001f);

	// 3. Find the real (authoritative) projectile
	// Loaded rockets match the exact spawn snapshot, even after their actor is gone.
	// Other projectiles retain FIFO by fire mode, but cannot consume identified entries.
	// Prefer a LIVE projectile; if none, fall back to the GRACE BUFFER — a matching projectile
	// that resolved (exploded) within ut.RocketLagCompGraceMs, for the close-range timing race
	// where the server projectile detonated before this ~RTT-late claim arrived.
	const float NowSec = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.f;
	const float GraceSec = FMath::Max(0.f, CVarRocketLagCompGraceMs.GetValueOnGameThread() * 0.001f);

	AUTProjectile* RealProjectile = nullptr;
	int32 FoundIndex = -1;
	int32 GraceIndex = -1;   // fallback: a matching resolved projectile still within the grace window

	// DIAGNOSTIC counters for the no-op path — distinguish "claim too late for the grace window"
	// (raise grace) from "no matching projectile tracked / resolve hook never fired" (fix the trigger).
	// Filled in as the loop prunes out-of-grace entries below.
	int32 DiagFmDroppedTooOld   = 0;    // fm-matching resolved entries past the grace window
	int32 DiagFmInvalidNoExpire = 0;    // fm-matching entries invalidated WITHOUT a resolve snapshot
	float DiagNewestDroppedAgeMs = -1.f;// age of the fm-match that MOST NEARLY fit (smallest age > grace)

	for (int32 i = 0; i < ActiveServerProjectiles.Num(); i++)
	{
		FActiveServerProjectile& Entry = ActiveServerProjectiles[i];
		const bool bMatchesClaim = Entry.FireMode == ClaimedFireMode &&
			(ClaimedFlakShotId != 0
				? Entry.FlakShotId == ClaimedFlakShotId && Entry.LoadedVolleyId == 0
					&& Entry.FiringPawn.Get() == UTOwner
				: ClaimedVolleyId != 0
				? Entry.FlakShotId == 0 && Entry.LoadedVolleyId == ClaimedVolleyId && Entry.LoadedOwnershipEpoch == ClaimedEpoch
					&& Entry.LoadedRocketOrdinal == ClaimedOrdinal && Entry.FiringPawn.Get() == UTOwner
				: Entry.LoadedVolleyId == 0 && Entry.FlakShotId == 0
					&& !Cast<AUTPlusProj_FlakShell>(Entry.Projectile.Get()));
		const bool bLive = Entry.Projectile.IsValid()
			&& !Entry.Projectile.Get()->bExploded
			&& !Entry.Projectile.Get()->IsPendingKillPending();

		if (!bLive)
		{
			// Retain a RESOLVED entry only while it's inside the grace window AND grace is on;
			// otherwise drop it. A resolved entry has ExpireTime >= 0 (set by
			// OnTrackedProjectileResolved); a never-resolved-but-now-invalid entry (ExpireTime < 0)
			// is dropped immediately as before.
			const bool bWithinGrace = (GraceSec > 0.f) && (Entry.ExpireTime >= 0.f)
				&& ((NowSec - Entry.ExpireTime) <= GraceSec);
			if (!bWithinGrace)
			{
				// DIAGNOSTIC: record fm-matching entries we're about to drop, to explain a later no-op.
				if (bMatchesClaim)
				{
					if (Entry.ExpireTime >= 0.f)
					{
						const float AgeMs = (NowSec - Entry.ExpireTime) * 1000.f;
						DiagFmDroppedTooOld++;
						if (DiagNewestDroppedAgeMs < 0.f || AgeMs < DiagNewestDroppedAgeMs)
						{
							DiagNewestDroppedAgeMs = AgeMs; // the one that most nearly fit the grace window
						}
					}
					else
					{
						DiagFmInvalidNoExpire++; // invalidated without OnTrackedProjectileResolved firing
					}
				}
				ActiveServerProjectiles.RemoveAt(i);
				i--;
				continue;
			}
			// Eligible grace fallback if it matches; remember the first (oldest) one.
			if (GraceIndex == -1 && bMatchesClaim)
			{
				GraceIndex = i;
			}
			continue;
		}

		if (!bMatchesClaim)
		{
			continue;
		}
		RealProjectile = Entry.Projectile.Get();
		FoundIndex = i;
		break; // Oldest first (array is insertion-ordered)
	}

	// Grace-buffer fallback when no LIVE projectile matched (the close-range timing race).
	bool bFromGrace = false;
	FVector GraceFinalLoc = FVector::ZeroVector;
	FVector GraceFinalVel = FVector::ZeroVector;
	float GraceFinalGravityZ = 0.f;
	float GraceHitRadius = 10.f;
	float GraceExpireTime = 0.f;
	float GraceBaseDamage = 0.f;
	float GraceMomentum = 0.f;
	TSubclassOf<UDamageType> GraceDamageType = nullptr;
	if (!RealProjectile && GraceIndex != -1)
	{
		FActiveServerProjectile& E = ActiveServerProjectiles[GraceIndex];
		// Double-damage guard: if this projectile already directly hit the CLAIMED target
		// present-time, the damage was applied by its natural collision — do NOT rescue.
		if (E.DamagedTarget.Get() == ClaimedTarget)
		{
			return;
		}
		if (ClaimedVolleyId != 0 && (!E.bLoadedExplosionObserved
			|| E.PossibleSplashTargets.Contains(ClaimedTarget)))
		{
			if (RocketLagCompDbg())
				UE_LOG(LogUTWeaponFix, Warning, TEXT("ProjRewind REJECTED: loaded grace has possible prior splash or no explosion snapshot"));
			return;
		}
		if (ClaimedFlakShotId != 0 && (!E.bFlakExplosionObserved || !E.bFlakGraceEligible
			|| E.PossibleSplashTargets.Contains(ClaimedTarget)))
		{
			if (RocketLagCompDbg())
				UE_LOG(LogUTWeaponFix, Warning, TEXT("ProjRewind REJECTED: flak grace has prior damage, possible shards/splash or no trusted explosion snapshot"));
			return;
		}
		bFromGrace = true;
		FoundIndex = GraceIndex;
		GraceFinalLoc = E.FinalLoc;
		GraceFinalVel = E.FinalVel;
		GraceFinalGravityZ = E.FinalGravityZ;
		GraceHitRadius = E.HitRadius;
		GraceExpireTime = E.ExpireTime;
		GraceBaseDamage = E.BaseDamage;
		GraceMomentum = E.Momentum;
		GraceDamageType = E.DamageType;
	}

	if (!RealProjectile && !bFromGrace)
	{
		// No live projectile AND nothing rescuable in the grace buffer. The server rocket either
		// hit the target present-time and applied damage (normal), or detonated/whiffed and its
		// grace window already expired (claim arrived too late, or grace disabled). Don't re-apply.
		if (RocketLagCompDbg())
		{
			UE_LOG(LogUTWeaponFix, Warning,
				TEXT("ProjRewind no-op: no live/grace proj (fm=%d ping=%.0f tracked=%d fmDroppedTooOld=%d newestAge=%.0fms fmInvalidNoResolve=%d grace=%.0fms) — present-time hit OR claim past grace"),
				(int32)ClaimedFireMode, PingMs, TrackedAtClaim, DiagFmDroppedTooOld, DiagNewestDroppedAgeMs, DiagFmInvalidNoExpire, GraceSec * 1000.f);
		}
		return;
	}

	// 4. Capsule dims for the rewound target. Half-height is only a BASE here —
	// posture (floor slide) is re-applied PER REWIND SAMPLE below, because the
	// shape the target had at the claimed instant, not its current shape, is
	// what the shot was aimed at. Same helper + grace window as hitscan
	// validation (see the AltCapHeight pattern in the hitscan claim search).
	const float CapRadius = ClaimedTarget->GetCapsuleComponent()->GetScaledCapsuleRadius();
	const float BaseCapHeight = ClaimedTarget->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();

	// 5. ClaimedHitLocation is a SEARCH ANCHOR only, never the damage origin (using it as the
	// origin would let a modified client convert a near-miss into a center-mass direct hit).
	// Walk the target's history across the window; find the instant its capsule passed
	// closest to the claimed point.
	float BestDelta = 0.f;
	float BestDistSq = BIG_NUMBER;
	FVector BestCenter = ClaimedTarget->GetActorLocation();
	float BestSegHalf = FMath::Max(0.f, BaseCapHeight - CapRadius);
	const float StepSec = 1.f / 240.f;
	for (float Delta = 0.f; Delta <= WindowSec + KINDA_SMALL_NUMBER; Delta += StepSec)
	{
		FVector Center = ClaimedTarget->GetRewindLocation(Delta);
		float SampleCapHeight = BaseCapHeight;
		ApplySlidePostureForValidation(ClaimedTarget, Delta, Center, SampleCapHeight);
		const float SegHalf = FMath::Max(0.f, SampleCapHeight - CapRadius);
		const FVector OnSeg = FMath::ClosestPointOnSegment(ClaimedHitLocation,
			Center - FVector(0.f, 0.f, SegHalf), Center + FVector(0.f, 0.f, SegHalf));
		const float DistSq = FVector::DistSquared(ClaimedHitLocation, OnSeg);
		if (DistSq < BestDistSq)
		{
			BestDistSq = DistSq;
			BestDelta = Delta;
			BestCenter = Center;
			BestSegHalf = SegHalf;
		}
	}

	// Anti-fabrication #1: the target must actually have occupied the claimed point.
	const float ClaimMatchTol = CapRadius + 25.f;
	if (BestDistSq > ClaimMatchTol * ClaimMatchTol)
	{
		if (RocketLagCompDbg())
		{
			UE_LOG(LogUTWeaponFix, Warning,
				TEXT("ProjRewind REJECTED: target not at claim (dist=%.1f ping=%.0f win=%.0fms)"),
				FMath::Sqrt(BestDistSq), PingMs, WindowSec * 1000.f);
		}
		return;
	}

	// 6. Reconstruct where the projectile was at the rewind instant, analytically under constant
	// gravity (rocket g=0, flak shell g<0); no history buffer needed.
	//   LIVE:  walk back from current state:  pos(t-d) = pos - vel*d + 0.5*g*d^2
	//   GRACE: the projectile resolved at GraceExpireTime at GraceFinalLoc; the rewind instant
	//          (NowSec - BestDelta) is BEFORE the explosion, so walk back from the explosion by
	//          BackDt = ExpireTime - (Now - BestDelta).
	FVector ProjPast;
	if (bFromGrace)
	{
		const float BackDt = FMath::Max(0.f, GraceExpireTime - (NowSec - BestDelta));
		ProjPast = GraceFinalLoc - (GraceFinalVel * BackDt) + FVector(0.f, 0.f, 0.5f * GraceFinalGravityZ * BackDt * BackDt);
	}
	else
	{
		const FVector ProjLoc = RealProjectile->GetActorLocation();
		const FVector ProjVel = RealProjectile->GetVelocity();
		const float GravZ = RealProjectile->ProjectileMovement ? RealProjectile->ProjectileMovement->GetGravityZ() : 0.f;
		ProjPast = ProjLoc - (ProjVel * BestDelta) + FVector(0.f, 0.f, 0.5f * GravZ * BestDelta * BestDelta);
	}

	// 7. Server-authoritative contact test. THIS owns the hit decision, not the client.
	float ProjHitRadius = 0.f;
	if (bFromGrace)
	{
		ProjHitRadius = GraceHitRadius;   // captured at resolution (real projectile is gone)
	}
	else if (RealProjectile->CollisionComp)
	{
		ProjHitRadius = RealProjectile->CollisionComp->GetScaledSphereRadius();
	}
	if (ProjHitRadius <= 0.f && !bFromGrace && RealProjectile->PawnOverlapSphere)
	{
		ProjHitRadius = RealProjectile->PawnOverlapSphere->GetScaledSphereRadius();
	}
	if (ProjHitRadius <= 0.f)
	{
		ProjHitRadius = 10.f;
	}

	const FVector SegTop = BestCenter + FVector(0.f, 0.f, BestSegHalf);
	const FVector SegBot = BestCenter - FVector(0.f, 0.f, BestSegHalf);
	const FVector OnCap = FMath::ClosestPointOnSegment(ProjPast, SegBot, SegTop);
	const float ContactDistSq = FVector::DistSquared(ProjPast, OnCap);
	const float ContactRadius = CapRadius + ProjHitRadius;

	if (ContactDistSq > ContactRadius * ContactRadius)
	{
		// Real projectile did NOT pass within the capsule at that instant: not a confirmable
		// direct hit. v1 declines (present-time already handled any true contact).
		if (RocketLagCompDbg())
		{
			UE_LOG(LogUTWeaponFix, Warning,
				TEXT("ProjRewind REJECTED: no server contact (dist=%.1f need=%.1f ping=%.0f win=%.0fms delta=%.0fms)"),
				FMath::Sqrt(ContactDistSq), ContactRadius, PingMs, WindowSec * 1000.f, BestDelta * 1000.f);
		}
		return;
	}

	// Anti-fabrication #2: the claimed point must also lie on the real projectile path.
	if (FVector::DistSquared(ProjPast, ClaimedHitLocation) > FMath::Square(ContactRadius + ClaimMatchTol))
	{
		if (RocketLagCompDbg())
		{
			UE_LOG(LogUTWeaponFix, Warning, TEXT("ProjRewind REJECTED: claim off projectile path"));
		}
		return;
	}

	// 8. LOS: never award a hit through geometry.
	FCollisionQueryParams WallParams(TEXT("ProjRewindWallCheck"), true, RealProjectile);
	WallParams.AddIgnoredActor(ClaimedTarget);
	WallParams.AddIgnoredActor(UTOwner);
	if (GetWorld()->LineTraceTestByChannel(ProjPast, BestCenter, COLLISION_TRACE_WEAPON, WallParams))
	{
		if (RocketLagCompDbg())
		{
			UE_LOG(LogUTWeaponFix, Warning, TEXT("ProjRewind REJECTED: wall between projectile and target"));
		}
		return;
	}

	// Consume before damage callbacks, which can re-enter or mutate the tracking array.
	// Repeated exact claims then have no entry and cannot award damage to another sibling.
	ActiveServerProjectiles.RemoveAt(FoundIndex);

	// 9. Confirmed direct hit at the rewound contact point.
	const FVector HitNormal = (ProjPast - OnCap).GetSafeNormal();
	// targetMoved = how far the target's authoritative capsule advanced past where the shooter
	// hit it == roughly how badly the un-compensated server test would have missed (> capsule
	// radius ~46u means this hit ONLY landed because of lag comp).
	const float TargetPingMs = ClaimedTarget->PlayerState ? ClaimedTarget->PlayerState->ExactPing : -1.f;
	const float TargetMoved = (ClaimedTarget->GetActorLocation() - BestCenter).Size();

	if (bFromGrace)
	{
		// Real projectile already exploded (close-range timing race). Apply its DIRECT-hit damage
		// ourselves — mirrors AUTProjectile::DamageImpactedActor's radial branch with MinimumDamage
		// forced to full (a direct hit deals full damage regardless of radial falloff). The
		// double-damage guard already ensured this projectile did NOT hit ClaimedTarget present-time,
		// and same-team was rejected earlier — so this is a clean rescue, not a re-application.
		if (RocketLagCompDbg())
		{
			UE_LOG(LogUTWeaponFix, Warning,
				TEXT("ProjRewind GRACE SAVE: tgt=%s fm=%d shooterPing=%.0f targetPing=%.0f win=%.0fms rewind=%.0fms graceAge=%.0fms contact=%.1f targetMoved=%.1f dmg=%.0f"),
				*ClaimedTarget->GetName(), (int32)ClaimedFireMode, PingMs, TargetPingMs,
				WindowSec * 1000.f, BestDelta * 1000.f, (NowSec - GraceExpireTime) * 1000.f,
				FMath::Sqrt(ContactDistSq), TargetMoved, GraceBaseDamage);
		}

		FUTRadialDamageEvent DmgEvent;
		DmgEvent.BaseMomentumMag = GraceMomentum;
		DmgEvent.Params = FRadialDamageParams(GraceBaseDamage, 1.0f);
		DmgEvent.Params.MinimumDamage = GraceBaseDamage; // force full damage for a direct hit
		DmgEvent.DamageTypeClass = GraceDamageType ? GraceDamageType : TSubclassOf<UDamageType>(UDamageType::StaticClass());
		DmgEvent.Origin = OnCap;
		new(DmgEvent.ComponentHits) FHitResult(ClaimedTarget, ClaimedTarget->GetCapsuleComponent(), OnCap, HitNormal);
		DmgEvent.ComponentHits[0].TraceStart = OnCap - GraceFinalVel;
		DmgEvent.ComponentHits[0].TraceEnd = OnCap + GraceFinalVel;
		DmgEvent.ShotDirection = GraceFinalVel.GetSafeNormal();
		AController* InstC = UTOwner ? UTOwner->GetController() : nullptr;
		ClaimedTarget->TakeDamage(GraceBaseDamage, DmgEvent, InstC, this);
	}
	else if (!RealProjectile->bExploded)
	{
		// Live projectile still in flight: reuse stock damage semantics — ProcessHit ->
		// DamageImpactedActor + Explode (incl. direct/splash dedup), consuming the projectile
		// (bExploded) so the present-time collision cannot also fire.
		if (RocketLagCompDbg())
		{
			UE_LOG(LogUTWeaponFix, Warning,
				TEXT("ProjRewind SAVE: tgt=%s fm=%d shooterPing=%.0f targetPing=%.0f win=%.0fms rewind=%.0fms contact=%.1f targetMoved=%.1f"),
				*ClaimedTarget->GetName(), (int32)ClaimedFireMode, PingMs, TargetPingMs,
				WindowSec * 1000.f, BestDelta * 1000.f, FMath::Sqrt(ContactDistSq), TargetMoved);
		}

		RealProjectile->ProcessHit(ClaimedTarget, ClaimedTarget->GetCapsuleComponent(), OnCap, HitNormal);
	}

}

// =========================================================================
// FIRING STATE GUARD — prevent crash when fire RPC arrives after owner death
// =========================================================================

void AUTWeaponFix::ServerUpdateFiringStates_Implementation(uint8 FireSettings)
{
    if (!Is329FireProtocolReady()) return;
	// Guard: if owner is dead/destroyed, discard the RPC.
	// Race condition: player dies, weapon is being torn down, but a replicated
	// ServerUpdateFiringStates was already in flight and arrives this frame.
	// Base class dereferences UTOwner without null check → access violation.
	if (!GetUTOwner() || GetUTOwner()->IsDead() || IsPendingKillPending())
	{
		return;
	}
    const TWeakObjectPtr<AUTCharacter> ExpectedOwner(UTOwner);
    const int32 NumModes = FMath::Min(8, FMath::Min(int32(GetNumFireModes()), FiringState.Num()));
    for (int32 Mode = 0; Mode < NumModes; ++Mode)
    {
        // An earlier mode's stock callback can synchronously remove this weapon,
        // kill the owner, or change another pending bit. Re-read each mode.
        if (!ExpectedOwner.IsValid() || UTOwner != ExpectedOwner.Get()
            || UTOwner->IsDead() || IsPendingKillPending()) return;
        UUTWeaponState* State = FiringState.IsValidIndex(Mode) ? FiringState[Mode] : nullptr;
        const bool bIncoming = (FireSettings & (1 << Mode)) != 0;
        if (NCFireDiagnostics::Enabled()) NCFireDiagnostics::Record(this, TEXT("SYNC_DECISION"), Mode, 255, 0,
            FString::Printf(TEXT("incoming=%d pendingBit=%d filtered=%d hasState=%d"), bIncoming,
                UTOwner->IsPendingFire(Mode), Cast<UUTWeaponStateFiring_Transactional>(State) != nullptr, State != nullptr), TEXT("stock"));
        if (Mode == 1 && Cast<AUTPlusWeap_RocketLauncher>(this)) continue;
        if (!State || UTOwner->IsPendingFire(Mode) == bIncoming) continue;
        const bool bFiltered = Cast<UUTWeaponStateFiring_Transactional>(State) != nullptr;
        if (FireProvenance()) UE_LOG(LogUTWeaponFix, Warning,
            TEXT("[NCFireAuth] SYNC source=StockSync weapon=%s mode=%d incoming=%d pending=%d filtered=%d state=%s"),
            *GetName(), Mode, bIncoming, UTOwner->IsPendingFire(Mode), bFiltered, *State->GetClass()->GetName());
        if (bFiltered) continue; // Suppress both synthesized Start AND Stop.
        const bool bWasSync = StockSyncWeapons.Contains(this);
        StockSyncWeapons.Add(this);
        if (bIncoming) ServerStartFire(Mode, uint8(255), true);
        else ServerStopFire(Mode, uint8(255));
        if (!bWasSync) StockSyncWeapons.Remove(this);
    }
}

// =========================================================================
// CLIENT-SIDE HITSOUND PREDICTION HELPER
// =========================================================================

AUTWeaponFix* AUTWeaponFix::FindFiringWeaponForProjectile(AUTCharacter* OwnerChar, AUTProjectile* Proj)
{
	if (OwnerChar == nullptr || Proj == nullptr)
	{
		return nullptr;
	}
	if (const AUTPlusProj_FlakShell* Shell = Cast<AUTPlusProj_FlakShell>(Proj))
	{
		// No class lookup fallback: multiple cannons or a weapon switch must not
		// route a shell to a different tracking buffer. Unmapped identity fails closed.
		AUTWeaponFix* Weapon = Shell->FiringWeapon;
		return Shell->ShotId != 0 && Weapon && !Weapon->IsPendingKillPending()
			&& Weapon->GetUTOwner() == OwnerChar && Proj->GetInstigator() == OwnerChar ? Weapon : nullptr;
	}

	if (const AUTPlusProj_Rocket* Rocket = Cast<AUTPlusProj_Rocket>(Proj))
	{
		if (Rocket->LoadedVolleyId != 0)
		{
			// Exact source weapon, including after an ordinary switch. An unmapped weapon
			// or a dropped/re-owned launcher must not fall back to another inventory actor.
			AUTPlusWeap_RocketLauncher* Launcher = Rocket->LoadedVolleyWeapon;
			return Launcher && Launcher->GetUTOwner() == OwnerChar && Proj->GetInstigator() == OwnerChar
				&& Rocket->LoadedOwnershipEpoch == Launcher->LoadedOwnershipEpoch ? Launcher : nullptr;
		}
	}

	const TSubclassOf<AUTProjectile> ProjectileClass = Proj->GetClass();
	for (TInventoryIterator<AUTWeapon> It(OwnerChar); It; ++It)
	{
		// The inventory chain can hand back a stale entry while it is mid-mutation
		// (see NCPlusCTFScoreboard.cpp), so null-check every step rather than the cast alone.
		AUTWeaponFix* const Candidate = Cast<AUTWeaponFix>(*It);
		if (Candidate != nullptr && Candidate->NCPFiredProjClasses.Contains(ProjectileClass))
		{
			return Candidate;
		}
	}

	// Nothing recorded for this class: the shooter never spawned one locally (no fake), or the
	// projectile came from a path other than SpawnNetPredictedProjectileInternal. Fall back to
	// the pre-existing held-weapon route so behaviour degrades to exactly what it was before.
	return Cast<AUTWeaponFix>(OwnerChar->GetWeapon());
}

AClientHitsounds* AUTWeaponFix::FindClientHitsoundsMutator()
{
	// Return cached pointer if still valid
	if (CachedClientHitsounds.IsValid())
	{
		return CachedClientHitsounds.Get();
	}

	UWorld* World = GetWorld();
	if (!World)
	{
		return nullptr;
	}

	// Search via TActorIterator (works on both client and server)
	for (TActorIterator<AClientHitsounds> It(World); It; ++It)
	{
		CachedClientHitsounds = *It;
		return *It;
	}

	return nullptr;
}

int32 AUTWeaponFix::GetPredictedHitsoundDamage(uint8 FireModeNum, bool bHeadshotClaimed)
{
	// Base weapons have no headshot mechanic: a head claim from this weapon is
	// positional data for the server, not a damage upgrade.
	return InstantHitInfo.IsValidIndex(FireModeNum) ? InstantHitInfo[FireModeNum].Damage : 0;
}

void AUTWeaponFix::ServerStartFire_Implementation(uint8 FireModeNum, uint8 InFireEventIndex, bool bClientFired)
{
    if (!Is329FireProtocolReady() || (FireModeNum == 1 && Cast<AUTPlusWeap_RocketLauncher>(this))) return;
    NCFireDiagnostics::FStockScope TraceRpc(this, FireModeNum, InFireEventIndex, true,
        StockSyncWeapons.Contains(this) || InFireEventIndex == 255, TEXT("ServerStartFire"));
    Super::ServerStartFire_Implementation(FireModeNum, InFireEventIndex, bClientFired);
}

void AUTWeaponFix::ServerStartFireOffset_Implementation(uint8 FireModeNum, uint8 InFireEventIndex, uint8 ZOffset, bool bClientFired)
{
    if (!Is329FireProtocolReady() || (FireModeNum == 1 && Cast<AUTPlusWeap_RocketLauncher>(this))) return;
    NCFireDiagnostics::FStockScope TraceRpc(this, FireModeNum, InFireEventIndex, true,
        StockSyncWeapons.Contains(this) || InFireEventIndex == 255, TEXT("ServerStartFireOffset"));
    Super::ServerStartFireOffset_Implementation(FireModeNum, InFireEventIndex, ZOffset, bClientFired);
}

void AUTWeaponFix::ResendServerStartFire_Implementation(uint8 FireModeNum, uint8 InFireEventIndex, bool bClientFired)
{
    if (!Is329FireProtocolReady() || (FireModeNum == 1 && Cast<AUTPlusWeap_RocketLauncher>(this))) return;
    NCFireDiagnostics::Record(this, TEXT("STOCK_RETRY"), FireModeNum, InFireEventIndex, 0, TEXT("route=ResendServerStartFire"), TEXT("stock"));
    Super::ResendServerStartFire_Implementation(FireModeNum, InFireEventIndex, bClientFired);
}

void AUTWeaponFix::ResendServerStartFireOffset_Implementation(uint8 FireModeNum, uint8 InFireEventIndex, uint8 ZOffset, bool bClientFired)
{
    if (!Is329FireProtocolReady() || (FireModeNum == 1 && Cast<AUTPlusWeap_RocketLauncher>(this))) return;
    NCFireDiagnostics::Record(this, TEXT("STOCK_RETRY"), FireModeNum, InFireEventIndex, 0, TEXT("route=ResendServerStartFireOffset"), TEXT("stock"));
    Super::ResendServerStartFireOffset_Implementation(FireModeNum, InFireEventIndex, ZOffset, bClientFired);
}

void AUTWeaponFix::ServerStopFire_Implementation(uint8 FireModeNum, uint8 InFireEventIndex)
{
    if (!Is329FireProtocolReady() || (FireModeNum == 1 && Cast<AUTPlusWeap_RocketLauncher>(this))) return;
    NCFireDiagnostics::FStockScope TraceRpc(this, FireModeNum, InFireEventIndex, false,
        StockSyncWeapons.Contains(this) || InFireEventIndex == 255, TEXT("ServerStopFire"));
    Super::ServerStopFire_Implementation(FireModeNum, InFireEventIndex);
}

void AUTWeaponFix::ServerStopFireRecent_Implementation(uint8 FireModeNum, uint8 InFireEventIndex)
{
    if (!Is329FireProtocolReady() || (FireModeNum == 1 && Cast<AUTPlusWeap_RocketLauncher>(this))) return;
    NCFireDiagnostics::FStockScope TraceRpc(this, FireModeNum, InFireEventIndex, false,
        StockSyncWeapons.Contains(this) || InFireEventIndex == 255, TEXT("ServerStopFireRecent"));
    Super::ServerStopFireRecent_Implementation(FireModeNum, InFireEventIndex);
}

// Observe stock validation exactly once; no inference from PendingFire or shared counters.
bool AUTWeaponFix::ValidateFireEventIndex(uint8 FireModeNum, uint8 InFireEventIndex)
{
    const uint8 Before = FireEventIndex;
    const bool Accepted = Super::ValidateFireEventIndex(FireModeNum, InFireEventIndex);
    NCFireDiagnostics::StockValidated(this, FireModeNum, InFireEventIndex, Before, FireEventIndex, Accepted);
    return Accepted;
}
void AUTWeaponFix::QueueResendFire(bool bIsStartFire, uint8 FireModeNum, uint8 InFireEventIndex, uint8 ZOffset, bool bClientFired)
{
    NCFireDiagnostics::StockSent(this, FireModeNum, InFireEventIndex, bIsStartFire, bClientFired);
    Super::QueueResendFire(bIsStartFire, FireModeNum, InFireEventIndex, ZOffset, bClientFired);
}
void AUTWeaponFix::EndFiringSequence(uint8 FireModeNum)
{
    NCFireDiagnostics::SequenceBegin(this, FireModeNum, false);
    Super::EndFiringSequence(FireModeNum);
    NCFireDiagnostics::SequenceEnd(this, FireModeNum, false, true);
}
void AUTWeaponFix::DescribeFireTraceLayout()
{
    if (!NCFireDiagnostics::Enabled()) return;
    for (int32 Mode = 0; Mode < FiringState.Num(); ++Mode)
        NCFireDiagnostics::Layout(this, uint8(Mode), FiringState[Mode]);
}
