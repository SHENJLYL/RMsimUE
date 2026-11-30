#pragma once
#include "RMUCTacticalRules.h"
#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "RMUCFieldRules.h"
#include "RMUCFieldDeviceVisuals.h"
#include "RMUCDartStation.h"
#include "RMUCDartBallistics.h"
#include "RMUCDartVisual.h"
#include "RMUCRuneRules.h"
#include "RMUCRuneClientBridge.h"
#include "RMUCSupplyRules.h"
#include "RMUCTechCoreRules.h"
#include "RMUCFieldZones.h"
#include "RMUCHighlandTraversal.h"
#include "RMUCInfantryAI.h"
#include "RMUCAerialRules.h"
#include "RMUCAerialVisual.h"
#include "Rhine3DHud.h"
#include "RMUCGameReferee.generated.h"

class AVehicleRig;
class ACameraActor;
class AStaticMeshActor;
class UStaticMeshComponent;
class UMaterialInstanceDynamic;
class AHUD;
class UCanvas;
class UTexture2D;
class FJsonObject;

enum class ERMUCGameProgress : uint8
{
    NotStart = 0,
    Preparation = 1,
    SelfChecking = 2,
    CountDown = 3,
    Running = 4,
    GameOver = 5
};

enum class ERMUCHpDeductionReason : uint8
{
    ArmorHit = 0,
    SystemOffline = 1,
    OverShootSpeed = 2,
    OverHeat = 3,
    OverPower = 4,
    ArmorCollision = 5,
    Dart = 6 // Simulator-internal; legacy armor-damage protocol keeps its published values.
};

struct FRMUCMatchRobotSpawn
{
    AVehicleRig* Vehicle = nullptr;
    bool bRed = true;
    int32 RobotNumber = 7; // 7 = Auto Sentry, 3/4 = Standard Infantry
    bool bAiControlled = false;
};

struct FRMUCDartOnboardFeedState
{
    bool bActive = false;
    bool bFlying = false;
    bool bSignalLost = false;
    double FeedAgeS = 0.0;
    double SignalLostAgeS = 0.0;
    FVector CameraLocation = FVector::ZeroVector;
    FRotator CameraRotation = FRotator::ZeroRotator;
    FVector TargetWorldCm = FVector::ZeroVector;
    bool bGreenLightDetected = false;
    bool bUsePixelDetection = false;
    float DetNormU = 0.5f;
    float DetNormV = 0.5f;
    FVector2D DetBBoxMin = FVector2D(0.5, 0.5);
    FVector2D DetBBoxMax = FVector2D(0.5, 0.5);
    float GreenLightConfidence = 0.f;
    float TargetRangeM = 0.f;
    float RudderDeg = 0.f;
    float SpeedMps = 0.f;
    bool bLastHit = false;
};

UCLASS()
class RMSIM_API ARMUCGameReferee : public AActor
{
    GENERATED_BODY()
public:
    ARMUCGameReferee();
    virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
    bool Initialize(
        AVehicleRig* Vehicle,
        const FString& VehicleRigFilename,
        const FString& MapFilename,
        const FString& SpawnTeam,
        const TMap<FString, AStaticMeshActor*>& ArenaMapBoxes,
        FString& Error, AVehicleRig* Opponent = nullptr,
        int32 PrimaryRobotNumber = 7,
        const TArray<FRMUCMatchRobotSpawn>& ExtraRobots = {}, bool bPrimaryAiControlled = false);
    void Advance(
        double DeltaSeconds,
        bool bFirePressed,
        const FTransform& MuzzleTransform,
        const FVector& AimTargetWorldCm,
        bool bHasAimTarget,
        bool bHasMuzzle);
    void DrawMatchHud(AHUD* Hud, UCanvas* Canvas, double GyroRadS, bool bManualAimLocked = false) const;
    double GetOwnDartBlackoutRemaining() const;
    bool DrawDartBlackout(AHUD* Hud, UCanvas* Canvas) const;
    bool DartBlackoutMapScreenToWorld(const FVector2D& ViewportPixels, const FVector2D& Pixel, FVector2D& OutRos) const;
    TSharedRef<FJsonObject> State() const;
    TSharedRef<FJsonObject> StateFor(const AVehicleRig* Robot) const;
    FString RequestRosShot(AVehicleRig* Robot, const FTransform& MuzzleTransform);
    void SetRosFlywheels(AVehicleRig* Robot, bool bRequested);
    void BindRosCompetitor(AVehicleRig* Robot) { if (Robot) RosCompetitors.AddUnique(Robot); }
    bool IsRosCompetitor(const AVehicleRig* Robot) const { return Robot && RosCompetitors.Contains(const_cast<AVehicleRig*>(Robot)); }
    bool IsChassisPoweredFor(const AVehicleRig* Robot) const;
    bool GetChassisPowerBudgetFor(const AVehicleRig* Robot, double& OutPowerLimitW, double& OutBufferEnergyJ, double& OutMeasuredPowerW) const;
    bool IsInfantryAiControlledFor(const AVehicleRig* Robot) const;
    bool IsSimMatchAutonomyActive(const AVehicleRig* Robot) const;
    bool SetSimMatchStance(const AVehicleRig* Robot, const FString& Stance);
    bool IsFpvVideoCutFor(const AVehicleRig* Robot) const;
    FString CompactStatusText() const;

    // Interactive referee controls (F6 Start, F7 Reset, F8 Swap Team, F9 Test Self-Hit, F10 Toggle Debug)
    void StartMatchNow();
    void ResetMatch(bool bWithCountdown = false);
    void ToggleFriendlyTeam();
    void InjectSelfArmorHit(int32 ArmorId = 0, int32 Damage = 20);
    FString RequestClientRune(AVehicleRig* Vehicle);
    int32 GetVisualRuneMode(const AVehicleRig* Vehicle, bool& bRed, bool* bLampsBlanked = nullptr) const;
    bool SuggestVirtualRunePath(const FVector& Start, const FVector& End, FVector& Velocity) const;
    FString RequestInfantryClientRune(bool bRed, int32 RobotNumber);
    TSharedRef<FJsonObject> RuneClientState() const;
    void RequestOwnDartGate();
    void ToggleOwnDartTray();
    void CycleOwnDartTarget();
    void DrawDartBlackoutSnow(AHUD* Hud, UCanvas* Canvas, double RemainingSeconds) const;
    void SetDartOnlyTestMode(bool bEnabled);
    bool IsDartOnlyTestMode() const { return bDartOnlyTestMode; }
    void SetCommanderSeatActive(bool bActive, bool bRedTeam);
    bool IsCommanderSeatActive() const { return bCommanderSeatActive; }
    void SetDartSeatOccupied(bool bRed, bool bOccupied);
    bool IsDartSeatOccupied(bool bRed) const { return bDartSeatOccupied[bRed ? 0 : 1]; }
    void ApplyExternalDartCommand(bool bRed, const TSharedPtr<FJsonObject>& Cmd);
    TSharedRef<FJsonObject> GetDartTelemetryJson(bool bRed) const;
    bool GetDartCameraPose(bool bRed, int32 CameraIndex, FVector& OutLocation, FRotator& OutRotation,
        float& OutFov, FString& OutLabel) const;
    bool GetActiveOnboardDartFeed(bool bRed, FRMUCDartOnboardFeedState& OutFeed) const;
    void DrawOnboardDartCameraOverlay(AHUD* Hud, UCanvas* Canvas, const FRMUCDartOnboardFeedState& Feed) const;
    void DrawCommanderHud(AHUD* Hud, UCanvas* Canvas, const FString& ActiveCameraLabel) const;
    void SetCommanderCameraLabel(const FString& Label) { CommanderCameraLabel = Label; }
    void GetFriendlyRobots(TArray<AVehicleRig*>& OutVehicles, TArray<int32>& OutNumbers) const;
    void RequestOwnAmmoPurchase();
    void RequestSentryAmmoPurchase(const AVehicleRig* Vehicle, bool bRemote);
    void RequestOwnRemoteHeal();
    bool RequestRemoteHealFor(const AVehicleRig* Vehicle);
    bool RequestTechCoreAssembly(bool bRed, int32 Level);
    bool RequestAmmo42mmPurchase(bool bRed, bool bRemote);
    int32 GetTeamLevelCap(bool bRed) const { return TechCoreRules.TeamLevelCap(bRed ? 0 : 1); }
    int32 GetTeamTechCoreLevel(bool bRed) const { return TechCoreRules.Get(bRed ? 0 : 1).MaxCompletedLevel; }
    int32 GetTeamTechCoreCoinsPer10s(bool bRed) const { return TechCoreRules.Get(bRed ? 0 : 1).CoinsPer10s; }
    int32 GetTeamPermanentDefencePct(bool bRed) const { return TechCoreRules.PermanentDefencePercent(bRed ? 0 : 1); }
    bool Is42mmDamageMasked(bool bRed) const { return Heavy42mmMasks[bRed ? 0 : 1].IsMasked(MatchElapsedSeconds); }
    // RMUC 2027 §5.7.4 Game-ified Radar Tactical Controls (no multi-GPU vision/robot-link overhead; §5.2 Adaptive Armor deferred)
    bool RequestRadarDoubleVulnerability(bool bRed);
    bool RequestRadarJammerUpgrade(bool bRed);
    bool RequestRadarJammerAction(bool bRed);
    bool RequestOwnRadarDoubleVulnerability() { return RequestRadarDoubleVulnerability(bFriendlyRed); }
    bool RequestOwnRadarJammerUpgrade() { return RequestRadarJammerUpgrade(bFriendlyRed); }
    bool RequestOwnRadarJammerAction() { return RequestRadarJammerAction(bFriendlyRed); }
    bool IsCommanderDecrypting() const { return CommanderDecryptPuzzle.bActive; }
    void SubmitCommanderDecryptDir(ERMUCDecryptDir Dir);
    void SubmitCommanderDecryptConfirm();
    void AbortCommanderDecrypt();
    const FRMUCRadarRules& GetRadarRules() const { return RadarRules; }
    const FRMUCRadarDecryptionPuzzle& GetCommanderDecryptPuzzle() const { return CommanderDecryptPuzzle; }
    // RMUC 2027 §§3.2.1/4.3.2.2/5.1.1/7.2.2.3 Autonomous Micro-Aerial System (fully autonomous; no operator launch/recall toggle)
    const FRMUCAerialSystemRules& GetAerialRules() const { return AerialRules; }
    static FVector GetRadarStandLocationCm(bool bRed) { return bRed ? FVector(1360.0, 0.0, 380.0) : FVector(-1360.0, 0.0, 380.0); }
    static FRotator GetRadarStandRotation(bool bRed) { return bRed ? FRotator(-16.0, 180.0, 0.0) : FRotator(-16.0, 0.0, 0.0); }
    bool IsLocalHumanVehicleSeat() const
    {
        return !bCommanderSeatActive && !bDartOnlyTestMode && OwnSlot() &&
            !OwnSlot()->bAiControlled && !IsRosCompetitor(Rig);
    }
    // Consumes only an already confirmed virtual detector event.
    bool ConfirmDartDetector(bool bRed, ERMUCDartTarget Target, bool bPhysicalArrival = false);
    void ToggleDebugOverlay() { bShowDebugOverlay = !bShowDebugOverlay; }
    bool IsDebugOverlayVisible() const { return bShowDebugOverlay; }

    bool IsFriendlyRed() const { return bFriendlyRed; }
    int32 GetOwnRobotNumber() const { return PrimaryRobotNumber; }
    int32 GetOwnHp() const { return Own().Hp; }
    int32 GetOwnMaxHp() const { return OwnSlot() ? OwnSlot()->MaxHp() : SentryMaxHp; }
    double GetOwnHeatLimit() const { return OwnSlot() ? OwnSlot()->HeatLimit() : BarrelHeatLimit; }
    bool IsOwnAlive() const { return GetOwnHp() > 0; }
    bool IsChassisPowered() const { return IsChassisPoweredFor(Rig); }
    bool IsShooterLocked() const { return Own().ShooterLocked(); }
    double GetOwnChassisBufferEnergyJ() const { return Own().ChassisBufferEnergyJ; }
    bool IsFpvVideoCut() const { return IsFpvVideoCutFor(Rig); }
    bool RequestInstantRespawn();
    int32 GetInstantRespawnCost() const;
    AVehicleRig* GetEnemyRig() const { return EnemyRig; }
#if WITH_DEV_AUTOMATION_TESTS
    AActor* GetRuneProbeCamera() const;
#endif

private:
    enum class EProjectileHit : uint8 { None, Armor, Rune };

    struct FProjectile
    {
        FVector Position = FVector::ZeroVector;
        FVector Velocity = FVector::ZeroVector;
        double Age = 0.0;
        int32 BounceCount = 0;
        bool bFromRed = true;
        bool bDamageCredited = false;
        TWeakObjectPtr<AVehicleRig> ShooterRig;
        UStaticMeshComponent* Visual = nullptr;
        TWeakObjectPtr<class UPointLightComponent> Light;
    };

    struct FArenaMatBinding
    {
        UMaterialInstanceDynamic* Mat = nullptr;
        FName EmissiveParam = NAME_None;
        FName ColorParam = NAME_None;
        FLinearColor BaseEmissive = FLinearColor::Black;
        FLinearColor BaseColor = FLinearColor::White;
    };

    UPROPERTY() AVehicleRig* Rig = nullptr;
    UPROPERTY() AVehicleRig* EnemyRig = nullptr;
    UPROPERTY() TArray<AVehicleRig*> RosCompetitors;

    // Direct bindings to REAL RMUC2027 arena actors from FMapStage::MapBoxes
    UPROPERTY() AStaticMeshActor* VisualBaseActor = nullptr;
    UPROPERTY() AStaticMeshActor* CollisionBaseActor = nullptr;
    UPROPERTY() AStaticMeshActor* CollisionCentrePlatform = nullptr;
    UPROPERTY() AStaticMeshActor* VisualRedFortress = nullptr;
    UPROPERTY() AStaticMeshActor* VisualBlueFortress = nullptr;
    UPROPERTY() AStaticMeshActor* VisualRedResource = nullptr;
    UPROPERTY() AStaticMeshActor* VisualBlueResource = nullptr;

    // Dynamic LED materials bound directly to the real aim_sentry vehicle armor LED slots
    TArray<UMaterialInstanceDynamic*> OwnLedMats;
    TArray<UMaterialInstanceDynamic*> EnemyLedMats;
    struct FVehicleArmorLight
    {
        TWeakObjectPtr<UMaterialInstanceDynamic> NativeBars;
    };
    FVehicleArmorLight OwnArmor, EnemyArmor;
    UPROPERTY() UTexture2D* SentrySticker = nullptr;
    TArray<FArenaMatBinding> ArenaBaseMats;
    TArray<FArenaMatBinding> ArenaFortressMats[2];
    TWeakObjectPtr<class UPointLightComponent> BaseIndicatorLights[2];
    TWeakObjectPtr<class UPointLightComponent> BaseGuideLights[2];
    TWeakObjectPtr<class UPointLightComponent> FortressLights[2];

    // 1:1 Official RMUC 2026 Client UI & Architectural RMUC2027 Minimap Textures (loaded from assets/ui/rmuc2026/)
    UPROPERTY() UTexture2D* TexTopChrome = nullptr;
    UPROPERTY() UTexture2D* TexCenterReticle = nullptr;
    UPROPERTY() UTexture2D* TexBottomLeftRed = nullptr;
    UPROPERTY() UTexture2D* TexBottomLeftBlue = nullptr;
    UPROPERTY() UTexture2D* TexBottomCenter = nullptr;
    UPROPERTY() UTexture2D* TexMinimap = nullptr;
    UPROPERTY() UTexture2D* TexDigitsAtlas = nullptr;

    TArray<FProjectile> Projectiles;
    bool bShowDebugOverlay = false;

    // Match state (Protocol V1.7.0 0x0001)
    ERMUCGameProgress GameProgress = ERMUCGameProgress::Running;
    double StageRemainSeconds = 420.0;
    double MatchElapsedSeconds = 0.0;
    int32 RedScore = 0;
    int32 BlueScore = 0;
    double RedControlSeconds = 0.;
    double BlueControlSeconds = 0.;
    int32 RedAttackDamage = 0;
    int32 BlueAttackDamage = 0;
    FString WinnerText;
    FString BannerEventText;
    double BannerEventTimer = 0.0;
    TArray<FString> RecentEvents;
    TArray<FRhine3DBroadcastItem> StructuredBroadcasts;

    // Friendly team & IDs
    bool bFriendlyRed = true; // true = Red, false = Blue
    int32 PrimaryRobotNumber = 7; // 7 = Sentry, 3/4 = Infantry
    static constexpr int32 SentryMaxHp = 400;
    using FieldTeam = FRMUCFieldRules::Team;
    static constexpr int32 OutpostMaxHp = FRMUCFieldRules::OutpostMaxHp;
    static constexpr int32 BaseMaxHp = FRMUCFieldRules::BaseMaxHp;
    FRMUCFieldRules FieldRules;
    FRMUCRuneRules RuneRules;
    FRMUCTechCoreRules TechCoreRules;
    FRMUCRadarRules RadarRules;
    FRMUCRadarDecryptionPuzzle CommanderDecryptPuzzle;
    FRMUCAerialSystemRules AerialRules;
    FRMUCAerialVisualSystem AerialVisuals;
    void StepAerialSystem(double DeltaSeconds);
    int32 NextDecryptModeCycle = 0;
    double RadarScanAccum = 0.0;
    double RadarAiAccum = 0.0;
    double RadarAiDecryptAccum[2] = { 0.0, 0.0 };
    void HandleCommanderDecryptOutcome(ERMUCDecryptOutcome Outcome);
    std::array<FRMUC42mmDamageMask, 2> Heavy42mmMasks;
    std::array<FRMUCSupplyRules, 2> HeavySupplyRules;
    std::array<int32, 2> TeamPurchasedAmmo42mm{};
    std::array<int32, 2> TeamAllowance42mm{};
    std::array<int32, 2> Team42mmShotsFired{};
    TUniquePtr<FRMUCRuneClientBridge> RuneClientBridge;
    FRMUCDartStation RedDart, BlueDart;
    struct FDartFlight
    {
        FRMUCDartVisual Visual, StagedVisual;
        FTransform StagedPose = FTransform::Identity;
        double StagingStartedAt = -1., HandoffStartedAt = -1.;
        FVector Start = FVector::ZeroVector, Previous = FVector::ZeroVector;
        FVector Destination = FVector::ZeroVector, DetectorStart = FVector::ZeroVector;
        FVector DetectorAnchor = FVector::ZeroVector, DetectorPosition = FVector::ZeroVector;
        ERMUCDartTarget Target = ERMUCDartTarget::Outpost, DisplayTarget = ERMUCDartTarget::Outpost;
        double LaunchedAt = 0., NextLaunch = 0., SelectedAt = 0., FixedOffset = 0.;
        double PlacementStart = 0., BaseHeadOffset = 0.;
        bool bDetectorPrepared = false;
        bool bFlying = false;

        // 400 Hz realistic ballistics, variable spring compression & onboard green-light rudder guidance
        FRMUCDartFlightState PhysicsState;
        // Nominal target preset (computed immediately on target selection, even while gate is closed)
        double PresetPullFraction = 0.65;
        double PresetYawOffsetDeg = 0.0;
        double PresetPitchDeg = 0.0;
        double PresetLaunchSpeedMps = 15.0;
        double PresetHorizDistM = 0.0;
        ERMUCDartTarget LastPresetTarget = ERMUCDartTarget::Outpost;
        bool bHasPresetTarget = false;
        double LaunchYawRad = 0.0;
        // Real physical laser rangefinder + optical angle measurement (populated after gate opens)
        bool bLaserValid = false;
        double LaserSlantDistM = 0.0;
        double LaserHorizDistM = 0.0;
        double LaserMeasuredYawDeg = 0.0;
        double LaserMeasuredPitchDeg = 0.0;
        FVector LaserHitPointCm = FVector::ZeroVector;
        double LaserLastValidAt = -10.0;
        double NextLauncherOpticsAt = -1.0;
        // Real onboard 525nm camera pixel-level detection state (used for terminal visual guidance)
        FRMUCDartVisionMeasurement LastVisionMeas;
        bool bUseRealVisionForShot = false;
        double NextFlightVisionAt = -1.0;
        double LastVisionNormU = 0.5;
        double LastVisionNormV = 0.5;
        FVector2D LastVisionBBoxMin = FVector2D(0.5, 0.5);
        FVector2D LastVisionBBoxMax = FVector2D(0.5, 0.5);
        int32 LastVisionPixels = 0;

        double TargetPullFraction = 1.0;
        double TargetYawOffsetDeg = 0.0;
        double CurrentYawOffsetDeg = 0.0;
        double PlannedLaunchSpeedMps = 20.0;
        double TargetHorizDistM = 0.0;
        FString LaserFilterLabel = TEXT("预设就位 // 待开闸激光测距");
        double CameraFeedStartedAt = -10.0;
        bool bCameraFeedWasActive = false;
        int32 PendingManualLaunches = 0;
        double MovingTargetPhaseRad = 0.0;
        double PhysicsAccumSeconds = 0.0;
        bool bUseRealBallistics = true;
        bool bGuidanceEnabledForShot = true;
        FVector LastImpactErrorCm = FVector::ZeroVector;
        bool bLastShotHit = false;
        int32 TotalShotsFired = 0;
        int32 TotalShotsHit = 0;
        double ImpactedAt = -10.0;
        FVector LastOnboardCamPos = FVector::ZeroVector;
        FRotator LastOnboardCamRot = FRotator::ZeroRotator;
        TArray<FVector> DebugTrailPoints;
    };
    std::array<FDartFlight, 2> DartFlights;
    FRMUCDartBallisticParams DartBallistics;
    bool bDartBallisticsLoaded = false;
    bool bDartOnlyTestMode = false;
    bool bCommanderSeatActive = false;
    FString CommanderCameraLabel = TEXT("棚内全局俯视");
    bool bDartSeatOccupied[2] = {false, false};
    TOptional<double> ExternalDartYawDeg[2];
    TOptional<double> ExternalDartPull01[2];
    TOptional<double> ExternalDartRudderDeg[2];
    void LoadDartBallisticParams();
    void StepAutoTacticalDartAI();
    void StepDartFlights();
    double DartTrayFraction[2]{};
    bool bDartTrayOut[2]{};
    void ClearDartFlights();
    FRMUCFieldDeviceVisuals FieldVisuals;
    FRMUCFieldZones FieldZones;
    std::array<FRMUCFieldPointLatch, 2> FieldPointLatches;
    std::array<FRMUCFieldPointEffects, 2> FieldPointEffects;
    std::array<FRMUCFieldContactHold, 2> FieldContactHolds;
    std::array<FRMUCFieldPoints, 2> FieldPhysicalContacts;
    std::array<std::optional<FRMUCFieldRules::FActivation>, 2> OutpostControlSignals;
    std::array<double, 2> BaseArmorTravel{};
#if WITH_DEV_AUTOMATION_TESTS
    struct FRuneLifecycleProbe
    {
        TWeakObjectPtr<ACameraActor> Camera;
        double BegunAt = 0., ActiveAt = -1., ExpiredAt = -1., NextShot = 0.;
        double MinFlow = 1., MaxFlow = 0.;
        bool bBig = false, bStarted = false, bBlackout = false, bConfirmed = false;
        bool bTargetScreenshot = false, bProgressScreenshot = false, bActiveScreenshot = false;
    } RuneLifecycleProbe;
    void StepRuneLifecycleProbe();
    void StepAmmoLedgerProbe();
    void StepFieldBoundaryProbe() const;
    void StepEconomyTraversalProof();
    bool VerifyArmorPresentation(const FString& Directory);
    bool bLogisticsProbeTriggered = false;
    bool bOutpostRebuildProbeTriggered = false;
    bool bTacticalHpFixtureTriggered = false;
    int32 TacticalFixtureStage = 0;
    int32 AmmoLedgerProbeStage = 0;
#endif

    // Full-field HP (RMUC 2027 V1.0.0 Ground Roster: 1 Heavy=400, 3/4 Infantry=200, 7 Auto Sentry=400; 2 Engineer=0 legacy compat only)
    int32 Red1Hp = 400, Red2Hp = 0, Red3Hp = 200, Red4Hp = 200;
    int32 Blue1Hp = 400, Blue2Hp = 0, Blue3Hp = 200, Blue4Hp = 200;

    // Own robot performance & ballistics (RMUC 2027 V1.0.0 Auto Sentry: 260 Heat / 30/s Cooling / <=25 m/s)
    double BarrelHeatLimit = 260.0;
    double BarrelCoolingPerSec = 30.0;
    double HeatPerShot = 10.0;
    double ShotInterval = 0.08;
    double LaunchSpeedCmS = 2450.0; // 24.5 m/s legal 17mm muzzle speed (<= 25 m/s RMUC 2027 limit)
    static constexpr double SpeedLimit17mmCmS = 2500.0;
    static constexpr double SevereOverheat17mmOffset = 100.0;
    double GravityCmS2 = 981.0;
    double GoldTimer = 0.0;
    double ChassisPowerLimitW = 100.0;
    double DisplayedOwnHp = 400.0; // Smooth damage trail for RMUC2026 HUD
    mutable bool bUseRhineLab3DHud = true; // Default: Rhine Lab 3D Transparent HUD (F11 toggles Official UI)
    mutable bool bPrevF11Down = false;
    mutable TUniquePtr<FRhine3DHudController> Rhine3DHud;
    mutable double ReticleTimeSec = 0.0;
    mutable double ReticleAutoAimBlend = 0.0; // 0 = Free-Aim tilted 3D rings, 1 = Auto-Aim locked
    mutable double ReticleRecoil = 0.0;
    mutable int32 PrevShotsForReticle = 0;

    // Local HUD effects
    double BaseHitFlash = 0.0;
    int32 HudAudioHits = 0;
    int32 HudAudioCountdownSecond = 0;
    double NextHudHeatSoundSeconds = 0.0;
    double NextHudHitSoundSeconds = 0.0;

    bool bBigEnergyMode = false;
    enum class EAmmoPurchaseRequest { Manual, Local, Remote };
    struct FRMUCCompetitorState
    {
        int32 Hp = SentryMaxHp;
        int32 ExperienceTenths = 0;
        double BarrelHeat = 0.0;
        double NextShotTime = 0.0;
        int32 ProjectileAllowance17mm = 300;
        int32 RemainingGoldCoin = 800;
        double ChassisPowerW = 0.0;
        double ChassisBufferEnergyJ = 60.0;
        double Referee10HzAccum = 0.0;
        double ChassisPowerCutTimer = 0.0;
        double OverpowerDamageAccum = 0.0;
        double OverheatDamageAccum = 0.0;
        double NextOverpowerBannerSec = 0.0;
        bool bOverheatLocked = false;
        bool bOverheatMatchLocked = false;
        double OverspeedLockTimer = 0.0;
        bool bOverspeedMatchLocked = false;
        double RespawnTimer = 0.0;
        double RespawnBaseRequirement = 10.0;
        double OwnRespawnDuration = 10.0;
        int32 OwnBuybackCount = 0;
        bool bNaturalRespawnWeak = false;
        double WeakTimer = 0.0;
        double InvulnerableTimer = 0.0;
        double BuybackPowerTimer = 0.0;
        FRMUCSupplyRules OwnLogistics;
        std::optional<EAmmoPurchaseRequest> AmmoPurchaseRequest;
        bool bRemoteHealRequested = false;
        bool bClaimedFirstVantageXp = false;
        uint8 LastArmorId = 0;
        ERMUCHpDeductionReason LastDeductionReason = ERMUCHpDeductionReason::ArmorHit;
        bool bHpDeducedThisStep = false;
        double OwnHitHudFlash = 0.0;
        double OwnLedFlash = 0.0;
        double HitConfirmHudFlash = 0.0;
        int32 LastHitDamageShown = 0;
        int32 TotalShotsFired = 0;
        int32 TotalHitsLanded = 0;
        uint8 EvNonOverlapSupply = 0;
        uint8 EvOverlapSupply = 0;
        uint8 EvSupplyZone = 0;
        uint8 EvSmallEnergy = 0;
        uint8 EvBigEnergy = 0;
        uint8 EvCentralHighland = 0;
        uint8 EvTrapezoidalHighland = 0;
        uint8 EvCenterGainZone = 0;
        uint8 BuffRecovery = 0;
        uint8 BuffCooling = 1;
        double BuffCoolingMultiplier = 1.0;
        uint8 BuffDefence = 0;
        uint8 BuffVulnerability = 0;
        double RadarMarkProgress = 0.0;       // Opponent radar mark progress P in [0, 150] on this robot
        uint8 RadarVulnerabilityPercent = 0;  // Effective radar vulnerability (0/15/20/30/40) after jammer & double-vuln
        FRMUCSentryStanceState SimStance;
        uint16 BuffAttack = 0;
        uint8 BuffRemainingEnergy = 0x32;
        bool bRfidBase = false;
        bool bRfidCentralHighland = false;
        bool bRfidFortress = false;
        bool bRfidOutpost = false;
        bool bRfidSupplyNonExchange = false;
        bool bRfidSupplyExchange = false;
        bool bRfidCenterGain = false;
        double EnergyBuffTimer = 0.0;
        bool IsWeak() const { return bNaturalRespawnWeak || WeakTimer > 0.0; }
        bool ShooterLocked() const
        {
            return Hp <= 0 || bOverheatLocked || bOverheatMatchLocked || bOverspeedMatchLocked ||
                OverspeedLockTimer > 0.0 || IsWeak();
        }
    };

    struct FMatchRobotSlot
    {
        TWeakObjectPtr<AVehicleRig> Vehicle;
        FieldTeam Team = FieldTeam::Red;
        int32 RobotNumber = 7; // 7 = Sentry, 3/4 = Infantry
        FRMUCCompetitorState State;
        TArray<UMaterialInstanceDynamic*> LedMats;
        FVehicleArmorLight Armor;
        FRMUCFieldContactHold ContactHold;
        FRMUCHighlandTraversal HighlandTraversal;
        FRMUCFieldPoints PhysicalContacts;
        bool bSupplyVisualTagVisible = false;
        double SupplyVisualTagExpiry = 0.0;
        FRMUCFieldPointEffects PointEffects;
        bool bAiControlled = false;
        FRMUCInfantryAI InfantryAI;
        int32 TeamLevelCap = 5;

        bool IsSentry() const { return RobotNumber == 7; }
        bool IsInfantry() const { return RobotNumber == 3 || RobotNumber == 4; }
        static int32 LevelForExperienceTenths(int32 ExpTenths, int32 MaxLevel = 10)
        {
            static constexpr int32 Thresholds[]{5500, 11000, 16500, 22000, 27500, 33000, 38500, 44000, 50000};
            const int32 Raw = 1 + int32(std::upper_bound(std::begin(Thresholds),
                std::end(Thresholds), ExpTenths) - std::begin(Thresholds));
            return FMath::Clamp(Raw, 1, FMath::Clamp(MaxLevel, 1, 10));
        }
        static int32 ExperienceCapForLevel(int32 MaxLevel)
        {
            static constexpr int32 Thresholds[]{0, 5500, 11000, 16500, 22000, 27500, 33000, 38500, 44000, 50000};
            return Thresholds[FMath::Clamp(MaxLevel, 1, 10) - 1];
        }
        int32 Level() const
        {
            return IsInfantry() ? LevelForExperienceTenths(State.ExperienceTenths, TeamLevelCap) : 1;
        }
        // Default virtual infantry profile: HP chassis and cooling-priority turret.
        int32 MaxHp() const { return bAiControlled ? FRMUCInfantryAI::FullHp : IsSentry() ? SentryMaxHp : FMath::Min(400, 175 + Level() * 25); }
        int32 InitialAmmo() const { return IsSentry() ? FRMUCSupplyRules::InitialAllowance : 0; }
        double HeatLimit() const { return bAiControlled ? FRMUCInfantryAI::HeatLimit : IsSentry() ? 260.0 : Level() == 10 ? 120.0 : 32.0 + 8.0 * Level(); }
        double BaseCoolingPerSec() const { return bAiControlled ? FRMUCInfantryAI::CoolingPerSecond : IsSentry() ? State.SimStance.Modifiers().BarrelCoolingPerSec : 10.0 + 2.0 * Level(); }
        double BasePowerLimitW() const
        {
            static constexpr double Limits[]{45, 50, 55, 60, 65, 70, 75, 80, 90, 100};
            return bAiControlled ? FRMUCInfantryAI::ChassisPowerW : IsSentry() ? State.SimStance.Modifiers().ChassisPowerLimitW : Limits[Level() - 1];
        }
        double PowerLimitW() const { return FRMUCRespawnRules::PowerLimit(BasePowerLimitW(), State.BuybackPowerTimer); }
        int32 ProtocolRobotId() const { return (Team == FieldTeam::Red ? 0 : 100) + RobotNumber; }
        FString DisplayName() const
        {
            const TCHAR* Side = (Team == FieldTeam::Red) ? TEXT("RED") : TEXT("BLUE");
            return IsSentry()
                ? FString::Printf(TEXT("%s #7 SENTRY"), Side)
                : FString::Printf(TEXT("%s #%d INFANTRY"), Side, RobotNumber);
        }
    };

    TArray<FMatchRobotSlot> MatchRobots;
    int32 InfantryAICount = 0;
    int32 NextInfantryAISeat = 0;
    void StepInfantryAI(double DeltaSeconds);
    bool StepInfantryAISeat(FMatchRobotSlot& Slot, double DeltaSeconds, FTransform& ShotMuzzle);
    void StopInfantryAI(FMatchRobotSlot& Slot);
    void TryInfantryAIResupply(FMatchRobotSlot& Slot);
#if WITH_DEV_AUTOMATION_TESTS
    FString InfantryAIEvidencePath;
    uint64 InfantryAIFrame = 0;
    double InfantryAIFrameSeconds = 0.;
    double InfantryAIShotSeconds = 0.;
    double InfantryAIPeakShotMs = 0.;
    double NextInfantryAIEvidenceAt = 0.;
    TArray<double> InfantryAIFrameSamples;
    int32 InfantryAIEvidenceWriteErrors = 0;
    void RecordInfantryAIEvidence(double ElapsedWallSeconds, double ShotSeconds);
#endif
    std::array<FRMUCCompetitorState, 2> Competitors;
    std::array<int32, 2> TeamGold = { FRMUCSupplyRules::InitialGold, FRMUCSupplyRules::InitialGold };
    std::array<int32, 2> TeamPurchasedAmmo17mm{};
    std::array<int32, 2> TeamInfantryFreeAmmoClaimed{};
    bool bPhysicalMatch = false;
    double EnemyPatrolPhase = 0.0;

    FieldTeam FriendlyTeam() const { return bFriendlyRed ? FieldTeam::Red : FieldTeam::Blue; }
    FMatchRobotSlot* FindSlot(const AVehicleRig* Vehicle);
    const FMatchRobotSlot* FindSlot(const AVehicleRig* Vehicle) const;
    FMatchRobotSlot* FindSentrySlot(FieldTeam Team);
    const FMatchRobotSlot* FindSentrySlot(FieldTeam Team) const;
    FMatchRobotSlot* OwnSlot() { return MatchRobots.IsEmpty() ? nullptr : &MatchRobots[0]; }
    const FMatchRobotSlot* OwnSlot() const { return MatchRobots.IsEmpty() ? nullptr : &MatchRobots[0]; }
    void SyncSharedTeamState();
    std::optional<FieldTeam> TeamFor(const AVehicleRig* Vehicle) const;
    AVehicleRig* VehicleFor(FieldTeam Team) const
    {
        if (const FMatchRobotSlot* Sentry = FindSentrySlot(Team)) return Sentry->Vehicle.Get();
        return Team == FriendlyTeam() ? Rig : EnemyRig;
    }
    FRMUCCompetitorState& Competitor(FieldTeam Team)
    {
        if (FMatchRobotSlot* Sentry = FindSentrySlot(Team)) return Sentry->State;
        return Competitors[FRMUCFieldRules::Index(Team)];
    }
    const FRMUCCompetitorState& Competitor(FieldTeam Team) const
    {
        if (const FMatchRobotSlot* Sentry = FindSentrySlot(Team)) return Sentry->State;
        return Competitors[FRMUCFieldRules::Index(Team)];
    }
    FRMUCCompetitorState& Own() { return MatchRobots.IsEmpty() ? Competitor(FriendlyTeam()) : MatchRobots[0].State; }
    const FRMUCCompetitorState& Own() const { return MatchRobots.IsEmpty() ? Competitor(FriendlyTeam()) : MatchRobots[0].State; }
    static const TCHAR* SentryName(FieldTeam Team)
    { return Team == FieldTeam::Red ? TEXT("RED #7 SENTRY") : TEXT("BLUE #7 SENTRY"); }
    static int32 BroadcastTeam(FieldTeam Team) { return Team == FieldTeam::Red ? 1 : -1; }

    // Helpers
    void LoadUiTextures();
    void BindVehicleLedMaterials(AVehicleRig* Vehicle, TArray<UMaterialInstanceDynamic*>& OutMats,
        FVehicleArmorLight& Armor);
    void BindSentryArmorPresentation(AVehicleRig& Vehicle, FVehicleArmorLight& Armor);
    void BindProjectileVehicleSurfaces(AVehicleRig* Vehicle);
    void BindRealArenaMeshes(const TMap<FString, AStaticMeshActor*>& ArenaMapBoxes);
    void SpawnRealEnemySentry(const FString& VehicleRigFilename);
    void RefreshDynamicMaterials();
    void StepMatchClock(double DeltaSeconds);
    void SetGameProgress(ERMUCGameProgress Progress);
    FString StartRuneAttempt(bool bRed, int32 RobotNumber);
    void AdvanceHudAudio(ERMUCGameProgress PreviousProgress);
    bool IsHudFinalCountdown() const;
    int32 HudClockSeconds() const;
    void StepFieldDevices(double DeltaSeconds);
#if WITH_DEV_AUTOMATION_TESTS
    void StepDartRewardProbe();
#endif
    void StepFieldObserver(double DeltaSeconds);
    FHitResult TraceFieldReaderSurface(const AVehicleRig& Vehicle, const FVector& Reader) const;
    FRMUCFieldPoints ObserveFieldPoints(const AVehicleRig& Vehicle, ERMUCHighlandCard* TraversalCard = nullptr,
        FVector* ReaderSurfaceM = nullptr) const;
    void InstallSupplyVisualTags();
    bool IsSupplyVisualTagVisible(const AVehicleRig& Vehicle, FieldTeam Team, const FVector* ReaderSurfaceM = nullptr) const;
    std::array<TWeakObjectPtr<USceneComponent>, 2> SupplyTagMeshes;
    TSharedRef<FJsonObject> FieldDeviceState(const FMatchRobotSlot* ViewSlot) const;
    void StepFieldControls(double DeltaSeconds, const std::array<FRMUCFieldRules::FSiteActivation, 2>& Activation = {});
    int32 ApplyFieldStructureHit(bool bTargetRed, bool bOutpost, bool bAttackerRed, int32 Damage, bool bDart = false);
    static bool ClassifyFieldStructureHit(const FHitResult& Hit, const AStaticMeshActor* BaseCollision,
        const AStaticMeshActor* CentrePlatformCollision, bool& bTargetRed, bool& bOutpost,
        const UPrimitiveComponent* CentreVisibility);
    static int32 ClassifyVehicleArmorHit(const FHitResult& Hit, const AVehicleRig* Vehicle);
    void StepDynamicArenaAndEnemy(double DeltaSeconds);
    void StepRespawnSlot(FMatchRobotSlot& Slot, double DeltaSeconds);
    void ClearWeakAtGainCard(FMatchRobotSlot& Slot);
#if WITH_DEV_AUTOMATION_TESTS
    void StepRespawnParityProbe();
#endif
    void StepRfidAndBuffsSlot(FMatchRobotSlot& Slot, double DeltaSeconds);
    void StepPowerAndHeatSlot(FMatchRobotSlot& Slot, double DeltaSeconds);
    void StepRadarSystem(double DeltaSeconds);
    void StepRadarAutoCommander();
    ERMUCRadarSampleQuality EvaluateRadarLosSample(bool bRadarRed, const AVehicleRig& Target) const;
    void RespawnSlot(FMatchRobotSlot& Slot, bool bBuyback);
    void StepRfidAndBuffs(FieldTeam Team, double DeltaSeconds);
    void StepPowerAndHeat(FieldTeam Team, double DeltaSeconds);
    void RespawnCompetitor(FieldTeam Team, bool bBuyback);
    static void RespawnState(FRMUCCompetitorState& Record, int32 MaxHp, bool bBuyback);
    void FireProjectile(const FTransform& MuzzleTransform);
    void StepProjectiles(double DeltaSeconds);
    EProjectileHit ApplyProjectileDamage(const FProjectile& Pellet, const FHitResult& Hit, double NormalSpeedCmS);
    bool VerifyProjectileQueries();
    bool ApplyRobotDamage(FMatchRobotSlot& Target, FMatchRobotSlot* Attacker, int32 ArmorId, int32 RawDamage,
        ERMUCHpDeductionReason Reason);
    void AwardInfantryExperience(FMatchRobotSlot& Slot, int32 BaseTenths, bool bApplyRuneBonus = true);
    void SplitInfantryExperience(FieldTeam Team, int32 TotalBaseTenths, bool bApplyRuneBonus = true);
    int32 ComputeStructureHitDamage(FieldTeam Attacker, FieldTeam Defender, int32 RawDamage, bool bDart = false) const;
    void RecordSlotHit(FMatchRobotSlot& Attacker, int32 Damage);
    bool ApplySentryDamage(FieldTeam Target, std::optional<FieldTeam> Attacker, int32 ArmorId, int32 RawDamage,
        ERMUCHpDeductionReason Reason);
    void RecordHit(FieldTeam Attacker, int32 Damage);
    void PushBannerEvent(const FString& Text, double DurationSec = 4.0);
    void PushCombatBroadcast(int32 ActorTeam, const FString& ActorVehicle, const FString& Action,
        int32 TargetTeam, const FString& TargetName, double BannerDurationSec = 0.0);
    FLinearColor TeamLedColor(bool bIsRed, bool bAlive, double FlashTimer) const;
    void DrawTacticalMinimap(AHUD* Hud, UCanvas* Canvas, float X, float Y, float W, float H, bool bShowRobotPositions = true) const;
    void DrawRhineLab3DHud(AHUD* Hud, UCanvas* Canvas, double GyroRadS, bool bManualAimLocked = false) const;
    const TCHAR* OutpostControlPhase(FieldTeam Site) const;
};
