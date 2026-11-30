#include "RMUCGameReferee.h"
#include "RMUCArmorPresentation.h"
#include "RMUCHudAudio.h"
#include "RMUCPhysicalAudio.h"
#include "HAL/PlatformMisc.h"
#include "VehicleRig.h"
#include "CanvasItem.h"
#include "CollisionQueryParams.h"
#include "CollisionShape.h"
#include "Components/SceneComponent.h"
#include "Components/PointLightComponent.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Components/SpotLightComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Dom/JsonObject.h"
#include "Engine/Canvas.h"
#include "Engine/Engine.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "GameFramework/HUD.h"
#include "GlobalRenderResources.h"
#include "ImageUtils.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Misc/Paths.h"

namespace
{
FVector RosMetersToUeCm(double RosX, double RosY, double RosZ)
{
    return FVector(RosX * 100.0, -RosY * 100.0, RosZ * 100.0);
}

FVector UeCmToRosMeters(const FVector& UeCm)
{
    return FVector(UeCm.X * 0.01, -UeCm.Y * 0.01, UeCm.Z * 0.01);
}

FString ProgressName(ERMUCGameProgress P)
{
    switch (P)
    {
    case ERMUCGameProgress::NotStart: return TEXT("STANDBY");
    case ERMUCGameProgress::Preparation: return TEXT("PREP");
    case ERMUCGameProgress::SelfChecking: return TEXT("CHECK");
    case ERMUCGameProgress::CountDown: return TEXT("COUNTDOWN");
    case ERMUCGameProgress::Running: return TEXT("IN MATCH");
    case ERMUCGameProgress::GameOver: return TEXT("GAME OVER");
    default: return TEXT("UNKNOWN");
    }
}
} // namespace

ARMUCGameReferee::ARMUCGameReferee()
{
    RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
    PrimaryActorTick.bCanEverTick = false;
}

FLinearColor ARMUCGameReferee::TeamLedColor(bool bIsRed, bool bAlive, double FlashTimer) const
{
    return RMUCArmorPresentation::TeamColor(bIsRed) * RMUCArmorPresentation::LampLevel(bAlive, FlashTimer);
}

void ARMUCGameReferee::BindVehicleLedMaterials(AVehicleRig* Vehicle, TArray<UMaterialInstanceDynamic*>& OutMats,
    FVehicleArmorLight& Armor)
{
    OutMats.Reset();
    Armor = {};
    if (!Vehicle) return;
    BindSentryArmorPresentation(*Vehicle, Armor);
    UMaterialInterface* BaseGlowMat = LoadObject<UMaterialInterface>(
        nullptr, TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"));
    if (!BaseGlowMat) return;

    TArray<UStaticMeshComponent*> MeshComps;
    Vehicle->GetComponents<UStaticMeshComponent>(MeshComps);
    for (UStaticMeshComponent* Comp : MeshComps)
    {
        if (!Comp || !Comp->IsVisible()) continue;
        const int32 NumMats = Comp->GetNumMaterials();
        for (int32 Slot = 0; Slot < NumMats; ++Slot)
        {
            UMaterialInterface* Orig = Comp->GetMaterial(Slot);
            const FString MatName = Orig ? Orig->GetName().ToLower() : FString();
            const FName SlotName = Comp->GetMaterialSlotNames().IsValidIndex(Slot)
                ? Comp->GetMaterialSlotNames()[Slot] : NAME_None;
            const FString SlotStr = SlotName.ToString().ToLower();
            if (Armor.NativeBars.IsValid() && Comp->GetMaterial(Slot) == Armor.NativeBars.Get()) continue;
            if (MatName.Contains(TEXT("led")) || SlotStr.Contains(TEXT("led")) ||
                MatName.Contains(TEXT("light")) || SlotStr.Contains(TEXT("light")) ||
                MatName.Contains(TEXT("lamp")) || SlotStr.Contains(TEXT("lamp")))
            {
                UMaterialInstanceDynamic* Dyn = RMUCArmorPresentation::MakeEmitter(*Vehicle, true);
                if (!Dyn) Dyn = UMaterialInstanceDynamic::Create(BaseGlowMat, this);
                if (Dyn)
                {
                    Comp->SetMaterial(Slot, Dyn);
                    OutMats.Add(Dyn);
                }
            }
        }
    }
    if (OutMats.IsEmpty())
    {
        FString MatDump;
        for (UStaticMeshComponent* Comp : MeshComps)
        {
            if (!Comp) continue;
            for (int32 Slot = 0; Slot < Comp->GetNumMaterials(); ++Slot)
            {
                UMaterialInterface* Orig = Comp->GetMaterial(Slot);
                const FName SlotName = Comp->GetMaterialSlotNames().IsValidIndex(Slot)
                    ? Comp->GetMaterialSlotNames()[Slot] : NAME_None;
                MatDump += FString::Printf(TEXT("[%s:%s=%s] "), *Comp->GetName(), *SlotName.ToString(),
                    Orig ? *Orig->GetName() : TEXT("null"));
            }
        }
        UE_LOG(LogRMSim, Warning, TEXT("RMUC_VEHICLE_LED_NONE actor=%s mats=%s"), *Vehicle->GetName(), *MatDump);
    }
    UE_LOG(LogRMSim, Display, TEXT("RMUC_VEHICLE_LED_BOUND actor=%s slots=%d"), *Vehicle->GetName(), OutMats.Num());
}

void ARMUCGameReferee::BindRealArenaMeshes(const TMap<FString, AStaticMeshActor*>& ArenaMapBoxes)
{
    auto FindActor = [&](const TCHAR* Key) -> AStaticMeshActor*
    {
        if (AStaticMeshActor* const* Found = ArenaMapBoxes.Find(Key)) return *Found;
        return nullptr;
    };

    VisualBaseActor = FindActor(TEXT("visual_base"));
    CollisionBaseActor = FindActor(TEXT("collision_base"));
    FieldVisuals.BindBaseArmor(*this, VisualBaseActor, CollisionBaseActor);
    CollisionCentrePlatform = FindActor(TEXT("collision_centre_platform"));
    FieldVisuals.Bind(*this, FindActor(TEXT("visual_centre_platform")), CollisionCentrePlatform);
    FieldVisuals.BindDartGates(*this, FindActor(TEXT("visual_red_ramp_dart_station")),
        FindActor(TEXT("visual_blue_ramp_dart_station")), FindActor(TEXT("collision_red_ramp_dart_station")),
        FindActor(TEXT("collision_blue_ramp_dart_station")));
    VisualRedFortress = FindActor(TEXT("visual_red_fortress"));
    VisualBlueFortress = FindActor(TEXT("visual_blue_fortress"));
    VisualRedResource = FindActor(TEXT("visual_red_resource_zone"));
    VisualBlueResource = FindActor(TEXT("visual_blue_resource_zone"));
    const AStaticMeshActor* Fortresses[] = {VisualRedFortress, VisualBlueFortress};
    for (int32 Site = 0; Site < 2; ++Site)
    {
        const double Sign = Site == 0 ? 1. : -1.;
        const FLinearColor Color = RMUCArmorPresentation::TeamColor(Site == 0);
        if (VisualBaseActor)
        {
            auto* Base = VisualBaseActor->GetStaticMeshComponent();
            BaseIndicatorLights[Site] = RMUCArmorPresentation::AddPointLight(*this, *Base,
                FVector(Sign * 1130., 0., 84.), Color, 165.f);
            if (auto* Head = FieldVisuals.GetBaseDartHead(Site == 0))
            {
                // CAD RM27_M22 lens face in mesh coordinates, with the emitter just ahead of its curved surface.
                const FVector LensAxis(-Sign * .96815, 0., .25038);
                auto* Guide = NewObject<USpotLightComponent>(this);
                AddInstanceComponent(Guide);
                Guide->SetupAttachment(Head);
                Guide->SetMobility(EComponentMobility::Movable);
                Guide->SetRelativeLocation(FVector(Site == 0 ? 1148.65 : -1148.81, 0., 124.44));
                Guide->SetRelativeRotation(LensAxis.Rotation());
                Guide->SetInnerConeAngle(15.f);
                Guide->SetOuterConeAngle(26.f);
                Guide->SetAttenuationRadius(69.f);
                Guide->SetIntensityUnits(ELightUnits::Candelas);
                Guide->SetUseInverseSquaredFalloff(true);
                Guide->SetCastShadows(false);
                Guide->SetVolumetricScatteringIntensity(0.f);
                RMUCArmorPresentation::SetPointLight(Guide, FLinearColor(.035f, 1.f, .12f), 0.f);
                Guide->RegisterComponent();
                BaseGuideLights[Site] = Guide;
            }
        }
        if (Fortresses[Site])
        {
            auto* Comp = Fortresses[Site]->GetStaticMeshComponent();
            const FVector Position = Comp->GetComponentTransform().InverseTransformPosition(
                Comp->Bounds.Origin + FVector(0., 0., Comp->Bounds.BoxExtent.Z + 8.));
            FortressLights[Site] = RMUCArmorPresentation::AddPointLight(*this, *Comp, Position, Color, 165.f);
        }
    }

    auto WrapDynamicMats = [&](AStaticMeshActor* Actor, TArray<FArenaMatBinding>& OutMats)
    {
        if (!Actor || !Actor->GetStaticMeshComponent()) return;
        UStaticMeshComponent* Comp = Actor->GetStaticMeshComponent();
        const int32 N = Comp->GetNumMaterials();
        for (int32 I = 0; I < N; ++I)
        {
            if (UMaterialInterface* M = Comp->GetMaterial(I))
            {
                if (UMaterialInstanceDynamic* Dyn = Comp->CreateDynamicMaterialInstance(I, M))
                {
                    FArenaMatBinding Binding;
                    Binding.Mat = Dyn;
                    TArray<FMaterialParameterInfo> VecParams;
                    TArray<FGuid> VecGuids;
                    Dyn->GetAllVectorParameterInfo(VecParams, VecGuids);
                    for (const FMaterialParameterInfo& Info : VecParams)
                    {
                        const FString Lower = Info.Name.ToString().ToLower();
                        if (Binding.EmissiveParam.IsNone() && Lower.Contains(TEXT("emissive")))
                        {
                            Binding.EmissiveParam = Info.Name;
                            Dyn->GetVectorParameterValue(Info, Binding.BaseEmissive);
                        }
                        else if (Binding.ColorParam.IsNone() && (Lower.Contains(TEXT("color")) || Lower.Contains(TEXT("tint"))))
                        {
                            Binding.ColorParam = Info.Name;
                            Dyn->GetVectorParameterValue(Info, Binding.BaseColor);
                        }
                    }
                    OutMats.Add(Binding);
                }
            }
        }
    };
    WrapDynamicMats(VisualBaseActor, ArenaBaseMats);
    WrapDynamicMats(VisualRedFortress, ArenaFortressMats[0]);
    WrapDynamicMats(VisualBlueFortress, ArenaFortressMats[1]);

    UE_LOG(LogRMSim, Display, TEXT("RMUC_FIELD_BOUND rune=%d dart_gate_visuals=%d outpost_visuals=%d base=%d centre_collision=%d"),
        FieldVisuals.IsRuneReady(), FieldVisuals.AreDartGatesReady(), FieldVisuals.OutpostsAreReady(),
        CollisionBaseActor != nullptr, CollisionCentrePlatform != nullptr);
}

void ARMUCGameReferee::SpawnRealEnemySentry(const FString& VehicleRigFilename)
{
    if (!GetWorld() || VehicleRigFilename.IsEmpty()) return;
    // Place real enemy aim_sentry on the OPPOSITE half of the RMUC2027 arena from our own vehicle
    const double OwnX = Rig ? (Rig->GetActorLocation().X * 0.01) : -8.0;
    const double EnemyX = (OwnX >= 0.0) ? -8.0 : 8.0;
    const double EnemyY = (OwnX >= 0.0) ? -2.0 : 2.0;
    const FVector SpawnPosCm = RosMetersToUeCm(EnemyX, EnemyY, 0.35);
    const FRotator SpawnRot(0.0, (EnemyX < 0.0) ? 0.0 : 180.0, 0.0);

    EnemyRig = GetWorld()->SpawnActor<AVehicleRig>(SpawnPosCm, SpawnRot);
    if (!EnemyRig) return;
    FString Err;
    const bool bLoaded = (Rig && Rig->IsCanonicalRig())
        ? EnemyRig->LoadCanonical(VehicleRigFilename, Err)
        : EnemyRig->LoadMeshRig(VehicleRigFilename, Err);
    if (!bLoaded)
    {
        UE_LOG(LogRMSim, Warning, TEXT("RMUC_ENEMY_RIG_FAILED %s"), *Err);
        EnemyRig->Destroy();
        EnemyRig = nullptr;
        return;
    }
    // Disable enemy sensor cameras so the enemy sentry incurs zero extra render-target overhead.
    for (const auto& Cam : EnemyRig->GetCameras())
    {
        if (Cam.Value) Cam.Value->bCaptureEveryFrame = false;
    }
    const FBox Bounds = EnemyRig->GetVisualBounds();
    if (Bounds.IsValid) EnemyRig->AddActorWorldOffset(FVector(0.0, 0.0, 2.0 - Bounds.Min.Z));
    // Enable query-only hit collision on the enemy sentry's real visual meshes so 17mm projectiles hit it directly
    TArray<UStaticMeshComponent*> Comps;
    EnemyRig->GetComponents<UStaticMeshComponent>(Comps);
    for (UStaticMeshComponent* C : Comps)
    {
        if (!C || !C->IsVisible()) continue;
        C->SetCollisionProfileName(TEXT("BlockAll"));
        C->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
    }
    FString SnapErr;
    EnemyRig->SnapToTerrain(SnapErr);
    BindVehicleLedMaterials(EnemyRig, EnemyLedMats, EnemyArmor);
    UE_LOG(LogRMSim, Display, TEXT("RMUC_ENEMY_SENTRY_READY pos=(%.2f,%.2f) leds=%d"),
        SpawnPosCm.X * 0.01, -SpawnPosCm.Y * 0.01, EnemyLedMats.Num());
}

void ARMUCGameReferee::LoadUiTextures()
{
    const FString UiDir = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectDir(), TEXT("../../assets/ui/rmuc2026")));
    auto LoadPng = [&](const TCHAR* Name) -> UTexture2D*
    {
        const FString FullPath = FPaths::Combine(UiDir, Name);
        if (!FPaths::FileExists(FullPath))
        {
            UE_LOG(LogRMSim, Warning, TEXT("RMUC_UI_TEX_MISSING %s"), *FullPath);
            return nullptr;
        }
        UTexture2D* Tex = FImageUtils::ImportFileAsTexture2D(FullPath);
        if (Tex)
        {
            Tex->SRGB = true;
            Tex->NeverStream = true;
            Tex->LODGroup = TEXTUREGROUP_UI;
            Tex->Filter = TF_Bilinear;
            Tex->UpdateResource();
        }
        return Tex;
    };
    TexTopChrome = LoadPng(TEXT("top_hud_chrome.png"));
    TexCenterReticle = LoadPng(TEXT("center_reticle.png"));
    TexBottomLeftRed = LoadPng(TEXT("bottom_left_red.png"));
    TexBottomLeftBlue = LoadPng(TEXT("bottom_left_blue.png"));
    TexBottomCenter = LoadPng(TEXT("bottom_center_plate.png"));
    TexMinimap = LoadPng(TEXT("rmuc2027_minimap.png"));
    TexDigitsAtlas = LoadPng(TEXT("digits_atlas.png"));
    UE_LOG(LogRMSim, Display, TEXT("RMUC_UI_TEXTURES_LOADED dir=%s top=%d reticle=%d bl=%d bc=%d mini=%d digits=%d"),
        *UiDir, TexTopChrome != nullptr, TexCenterReticle != nullptr,
        (TexBottomLeftRed != nullptr && TexBottomLeftBlue != nullptr),
        TexBottomCenter != nullptr, TexMinimap != nullptr, TexDigitsAtlas != nullptr);
}

bool ARMUCGameReferee::Initialize(
    AVehicleRig* Vehicle,
    const FString& VehicleRigFilename,
    const FString& MapFilename,
    const FString& SpawnTeam,
    const TMap<FString, AStaticMeshActor*>& ArenaMapBoxes,
    FString& Error, AVehicleRig* Opponent,
    int32 InPrimaryRobotNumber,
    const TArray<FRMUCMatchRobotSpawn>& ExtraRobots, bool bPrimaryAiControlled)
{
    if (!Vehicle || !GetWorld())
    {
        Error = TEXT("invalid RMUC referee initialization");
        return false;
    }
    Rig = Vehicle;
    PrimaryRobotNumber = (InPrimaryRobotNumber == 3 || InPrimaryRobotNumber == 4) ? InPrimaryRobotNumber : 7;
    bFriendlyRed = (Opponent || !ExtraRobots.IsEmpty()) ? SpawnTeam == TEXT("red") :
        (!FParse::Param(FCommandLine::Get(), TEXT("RefereeBlueTeam")) &&
            (FParse::Param(FCommandLine::Get(), TEXT("RefereeRedTeam")) || SpawnTeam != TEXT("blue")));
    FString ZoneFile = FPaths::Combine(FPaths::GetPath(MapFilename), TEXT("field-zones.json"));
    if (!FPaths::FileExists(ZoneFile))
        ZoneFile = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectDir(),
            TEXT("../../assets/maps/rmuc2027/field-zones.json")));
    FString ZoneError;
    if (!FieldZones.Load(ZoneFile, ZoneError))
        UE_LOG(LogRMSim, Warning, TEXT("RMUC_FIELD_ZONES_UNAVAILABLE %s"), *ZoneError);
    InstallSupplyVisualTags();
    LoadUiTextures();
    BindRealArenaMeshes(ArenaMapBoxes);
    bPhysicalMatch = (Opponent != nullptr) || !ExtraRobots.IsEmpty();

    MatchRobots.Reset();
    InfantryAICount = 0;
    const bool bSixSeatMatch = 1 + (Opponent ? 1 : 0) + ExtraRobots.Num() == 6;
#if WITH_DEV_AUTOMATION_TESTS
    FParse::Value(FCommandLine::Get(), TEXT("RmsimInfantryAIEvidence="), InfantryAIEvidencePath);
    if (!InfantryAIEvidencePath.IsEmpty()) InfantryAIFrameSamples.Reserve(240);
#endif
    auto AddRobotSlot = [&](AVehicleRig* V, FieldTeam T, int32 Num, bool bAI = false) -> FMatchRobotSlot&
    {
        FMatchRobotSlot& Slot = MatchRobots.AddDefaulted_GetRef();
        Slot.Vehicle = V;
        Slot.Team = T;
        Slot.RobotNumber = (Num == 3 || Num == 4) ? Num : 7;
        Slot.bAiControlled = bSixSeatMatch && bAI && (Num == 3 || Num == 4);
        if (Slot.bAiControlled)
        {
            Slot.InfantryAI.Reset(InfantryAICount++, Slot.ProtocolRobotId());
            V->EnableExternalDriveLease(true);
        }
        BindVehicleLedMaterials(V, Slot.LedMats, Slot.Armor);
        BindProjectileVehicleSurfaces(V);
        return Slot;
    };

    // Slot 0 is always the primary piloted/viewed vehicle (Rig).
    FMatchRobotSlot& PrimarySlot = AddRobotSlot(Rig, FriendlyTeam(), PrimaryRobotNumber, bPrimaryAiControlled);
    OwnLedMats = PrimarySlot.LedMats;
    OwnArmor = PrimarySlot.Armor;

    if (bPhysicalMatch)
    {
        EnemyRig = Opponent;
        if (EnemyRig)
        {
            FMatchRobotSlot& OppSlot = AddRobotSlot(EnemyRig, FRMUCFieldRules::Other(FriendlyTeam()), 7);
            EnemyLedMats = OppSlot.LedMats;
            EnemyArmor = OppSlot.Armor;
        }
        for (const FRMUCMatchRobotSpawn& Extra : ExtraRobots)
        {
            if (!IsValid(Extra.Vehicle) || Extra.Vehicle == Rig || Extra.Vehicle == EnemyRig) continue;
            const FieldTeam ExtraTeam = Extra.bRed ? FieldTeam::Red : FieldTeam::Blue;
            FMatchRobotSlot& Slot = AddRobotSlot(Extra.Vehicle, ExtraTeam, Extra.RobotNumber, Extra.bAiControlled);
            if (!EnemyRig && ExtraTeam != FriendlyTeam())
            {
                EnemyRig = Extra.Vehicle;
                EnemyLedMats = Slot.LedMats;
                EnemyArmor = Slot.Armor;
            }
        }
    }
    else
    {
        SpawnRealEnemySentry(VehicleRigFilename);
        if (EnemyRig)
        {
            FMatchRobotSlot& OppSlot = AddRobotSlot(EnemyRig, FRMUCFieldRules::Other(FriendlyTeam()), 7);
            EnemyLedMats = OppSlot.LedMats;
            EnemyArmor = OppSlot.Armor;
        }
    }
    int32 RunePort = 0;
    if (FParse::Value(FCommandLine::Get(), TEXT("RuneClientBridgePort="), RunePort))
    {
        RuneClientBridge = MakeUnique<FRMUCRuneClientBridge>();
        if (!RuneClientBridge->Open(RunePort))
        {
            RuneClientBridge.Reset();
            Error = TEXT("Could not start the RMUC rune client gateway. Check the loopback port and shared token.");
            return false;
        }
        UE_LOG(LogRMSim, Display, TEXT("RMUC_RUNE_CLIENT_READY port=%d"), RunePort);
    }
    ResetMatch(FParse::Param(FCommandLine::Get(), TEXT("RefereeCountdown")));
    double PreparationSeconds = 0.;
    if (FParse::Value(FCommandLine::Get(), TEXT("RefereePreparationSeconds="), PreparationSeconds) &&
        FMath::IsFinite(PreparationSeconds) && PreparationSeconds > 0.)
    {
        SetGameProgress(ERMUCGameProgress::Preparation);
        StageRemainSeconds = FMath::Clamp(PreparationSeconds, 10., 180.);
    }
#if WITH_DEV_AUTOMATION_TESTS
    if (FParse::Param(FCommandLine::Get(), TEXT("RefereeHudAudioSelfTest"))) FRMUCHudAudio::RunSelfTest();
#endif
    UE_LOG(LogRMSim, Display, TEXT("RMUC_REFEREE_READY team=%s num=%d robots=%d progress=%s remain=%.0f own_leds=%d enemy_rig=%d"),
        bFriendlyRed ? TEXT("RED") : TEXT("BLUE"), PrimaryRobotNumber, MatchRobots.Num(), *ProgressName(GameProgress),
        StageRemainSeconds, OwnLedMats.Num(), EnemyRig != nullptr);
    return true;
}

void ARMUCGameReferee::ResetMatch(bool bWithCountdown)
{
    for (FProjectile& P : Projectiles)
    {
        if (auto* Light = P.Light.Get()) Light->DestroyComponent();
        if (P.Visual) P.Visual->DestroyComponent();
    }
    Projectiles.Reset();

    SetGameProgress(bWithCountdown ? ERMUCGameProgress::CountDown : ERMUCGameProgress::Running);
    StageRemainSeconds = bWithCountdown ? 5.0 : 420.0;
    MatchElapsedSeconds = 0.0;
    WinnerText.Reset();
    RedControlSeconds = BlueControlSeconds = 0.;
    RedAttackDamage = BlueAttackDamage = 0;

    Red1Hp = Blue1Hp = 400;
    Red2Hp = Blue2Hp = 0;
    Red3Hp = Red4Hp = Blue3Hp = Blue4Hp = 200;
    Competitors = {};
    TeamGold = { FRMUCSupplyRules::InitialGold, FRMUCSupplyRules::InitialGold };
    TeamPurchasedAmmo17mm = {};
    TeamInfantryFreeAmmoClaimed = {};
    TechCoreRules.Reset();
    RadarRules.Reset();
    CommanderDecryptPuzzle.Reset();
    AerialRules.Reset();
    if (!bDartOnlyTestMode && GetWorld())
    {
        AerialVisuals.Spawn(*GetWorld());
        AerialVisuals.Sync(AerialRules, 0.0);
    }
    RadarScanAccum = 0.0;
    RadarAiAccum = 0.0;
    RadarAiDecryptAccum[0] = RadarAiDecryptAccum[1] = 0.0;
    Heavy42mmMasks = {};
    HeavySupplyRules = {};
    TeamPurchasedAmmo42mm = {};
    TeamAllowance42mm = {};
    Team42mmShotsFired = {};
    NextInfantryAISeat = 0;
#if WITH_DEV_AUTOMATION_TESTS
    NextInfantryAIEvidenceAt = 0.;
#endif
    for (FMatchRobotSlot& Slot : MatchRobots)
    {
        if (Slot.bAiControlled)
        {
            StopInfantryAI(Slot);
            Slot.InfantryAI.Reset(Slot.InfantryAI.CrewIndex, Slot.ProtocolRobotId());
        }
        Slot.TeamLevelCap = 5;
        Slot.State = {};
        Slot.State.Hp = Slot.MaxHp();
        Slot.State.ProjectileAllowance17mm = Slot.InitialAmmo();
        Slot.State.RemainingGoldCoin = TeamGold[FRMUCFieldRules::Index(Slot.Team)];
        Slot.ContactHold = {};
        Slot.HighlandTraversal.ResetForNewMatch();
        Slot.PhysicalContacts = {};
        Slot.bSupplyVisualTagVisible = false;
        Slot.SupplyVisualTagExpiry = 0.0;
        Slot.PointEffects = {};
    }
    SyncSharedTeamState();
    FieldRules.Reset(FMath::RandBool());
    RuneRules.Reset(static_cast<uint32>(FMath::Rand()));
#if WITH_DEV_AUTOMATION_TESTS
    if (!bWithCountdown && FParse::Param(FCommandLine::Get(), TEXT("VisualRuneStationaryProbe")) &&
        FParse::Param(FCommandLine::Get(), TEXT("VisualRuneLargeProbe")))
    {
        MatchElapsedSeconds = 180.;
        StageRemainSeconds = 240.;
        RuneRules.AdvanceTo(MatchElapsedSeconds);
    }
#endif
    if (RuneClientBridge) RuneClientBridge->BeginRound();
    ClearDartFlights();
    DartTrayFraction[0] = DartTrayFraction[1] = 0.;
    bDartTrayOut[0] = bDartTrayOut[1] = false;
    RedDart.Reset();
    BlueDart.Reset();
    FieldPointLatches = {};
    FieldPointEffects = {};
    FieldContactHolds = {};
    FieldPhysicalContacts = {};
    OutpostControlSignals = {};
#if WITH_DEV_AUTOMATION_TESTS
    bTacticalHpFixtureTriggered = false;
    TacticalFixtureStage = 0;
    AmmoLedgerProbeStage = 0;
#endif
    BaseArmorTravel = {};
    GoldTimer = 0.0;
    DisplayedOwnHp = GetOwnMaxHp();
    HudAudioHits = 0;
    HudAudioCountdownSecond = 0;
    NextHudHeatSoundSeconds = NextHudHitSoundSeconds = 0.0;
    BaseHitFlash = 0.0;
    PrevShotsForReticle = 0;
    ReticleRecoil = 0.0;
    StepFieldDevices(0.);

    RefreshDynamicMaterials();
    PushBannerEvent(bWithCountdown ? TEXT("RMUC 2027 COUNTDOWN") : TEXT("RMUC 2027 MATCH START — 07:00"), 3.0);
}

void ARMUCGameReferee::StartMatchNow()
{
    if (DartTrayFraction[0] > 0. || DartTrayFraction[1] > 0. || bDartTrayOut[0] || bDartTrayOut[1])
    {
        PushBannerEvent(TEXT("先推回飞镖滑台"), 2.);
        return;
    }
    if (GameProgress == ERMUCGameProgress::GameOver)
    {
        ResetMatch();
        FRMUCHudAudio::Play(GetWorld(), ERMUCHudAudioCue::Start);
        return;
    }
    if (GameProgress == ERMUCGameProgress::Preparation || GameProgress == ERMUCGameProgress::SelfChecking)
    {
        // First F6 press during preparation/self-check enters a 10-second pre-start countdown.
        SetGameProgress(ERMUCGameProgress::CountDown);
        StageRemainSeconds = 10.0;
        HudAudioCountdownSecond = 0;
        PushBannerEvent(TEXT("COUNTDOWN 10s — 再按 P 直接开赛"), 3.0);
        return;
    }
    if (GameProgress != ERMUCGameProgress::Running)
    {
        // Second F6 press (from CountDown or NotStarted) immediately starts the 07:00 match.
        SetGameProgress(ERMUCGameProgress::Running);
        StageRemainSeconds = 420.0;
        PushBannerEvent(TEXT("MATCH RUNNING (07:00)"), 3.0);
        FRMUCHudAudio::Play(GetWorld(), ERMUCHudAudioCue::Start);
    }
}

void ARMUCGameReferee::ToggleFriendlyTeam()
{
    if (bPhysicalMatch) return; // The selected operator and ROS seats retain their team identities.
    bFriendlyRed = !bFriendlyRed;
    if (MatchRobots.Num() >= 1) MatchRobots[0].Team = FriendlyTeam();
    if (MatchRobots.Num() >= 2) MatchRobots[1].Team = FRMUCFieldRules::Other(FriendlyTeam());
    DisplayedOwnHp = GetOwnHp();
    RefreshDynamicMaterials();
    PushBannerEvent(bFriendlyRed ? TEXT("TEAM SWITCHED: RED SENTRY #7") : TEXT("TEAM SWITCHED: BLUE SENTRY #107"), 2.5);
}

void ARMUCGameReferee::InjectSelfArmorHit(int32 ArmorId, int32 Damage)
{
    if (FMatchRobotSlot* Self = OwnSlot())
    {
        ApplyRobotDamage(*Self, nullptr, FMath::Clamp(ArmorId, 0, 3), Damage, ERMUCHpDeductionReason::ArmorHit);
    }
    else
    {
        ApplySentryDamage(FriendlyTeam(), std::nullopt, FMath::Clamp(ArmorId, 0, 3), Damage, ERMUCHpDeductionReason::ArmorHit);
    }
}

void ARMUCGameReferee::PushCombatBroadcast(
    int32 ActorTeam, const FString& ActorVehicle, const FString& Action,
    int32 TargetTeam, const FString& TargetName, double BannerDurationSec)
{
    auto Localize = [](FString S) -> FString
    {
        S.ReplaceInline(TEXT("RED #7 SENTRY"), TEXT("红方7号哨兵"));
        S.ReplaceInline(TEXT("BLUE #7 SENTRY"), TEXT("蓝方7号哨兵"));
        S.ReplaceInline(TEXT("RED #3 INFANTRY"), TEXT("红方3号步兵"));
        S.ReplaceInline(TEXT("RED #4 INFANTRY"), TEXT("红方4号步兵"));
        S.ReplaceInline(TEXT("BLUE #3 INFANTRY"), TEXT("蓝方3号步兵"));
        S.ReplaceInline(TEXT("BLUE #4 INFANTRY"), TEXT("蓝方4号步兵"));
        S.ReplaceInline(TEXT("REFEREE"), TEXT("裁判"));
        S.ReplaceInline(TEXT("CAPTURED & REBUILT"), TEXT("占领并重建"));
        S.ReplaceInline(TEXT("ELIMINATED"), TEXT("击毁"));
        S.ReplaceInline(TEXT("DESTROYED"), TEXT("摧毁"));
        S.ReplaceInline(TEXT("REBUILT"), TEXT("重建"));
        S.ReplaceInline(TEXT("CAPTURED"), TEXT("占领"));
        S.ReplaceInline(TEXT("CONTESTING"), TEXT("争夺中"));
        S.ReplaceInline(TEXT("OVERPOWER"), TEXT("超功率"));
        S.ReplaceInline(TEXT("CHASSIS CUT 5.0s"), TEXT("底盘断电5s"));
        S.ReplaceInline(TEXT("SEVERE OVERHEAT"), TEXT("严重过热"));
        S.ReplaceInline(TEXT("OVERHEAT LOCK"), TEXT("过热锁定"));
        S.ReplaceInline(TEXT("VIDEO CUT -> COOL TO 0"), TEXT("断图传·冷却归零恢复"));
        S.ReplaceInline(TEXT("MATCH LOCKED"), TEXT("本局锁定"));
        S.ReplaceInline(TEXT("BARREL COOLED TO 0"), TEXT("热量归零"));
        S.ReplaceInline(TEXT("SHOOTER & VIDEO RESTORED"), TEXT("发射与图传恢复"));
        S.ReplaceInline(TEXT("RESPAWNED"), TEXT("已复活"));
        S.ReplaceInline(TEXT("100% HP RESPAWN"), TEXT("满血复活"));
        S.ReplaceInline(TEXT("10% HP (WEAK/INVULN 10s)"), TEXT("10%血量(虚弱/无敌)"));
        S.ReplaceInline(TEXT("BUYBACK"), TEXT("金币买活"));
        S.ReplaceInline(TEXT("RED OUTPOST"), TEXT("红方前哨"));
        S.ReplaceInline(TEXT("BLUE OUTPOST"), TEXT("蓝方前哨"));
        S.ReplaceInline(TEXT("RED BASE"), TEXT("红方基地"));
        S.ReplaceInline(TEXT("BLUE BASE"), TEXT("蓝方基地"));
        S.ReplaceInline(TEXT("SUPPLY ZONE"), TEXT("补给区"));
        S.ReplaceInline(TEXT("DART GATE OPENING"), TEXT("飞镖闸门开启中"));
        S.ReplaceInline(TEXT("RMUC 2027 MATCH START!"), TEXT("RMUC 2027 比赛开始！"));
        S.ReplaceInline(TEXT("AMMO"), TEXT("弹丸"));
        return S;
    };

    const FString LocActor  = Localize(ActorVehicle);
    const FString LocAction = Localize(Action);
    const FString LocTarget = Localize(TargetName);

    const int32 RemSec = FMath::Max(0, FMath::FloorToInt(StageRemainSeconds));
    FRhine3DBroadcastItem Item;
    Item.ActorTeam = ActorTeam;
    Item.ActorVehicle = LocActor;
    Item.ActionText = LocAction;
    Item.TargetTeam = TargetTeam;
    Item.TargetName = LocTarget;
    Item.TimeStr = FString::Printf(TEXT("%02d:%02d"), RemSec / 60, RemSec % 60);
    StructuredBroadcasts.Insert(Item, 0);
    if (StructuredBroadcasts.Num() > 6) StructuredBroadcasts.SetNum(6);

    const FString Flat = LocTarget.IsEmpty()
        ? FString::Printf(TEXT("[%s] %s"), *LocActor, *LocAction)
        : FString::Printf(TEXT("[%s] %s %s"), *LocActor, *LocAction, *LocTarget);
    RecentEvents.Insert(Flat, 0);
    if (RecentEvents.Num() > 4) RecentEvents.SetNum(4);
    if (BannerDurationSec > 0.0)
    {
        BannerEventText = Flat;
        BannerEventTimer = BannerDurationSec;
    }
    UE_LOG(LogRMSim, Display, TEXT("RMUC_REFEREE_EVENT %s"), *Flat);
}

void ARMUCGameReferee::PushBannerEvent(const FString& Text, double DurationSec)
{
    PushCombatBroadcast(0, TEXT("REFEREE"), Text, 0, TEXT(""), DurationSec);
}

void ARMUCGameReferee::RefreshDynamicMaterials()
{
    const auto SetArmor = [](const FVehicleArmorLight& Armor, bool bRed, bool bAlive, double Flash)
    {
        RMUCArmorPresentation::SetLamp(Armor.NativeBars.Get(), bRed, bAlive, Flash);
    };
    if (!MatchRobots.IsEmpty())
    {
        for (const FMatchRobotSlot& Slot : MatchRobots)
        {
            const bool bRed = (Slot.Team == FieldTeam::Red);
            const bool bAlive = Slot.State.Hp > 0;
            const double Flash = Slot.State.OwnLedFlash;
            SetArmor(Slot.Armor, bRed, bAlive, Flash);
            const FLinearColor Col = TeamLedColor(bRed, bAlive, Flash);
            for (UMaterialInstanceDynamic* M : Slot.LedMats)
            {
                RMUCArmorPresentation::SetLamp(M, bRed, bAlive, Flash);
                if (M) M->SetVectorParameterValue(TEXT("Color"), Col);
            }
        }
    }
    else
    {
        SetArmor(OwnArmor, bFriendlyRed, IsOwnAlive(), Own().OwnLedFlash);
        const FLinearColor OwnCol = TeamLedColor(bFriendlyRed, IsOwnAlive(), Own().OwnLedFlash);
        for (UMaterialInstanceDynamic* M : OwnLedMats)
        {
            RMUCArmorPresentation::SetLamp(M, bFriendlyRed, IsOwnAlive(), Own().OwnLedFlash);
            if (M) M->SetVectorParameterValue(TEXT("Color"), OwnCol);
        }
        const bool bEnemyAlive = (bFriendlyRed ? Competitor(FieldTeam::Blue).Hp : Competitor(FieldTeam::Red).Hp) > 0;
        const double EnemyFlash = Competitor(FRMUCFieldRules::Other(FriendlyTeam())).OwnLedFlash;
        SetArmor(EnemyArmor, !bFriendlyRed, bEnemyAlive, EnemyFlash);
        const FLinearColor EnemyCol = TeamLedColor(!bFriendlyRed, bEnemyAlive, EnemyFlash);
        for (UMaterialInstanceDynamic* M : EnemyLedMats)
        {
            RMUCArmorPresentation::SetLamp(M, !bFriendlyRed, bEnemyAlive, EnemyFlash);
            if (M) M->SetVectorParameterValue(TEXT("Color"), EnemyCol);
        }
    }

    const float Pulse = 0.5f + 0.5f * FMath::Sin(float(MatchElapsedSeconds * 4.5));
    auto ApplyArenaOverlay = [](const TArray<FArenaMatBinding>& Bindings, const FLinearColor& Boost, float Blend)
    {
        for (const FArenaMatBinding& B : Bindings)
        {
            if (!B.Mat) continue;
            if (!B.EmissiveParam.IsNone())
            {
                B.Mat->SetVectorParameterValue(B.EmissiveParam, B.BaseEmissive + Boost * Blend);
            }
            else if (!B.ColorParam.IsNone())
            {
                B.Mat->SetVectorParameterValue(B.ColorParam, FMath::Lerp(B.BaseColor, Boost, FMath::Clamp(Blend, 0.0f, 1.0f)));
            }
        }
    };

    // Base panel indication follows the referee hardware state.
    if (BaseHitFlash > 0.0)
    {
        ApplyArenaOverlay(ArenaBaseMats, FLinearColor(6.0f, 2.0f, 0.4f, 1.0f), 0.70f);
    }
    else if (FieldRules.Get(FieldTeam::Red).bBaseArmorOpen || FieldRules.Get(FieldTeam::Blue).bBaseArmorOpen)
    {
        ApplyArenaOverlay(ArenaBaseMats, FLinearColor(3.5f, 0.35f, 0.15f, 1.0f), 0.25f + 0.35f * Pulse);
    }
    else
    {
        ApplyArenaOverlay(ArenaBaseMats, FLinearColor::Black, 0.0f);
    }

    const auto& RedPoints = FieldPointEffects[FRMUCFieldRules::Index(FieldTeam::Red)];
    const auto& BluePoints = FieldPointEffects[FRMUCFieldRules::Index(FieldTeam::Blue)];
    for (const FieldTeam Site : FRMUCFieldRules::Teams)
    {
        const int32 Index = FRMUCFieldRules::Index(Site);
        const auto& Base = FieldRules.Get(Site);
        const FLinearColor Color = RMUCArmorPresentation::TeamColor(Site == FieldTeam::Red);
        const float BaseLevel = Base.BaseHp > 0
            ? (BaseHitFlash > 0. ? 20.f : Base.bBaseArmorOpen ? 5.f + 8.f * Pulse : 0.f) : 0.f;
        RMUCArmorPresentation::SetPointLight(BaseIndicatorLights[Index].Get(), Color, BaseLevel);
        RMUCArmorPresentation::SetPointLight(BaseGuideLights[Index].Get(), FLinearColor(.035f, 1.f, .12f),
            Base.BaseHp > 0 ? 4.5f : 0.f);
        FieldVisuals.SetBaseGuideBeaconLit(Site == FieldTeam::Red, Base.BaseHp > 0);
        const bool bDefending = Site == FieldTeam::Red ? RedPoints.bFortress : BluePoints.bFortress;
        const bool bInvading = Site == FieldTeam::Red ? BluePoints.bEnemyFortress : RedPoints.bEnemyFortress;
        ApplyArenaOverlay(ArenaFortressMats[Index], Index == 0 ? FLinearColor(3.2f, 0.4f, 0.3f, 1.0f)
            : FLinearColor(0.2f, 1.5f, 4.0f, 1.0f), bDefending || bInvading ? 0.35f + 0.25f * Pulse : 0.0f);
        RMUCArmorPresentation::SetPointLight(FortressLights[Index].Get(), Color,
            bDefending || bInvading ? 10.f + 8.f * Pulse : 0.f);
    }
}

void ARMUCGameReferee::SetGameProgress(ERMUCGameProgress Progress)
{
    GameProgress = Progress;
    const bool bChassis = Progress == ERMUCGameProgress::Running;
    // RMUC 2027 section 6.5 ignores operator commands during the five-second countdown.
    const bool bGimbal = Progress != ERMUCGameProgress::NotStart && Progress != ERMUCGameProgress::CountDown;
#if WITH_DEV_AUTOMATION_TESTS
    static const bool bProbe = FParse::Param(FCommandLine::Get(), TEXT("RefereePrestartControlProbe"));
#endif
    for (const FMatchRobotSlot& Slot : MatchRobots)
    {
        AVehicleRig* Vehicle = Slot.Vehicle.Get();
        if (!Vehicle) continue;
        const bool bAlive = Slot.State.Hp > 0;
        Vehicle->SetMatchControlEnabled(bChassis && bAlive, bGimbal && bAlive);
#if WITH_DEV_AUTOMATION_TESTS
        if (bProbe)
        {
            const FVector P = Vehicle->GetActorLocation();
            bool bBlocked = !IsChassisPoweredFor(Vehicle);
            if (!bChassis)
            {
                const bool bManualRejected = !Vehicle->SetContactPlanarDrive(FVector2D(0.6, 0.1), 0.5, false, false);
                const bool bExternalRejected = !Vehicle->SetExternalVelocityTarget(FVector2D(0.6, 0.1), 0.5, false);
                bBlocked &= bManualRejected && bExternalRejected && Vehicle->GetRequestedDriveWorldVelocityCmS().IsZero();
            }
            double InitialYaw, InitialPitch, FinalYaw, FinalPitch;
            Vehicle->GetGimbalTargets(InitialYaw, InitialPitch);
            FString Error;
            const bool bAimAccepted = Vehicle->SetGimbal(InitialYaw + 0.025, InitialPitch, Error);
            if (bAimAccepted) Vehicle->SetGimbal(InitialYaw, InitialPitch, Error);
            else Vehicle->NudgeGimbal(0.05, 0.02, 1., 1., FPlatformTime::Seconds() + 0.1);
            Vehicle->GetGimbalTargets(FinalYaw, FinalPitch);
            const bool bGimbalPass = bAimAccepted == bGimbal && Vehicle->IsMatchGimbalEnabled() == bGimbal &&
                FMath::IsNearlyEqual(FMath::FindDeltaAngleRadians(InitialYaw, FinalYaw), 0., 1.e-6) &&
                FMath::IsNearlyEqual(InitialPitch, FinalPitch, 1.e-6);
            UE_LOG(LogRMSim, Display, TEXT("RMUC_PRESTART_CONTROL phase=%s id=%d x_cm=%.3f y_cm=%.3f chassis_blocked=%d gimbal_enabled=%d pass=%d"),
                *ProgressName(Progress), Slot.ProtocolRobotId(), P.X, P.Y, bBlocked, bAimAccepted,
                bBlocked == !bChassis && bGimbalPass);
        }
#endif
    }
}

void ARMUCGameReferee::StepMatchClock(double DeltaSeconds)
{
    if (GameProgress == ERMUCGameProgress::GameOver || GameProgress == ERMUCGameProgress::NotStart) return;
    StageRemainSeconds = FMath::Max(0.0, StageRemainSeconds - DeltaSeconds);
    if (GameProgress == ERMUCGameProgress::Running)
    {
        const double RunningTime = FMath::Min(DeltaSeconds, 420. - MatchElapsedSeconds);
        MatchElapsedSeconds += RunningTime;
        const auto& Red = FieldRules.Get(FieldTeam::Red);
        const auto& Blue = FieldRules.Get(FieldTeam::Blue);
        if (Red.OutpostControl.Controller == Blue.OutpostControl.Controller)
            (Red.OutpostControl.Controller == FieldTeam::Red ? RedControlSeconds : BlueControlSeconds) += RunningTime;
        if (Red.BaseControl.Controller == Blue.BaseControl.Controller)
            (Red.BaseControl.Controller == FieldTeam::Red ? RedControlSeconds : BlueControlSeconds) += 3. * RunningTime;
        GoldTimer += DeltaSeconds;
        if (GoldTimer >= 60.0)
        {
            GoldTimer -= 60.0;
            const int32 Income = FMath::RoundToInt(MatchElapsedSeconds / 60.) >= 6 ? 300 : 100;
            for (int32 T = 0; T < 2; ++T)
                TeamGold[T] = FMath::Min(9999, TeamGold[T] + Income);
            SyncSharedTeamState();
        }
        // RMUC 2027 §5.4.3 Table 5-12: Tech Core continuous 10s coin payout & team level-cap sync
        const std::array<int, 2> TechPaid = TechCoreRules.Step(RunningTime, MatchElapsedSeconds, TeamGold);
        if (TechPaid[0] > 0 || TechPaid[1] > 0)
        {
            SyncSharedTeamState();
        }
        for (FMatchRobotSlot& Slot : MatchRobots)
        {
            Slot.TeamLevelCap = TechCoreRules.TeamLevelCap(FRMUCFieldRules::Index(Slot.Team));
        }
        if (StageRemainSeconds <= 0.0)
        {
            SetGameProgress(ERMUCGameProgress::GameOver);
            // RMUC 2027 V1.0.0: Exclude legacy #2 Engineer from end-of-match team HP total
            const int32 RedTotalHp = Red.BaseHp + Red.OutpostHp + Red1Hp + Red3Hp + Red4Hp + Competitor(FieldTeam::Red).Hp;
            const int32 BlueTotalHp = Blue.BaseHp + Blue.OutpostHp + Blue1Hp + Blue3Hp + Blue4Hp + Competitor(FieldTeam::Blue).Hp;
            if (!FMath::IsNearlyEqual(RedControlSeconds, BlueControlSeconds, 1.e-6))
                WinnerText = RedControlSeconds > BlueControlSeconds ? TEXT("RED VICTORY (CONTROL)") : TEXT("BLUE VICTORY (CONTROL)");
            else if (RedAttackDamage != BlueAttackDamage)
                WinnerText = RedAttackDamage > BlueAttackDamage ? TEXT("RED VICTORY (DAMAGE)") : TEXT("BLUE VICTORY (DAMAGE)");
            else if (RedTotalHp != BlueTotalHp)
                WinnerText = RedTotalHp > BlueTotalHp ? TEXT("RED VICTORY (TEAM HP)") : TEXT("BLUE VICTORY (TEAM HP)");
            else WinnerText = TEXT("MATCH DRAW");
            PushBannerEvent(TEXT("TIME EXPIRED — ") + WinnerText, 10.0);
        }
    }
    else if (StageRemainSeconds <= 0.0)
    {
        if (GameProgress == ERMUCGameProgress::Preparation) { SetGameProgress(ERMUCGameProgress::SelfChecking); StageRemainSeconds = 15.0; }
        else if (GameProgress == ERMUCGameProgress::SelfChecking) { SetGameProgress(ERMUCGameProgress::CountDown); StageRemainSeconds = 5.0; }
        else if (GameProgress == ERMUCGameProgress::CountDown)
        {
            SetGameProgress(ERMUCGameProgress::Running);
            StageRemainSeconds = 420.0;
            PushBannerEvent(TEXT("RMUC 2027 MATCH START!"), 3.0);
        }
    }
}

bool ARMUCGameReferee::IsHudFinalCountdown() const
{
    return GameProgress == ERMUCGameProgress::Running && StageRemainSeconds <= 5.0;
}

int32 ARMUCGameReferee::HudClockSeconds() const
{
    return GameProgress == ERMUCGameProgress::CountDown || IsHudFinalCountdown()
        ? FMath::CeilToInt(StageRemainSeconds)
        : FMath::FloorToInt(StageRemainSeconds);
}

void ARMUCGameReferee::AdvanceHudAudio(ERMUCGameProgress PreviousProgress)
{
    static const bool bTrace = FParse::Param(FCommandLine::Get(), TEXT("RefereeHudAudioTrace"));
    const bool bRunning = GameProgress == ERMUCGameProgress::Running;
    const bool bPrestart = GameProgress == ERMUCGameProgress::CountDown;
    const int32 Second = bPrestart || IsHudFinalCountdown() ? HudClockSeconds() : 0;
    if (Second != HudAudioCountdownSecond)
    {
        HudAudioCountdownSecond = Second;
        if (Second > 0 && Second <= 5)
        {
            FRMUCHudAudio::Play(GetWorld(), ERMUCHudAudioCue::Countdown);
            if (bTrace)
                UE_LOG(LogRMSim, Display, TEXT("RMUC_HUD_AUDIO_TIMER second=%d phase=%s"),
                    Second, bPrestart ? TEXT("prestart") : TEXT("round_end"));
        }
    }
    if (bRunning && PreviousProgress == ERMUCGameProgress::CountDown)
        FRMUCHudAudio::Play(GetWorld(), ERMUCHudAudioCue::Start);
    if (GameProgress == ERMUCGameProgress::GameOver && PreviousProgress == ERMUCGameProgress::Running)
        FRMUCHudAudio::Play(GetWorld(), ERMUCHudAudioCue::Finish);

    const bool bConfirmedHit = Own().TotalHitsLanded > HudAudioHits;
    HudAudioHits = Own().TotalHitsLanded;
#if WITH_DEV_AUTOMATION_TESTS
    static const bool bThermalProofAudio = FParse::Param(FCommandLine::Get(), TEXT("RefereeHudAudioThermalProof"));
#else
    constexpr bool bThermalProofAudio = false;
#endif
    // Prevent autonomous sentry / AI hit-confirm and overheat cues from leaking into Commander or non-piloted seats.
    const bool bAllowLocalVehicleHudAudio = IsLocalHumanVehicleSeat() || bThermalProofAudio;
    if (bAllowLocalVehicleHudAudio && bRunning && bConfirmedHit && MatchElapsedSeconds >= NextHudHitSoundSeconds)
    {
        FRMUCHudAudio::Play(GetWorld(), ERMUCHudAudioCue::Hit);
        NextHudHitSoundSeconds = MatchElapsedSeconds + .075;
    }

    const double HeatRatio = Own().BarrelHeat / FMath::Max(1.0, GetOwnHeatLimit());
    if (!bAllowLocalVehicleHudAudio || !bRunning || !IsOwnAlive() || HeatRatio <= .80)
    {
        NextHudHeatSoundSeconds = 0.0;
    }
    else if (HeatRatio > .85 && MatchElapsedSeconds >= NextHudHeatSoundSeconds)
    {
        FRMUCHudAudio::Play(GetWorld(), ERMUCHudAudioCue::Overheat);
        if (bTrace)
            UE_LOG(LogRMSim, Display, TEXT("RMUC_HUD_AUDIO_HEAT ratio=%.4f match_s=%.3f"), HeatRatio, MatchElapsedSeconds);
        NextHudHeatSoundSeconds = MatchElapsedSeconds + 1.65;
    }
}

void ARMUCGameReferee::StepDynamicArenaAndEnemy(double DeltaSeconds)
{
    if (!bPhysicalMatch && EnemyRig && GameProgress == ERMUCGameProgress::Running &&
        Competitor(FRMUCFieldRules::Other(FriendlyTeam())).Hp > 0)
    {
        EnemyPatrolPhase += DeltaSeconds;
        FString Error;
        EnemyRig->SetGimbal(0.75 * FMath::Sin(EnemyPatrolPhase * 1.1),
            -0.05 * FMath::Sin(EnemyPatrolPhase * 0.7), Error);
    }

    const double Hp = GetOwnHp();
    DisplayedOwnHp = DisplayedOwnHp > Hp ? FMath::Max(Hp, DisplayedOwnHp - 160.0 * DeltaSeconds) : Hp;
    for (auto& Record : Competitors)
    {
        Record.OwnHitHudFlash = FMath::Max(0.0, Record.OwnHitHudFlash - DeltaSeconds);
        Record.OwnLedFlash = FMath::Max(0.0, Record.OwnLedFlash - DeltaSeconds);
        Record.HitConfirmHudFlash = FMath::Max(0.0, Record.HitConfirmHudFlash - DeltaSeconds);
    }
    for (FMatchRobotSlot& Slot : MatchRobots)
    {
        Slot.State.OwnHitHudFlash = FMath::Max(0.0, Slot.State.OwnHitHudFlash - DeltaSeconds);
        Slot.State.OwnLedFlash = FMath::Max(0.0, Slot.State.OwnLedFlash - DeltaSeconds);
        Slot.State.HitConfirmHudFlash = FMath::Max(0.0, Slot.State.HitConfirmHudFlash - DeltaSeconds);
    }
    BaseHitFlash = FMath::Max(0.0, BaseHitFlash - DeltaSeconds);
    BannerEventTimer = FMath::Max(0.0, BannerEventTimer - DeltaSeconds);
    RefreshDynamicMaterials();
}

ARMUCGameReferee::FMatchRobotSlot* ARMUCGameReferee::FindSlot(const AVehicleRig* Vehicle)
{
    if (!Vehicle) return nullptr;
    for (FMatchRobotSlot& Slot : MatchRobots)
    {
        if (Slot.Vehicle.Get() == Vehicle) return &Slot;
    }
    return nullptr;
}

const ARMUCGameReferee::FMatchRobotSlot* ARMUCGameReferee::FindSlot(const AVehicleRig* Vehicle) const
{
    if (!Vehicle) return nullptr;
    for (const FMatchRobotSlot& Slot : MatchRobots)
    {
        if (Slot.Vehicle.Get() == Vehicle) return &Slot;
    }
    return nullptr;
}

ARMUCGameReferee::FMatchRobotSlot* ARMUCGameReferee::FindSentrySlot(FieldTeam Team)
{
    FMatchRobotSlot* Fallback = nullptr;
    for (FMatchRobotSlot& Slot : MatchRobots)
    {
        if (Slot.Team != Team) continue;
        if (Slot.IsSentry()) return &Slot;
        if (!Fallback) Fallback = &Slot;
    }
    return Fallback;
}

const ARMUCGameReferee::FMatchRobotSlot* ARMUCGameReferee::FindSentrySlot(FieldTeam Team) const
{
    const FMatchRobotSlot* Fallback = nullptr;
    for (const FMatchRobotSlot& Slot : MatchRobots)
    {
        if (Slot.Team != Team) continue;
        if (Slot.IsSentry()) return &Slot;
        if (!Fallback) Fallback = &Slot;
    }
    return Fallback;
}

void ARMUCGameReferee::SyncSharedTeamState()
{
    for (int32 T = 0; T < 2; ++T)
    {
        Competitors[T].RemainingGoldCoin = TeamGold[T];
    }
    for (FMatchRobotSlot& Slot : MatchRobots)
    {
        const unsigned TeamIdx = FRMUCFieldRules::Index(Slot.Team);
        Slot.State.RemainingGoldCoin = TeamGold[TeamIdx];
        if (Slot.Team == FieldTeam::Red)
        {
            if (Slot.RobotNumber == 3) Red3Hp = Slot.State.Hp;
            else if (Slot.RobotNumber == 4) Red4Hp = Slot.State.Hp;
        }
        else
        {
            if (Slot.RobotNumber == 3) Blue3Hp = Slot.State.Hp;
            else if (Slot.RobotNumber == 4) Blue4Hp = Slot.State.Hp;
        }
    }
}

std::optional<ARMUCGameReferee::FieldTeam> ARMUCGameReferee::TeamFor(const AVehicleRig* Vehicle) const
{
    if (const FMatchRobotSlot* Slot = FindSlot(Vehicle)) return Slot->Team;
    if (Vehicle && Vehicle == Rig) return FriendlyTeam();
    if (Vehicle && Vehicle == EnemyRig) return FRMUCFieldRules::Other(FriendlyTeam());
    return std::nullopt;
}

bool ARMUCGameReferee::IsChassisPoweredFor(const AVehicleRig* Robot) const
{
    if (GameProgress != ERMUCGameProgress::Running) return false;
    if (const FMatchRobotSlot* Slot = FindSlot(Robot))
    {
        return Slot->State.Hp > 0 && Slot->State.ChassisPowerCutTimer <= 0.0;
    }
    const auto Team = TeamFor(Robot);
    return Team && Competitor(*Team).Hp > 0 && Competitor(*Team).ChassisPowerCutTimer <= 0.0;
}

bool ARMUCGameReferee::GetChassisPowerBudgetFor(
    const AVehicleRig* Robot, double& OutPowerLimitW, double& OutBufferEnergyJ, double& OutMeasuredPowerW) const
{
    if (const FMatchRobotSlot* Slot = FindSlot(Robot))
    {
        OutPowerLimitW = Slot->PowerLimitW();
        OutBufferEnergyJ = Slot->State.ChassisBufferEnergyJ;
        OutMeasuredPowerW = Slot->State.ChassisPowerW;
        return true;
    }
    return false;
}

bool ARMUCGameReferee::IsSimMatchAutonomyActive(const AVehicleRig* Robot) const
{
    return bPhysicalMatch && IsRosCompetitor(Robot) &&
        GameProgress == ERMUCGameProgress::Running && IsChassisPoweredFor(Robot);
}

bool ARMUCGameReferee::SetSimMatchStance(const AVehicleRig* Robot, const FString& Stance)
{
    if (!bPhysicalMatch || !IsRosCompetitor(Robot) || GameProgress != ERMUCGameProgress::Running) return false;
    FMatchRobotSlot* Slot = FindSlot(Robot);
    if (!Slot || !Slot->IsSentry() || Slot->State.Hp <= 0) return false;
    ERMUCSentryStance Target = ERMUCSentryStance::Move;
    if (Stance == TEXT("MOVE")) Target = ERMUCSentryStance::Move;
    else if (Stance == TEXT("ATTACK")) Target = ERMUCSentryStance::Attack;
    else if (Stance == TEXT("DEFENSE")) Target = ERMUCSentryStance::Defense;
    else return false;
    return Slot->State.SimStance.TrySwitch(Target);
}

bool ARMUCGameReferee::IsFpvVideoCutFor(const AVehicleRig* Robot) const
{
    if (const FMatchRobotSlot* Slot = FindSlot(Robot))
    {
        return Slot->State.bOverheatLocked || Slot->State.bOverheatMatchLocked;
    }
    const auto Team = TeamFor(Robot);
    return Team && (Competitor(*Team).bOverheatLocked || Competitor(*Team).bOverheatMatchLocked);
}

void ARMUCGameReferee::RespawnState(FRMUCCompetitorState& Record, int32 MaxHp, bool bBuyback)
{
    Record.Hp = FRMUCRespawnRules::SpawnHp(MaxHp, bBuyback);
    Record.RespawnTimer = 0.0;
    Record.BarrelHeat = 0.0;
    Record.ChassisBufferEnergyJ = 60.0;
    Record.OverpowerDamageAccum = 0.0;
    Record.OverheatDamageAccum = 0.0;
    Record.bOverheatLocked = false;
    Record.SimStance.Reset();
    Record.InvulnerableTimer = bBuyback ? FRMUCRespawnRules::PaidProtectionSeconds : FRMUCRespawnRules::NaturalShieldSeconds;
    Record.bNaturalRespawnWeak = !bBuyback;
    Record.WeakTimer = bBuyback ? FRMUCRespawnRules::PaidProtectionSeconds : 0.0;
    Record.BuybackPowerTimer = bBuyback ? FRMUCRespawnRules::PaidPowerSeconds : 0.0;
}

void ARMUCGameReferee::RespawnSlot(FMatchRobotSlot& Slot, bool bBuyback)
{
    RespawnState(Slot.State, Slot.MaxHp(), bBuyback);
    RadarRules.OnRobotDeathOrRespawn(Slot.Team == FieldTeam::Red, Slot.RobotNumber);
    if (AVehicleRig* Vehicle = Slot.Vehicle.Get(); IsValid(Vehicle))
    {
        const bool bChassis = GameProgress == ERMUCGameProgress::Running;
        const bool bGimbal = GameProgress != ERMUCGameProgress::NotStart && GameProgress != ERMUCGameProgress::CountDown;
        Vehicle->SetMatchControlEnabled(bChassis, bGimbal);
    }
    SyncSharedTeamState();
}

void ARMUCGameReferee::RespawnCompetitor(FieldTeam Team, bool bBuyback)
{
    if (FMatchRobotSlot* Slot = FindSentrySlot(Team))
    {
        RespawnSlot(*Slot, bBuyback);
        return;
    }
    RespawnState(Competitor(Team), SentryMaxHp, bBuyback);
}

int32 ARMUCGameReferee::GetInstantRespawnCost() const
{
    return FRMUCRespawnRules::PaidCost(MatchElapsedSeconds, OwnSlot() ? OwnSlot()->Level() : 1);
}

bool ARMUCGameReferee::RequestInstantRespawn()
{
    if (GameProgress != ERMUCGameProgress::Running || IsOwnAlive()) return false;
    const int32 Cost = GetInstantRespawnCost();
    const unsigned TeamIdx = FRMUCFieldRules::Index(FriendlyTeam());
    if (TeamGold[TeamIdx] < Cost)
    {
        PushBannerEvent(FString::Printf(TEXT("BUYBACK REQUIRES %d GOLD"), Cost), 2.5);
        return false;
    }
    TeamGold[TeamIdx] -= Cost;
    auto& Record = Own();
    ++Record.OwnBuybackCount;
    if (FMatchRobotSlot* Self = OwnSlot())
    {
        RespawnSlot(*Self, true);
        PushCombatBroadcast(BroadcastTeam(Self->Team), Self->DisplayName(),
            FString::Printf(TEXT("BUYBACK (-%dG)"), Cost), 0, TEXT("100% HP RESPAWN"), 3.0);
    }
    else
    {
        RespawnCompetitor(FriendlyTeam(), true);
        PushCombatBroadcast(BroadcastTeam(FriendlyTeam()), SentryName(FriendlyTeam()),
            FString::Printf(TEXT("BUYBACK (-%dG)"), Cost), 0, TEXT("100% HP RESPAWN"), 3.0);
    }
    SyncSharedTeamState();
    return true;
}

void ARMUCGameReferee::StepRespawnSlot(FMatchRobotSlot& Slot, double DeltaSeconds)
{
    auto& Record = Slot.State;
    constexpr double TimerTolerance = 1e-9;
    if (Record.Hp > 0)
    {
        const auto TickTimer = [DeltaSeconds](double& Remaining)
        {
            Remaining = Remaining <= DeltaSeconds + TimerTolerance ? 0.0 : Remaining - DeltaSeconds;
        };
        TickTimer(Record.WeakTimer);
        TickTimer(Record.InvulnerableTimer);
        TickTimer(Record.BuybackPowerTimer);
        return;
    }

    const auto Team = Slot.Team;
    const int32 BaseHp = FieldRules.Get(Team).BaseHp;
    const AVehicleRig* Vehicle = Slot.Vehicle.Get();
    const bool bAtSupply = IsValid(Vehicle) &&
        (ObserveFieldPoints(*Vehicle)[FRMUCFieldRules::Index(Team)].Supply.value_or(false) ||
         IsSupplyVisualTagVisible(*Vehicle, Team));

    // §5.3.2 rounds the death-time requirement before §5.6.1 applies logistics.
    Record.OwnRespawnDuration = Record.RespawnBaseRequirement / FRMUCFieldRules::LogisticsFactor(BaseHp);
    Record.RespawnTimer += DeltaSeconds * FRMUCRespawnRules::ProgressPerSecond(bAtSupply, BaseHp);
    if (Record.RespawnTimer + TimerTolerance >= Record.OwnRespawnDuration)
    {
        RespawnSlot(Slot, false);
        PushCombatBroadcast(BroadcastTeam(Team), Slot.DisplayName(), TEXT("RESPAWNED"), 0,
            TEXT("10% HP / WEAK & INVULN"), 3.5);
    }
}

void ARMUCGameReferee::ClearWeakAtGainCard(FMatchRobotSlot& Slot)
{
    auto& Record = Slot.State;
    if (Record.Hp <= 0 || !Record.IsWeak()) return;
    const auto& Points = Slot.PointEffects;
    const auto& OwnCard = Slot.PhysicalContacts[FRMUCFieldRules::Index(Slot.Team)];
    bool bAtCard = (Points.bSupply && OwnCard.Supply.value_or(false)) ||
        (Points.bBase && OwnCard.Base.value_or(false));
    for (FieldTeam Site : FRMUCFieldRules::Teams)
    {
        if (bAtCard || !Points.bFullOutpost) break;
        const auto& Control = FieldRules.Get(Site).OutpostControl;
        const auto& Incoming = Site == FieldTeam::Red ? BlueDart : RedDart;
        bAtCard = Control.Controller == Slot.Team && Control.bFull &&
            Slot.PhysicalContacts[FRMUCFieldRules::Index(Site)].Outpost.value_or(false) &&
            Incoming.GainPointSuppressionRemaining(ERMUCDartTarget::Outpost) <= 0.0;
    }
    if (bAtCard)
    {
        Record.InvulnerableTimer = FRMUCRespawnRules::ShieldAfterGainCard(
            Record.InvulnerableTimer, !Record.bNaturalRespawnWeak);
        Record.bNaturalRespawnWeak = false;
        Record.WeakTimer = 0.0;
    }
}

void ARMUCGameReferee::StepRfidAndBuffsSlot(FMatchRobotSlot& Slot, double DeltaSeconds)
{
    auto& Record = Slot.State;
    const FieldTeam Team = Slot.Team;
    const unsigned TeamIdx = FRMUCFieldRules::Index(Team);
    Slot.TeamLevelCap = TechCoreRules.TeamLevelCap(TeamIdx);
    const auto& Rune = RuneRules.Get(Team == FieldTeam::Red);
    const auto& Points = Slot.PointEffects;
    const bool bCanGain = Record.Hp > 0 && !Record.IsWeak();
    Record.EnergyBuffTimer = RuneRules.EffectiveBuffRemaining(Team == FieldTeam::Red);
    Record.EvSmallEnergy = Record.EnergyBuffTimer > 0. && !Rune.bBig ? 1 : 0;
    Record.EvBigEnergy = Record.EnergyBuffTimer > 0. && Rune.bBig ? 1 : 0;
    Record.BuffRecovery = bCanGain ? Record.OwnLogistics.RecoveryPercent(MatchElapsedSeconds, FieldRules.Get(Team).BaseHp, Points) : 0;
    Record.BuffVulnerability = bCanGain ? Points.VulnerabilityPercent : 0;
    const double RuneCoolingMult = Record.EnergyBuffTimer > 0. ? double(Rune.CoolingMultiplier) : 1.0;
    const double TraversalCoolingMult = bCanGain ? Slot.HighlandTraversal.EffectiveCoolingMultiplier(MatchElapsedSeconds) : 1.0;
    Record.BuffCoolingMultiplier = FMath::Max(RuneCoolingMult, TraversalCoolingMult);
    Record.BuffCooling = static_cast<uint8>(FMath::Max<int32>(1, FMath::RoundToInt(Record.BuffCoolingMultiplier)));
    const int32 TechCoreDef = TechCoreRules.PermanentDefencePercent(TeamIdx); // Non-field buff: persists even when Weak/respawned
    Record.BuffDefence = static_cast<uint8>(FMath::Max3<int32>(
        bCanGain ? Points.DefencePercent : 0,
        Record.EnergyBuffTimer > 0. ? Rune.DefencePercent : 0,
        TechCoreDef));
    Record.BuffAttack = Record.EnergyBuffTimer > 0. ? Rune.AttackPercent : 0;
    if (Slot.IsSentry())
    {
        const auto Modifiers = Record.SimStance.Modifiers();
        Record.BuffDefence = FMath::Max<uint8>(Record.BuffDefence, Modifiers.DefenceBonusPercent);
        Record.BuffVulnerability = FMath::Max<uint8>(Record.BuffVulnerability, Modifiers.VulnerabilityBonusPercent);
    }
    // RMUC 2027 §5.7.4: Effective opponent radar vulnerability (15/20%, or 30/40% under Double Vuln; 0% if jammed)
    const bool bSlotRed = (Team == FieldTeam::Red);
    Record.RadarMarkProgress = RadarRules.EnemyMarkProgress(!bSlotRed, Slot.RobotNumber);
    const int32 RadarVulnPct = Record.Hp > 0
        ? RadarRules.EffectiveVulnerabilityOnRobot(bSlotRed, Slot.RobotNumber) : 0;
    Record.RadarVulnerabilityPercent = static_cast<uint8>(FMath::Clamp(RadarVulnPct, 0, 100));
    if (RadarVulnPct > 0)
    {
        Record.BuffVulnerability = static_cast<uint8>(FMath::Min<int32>(250, int32(Record.BuffVulnerability) + RadarVulnPct));
    }
    Record.bRfidBase = Points.bBase;
    Record.bRfidCentralHighland = Points.bCentralHighland;
    Record.bRfidFortress = Points.bFortress;
    Record.bRfidOutpost = Points.bFullOutpost;
    Record.bRfidSupplyNonExchange = false;
    Record.bRfidSupplyExchange = Points.bSupply;
    Record.EvNonOverlapSupply = Record.bRfidSupplyNonExchange;
    Record.EvOverlapSupply = Record.bRfidSupplyExchange;
    Record.EvSupplyZone = Points.bSupply;
    Record.EvCentralHighland = Record.bRfidCentralHighland;

}

void ARMUCGameReferee::StepRfidAndBuffs(FieldTeam Team, double DeltaSeconds)
{
    if (FMatchRobotSlot* Slot = FindSentrySlot(Team)) StepRfidAndBuffsSlot(*Slot, DeltaSeconds);
}

void ARMUCGameReferee::StepPowerAndHeatSlot(FMatchRobotSlot& Slot, double DeltaSeconds)
{
    const AVehicleRig* Vehicle = Slot.Vehicle.Get();
    if (!IsValid(Vehicle)) return;
    auto& Record = Slot.State;
    const FieldTeam Team = Slot.Team;
    const int32 MaxHp = Slot.MaxHp();
    const double HeatLimit = Slot.HeatLimit();
    Record.ChassisPowerCutTimer = FMath::Max(0.0, Record.ChassisPowerCutTimer - DeltaSeconds);
    Record.OverspeedLockTimer = FMath::Max(0.0, Record.OverspeedLockTimer - DeltaSeconds);
    if (Slot.IsSentry()) Record.SimStance.Step(DeltaSeconds);

    const FVector Velocity = Vehicle->GetCommandOriginVelocity();
    const double SpeedMps = FVector2D(Velocity.X, Velocity.Y).Size() * 0.01;
    const double YawRate = FMath::Abs(Vehicle->GetMeasuredYawRate());
    Record.ChassisPowerW = IsChassisPoweredFor(Vehicle) ?
        (12.0 + 11.5 * SpeedMps * SpeedMps * 0.35 + 1.8 * YawRate * YawRate) : 0.0;

    Record.Referee10HzAccum += DeltaSeconds;
    const auto& Points = Slot.PointEffects;
    const double BaseCooling = Slot.BaseCoolingPerSec();
    const double Cooling = FMath::Max(BaseCooling * FMath::Max(1.0, Record.BuffCoolingMultiplier),
        BaseCooling + (Record.IsWeak() ? 0 : Points.FortressCoolingBonus));
    const double PowerLimit = Slot.PowerLimitW();
    while (Record.Referee10HzAccum >= 0.1)
    {
        Record.Referee10HzAccum -= 0.1;
        // Official RMUC 10Hz overheat HP deduction while Q1 > Q0 (before cooling tick)
        if (Record.Hp > 0 && Record.BarrelHeat > HeatLimit)
        {
            Record.OverheatDamageAccum += ComputeRMUCOverheatDamagePerTick(Record.BarrelHeat, HeatLimit, MaxHp);
            const int32 HeatDmg = FMath::FloorToInt(Record.OverheatDamageAccum + 1e-9);
            if (HeatDmg > 0)
            {
                Record.OverheatDamageAccum -= HeatDmg;
                ApplyRobotDamage(Slot, nullptr, 0, HeatDmg, ERMUCHpDeductionReason::OverHeat);
            }
        }
        else
        {
            Record.OverheatDamageAccum = 0.0;
        }
        Record.BarrelHeat = FMath::Max(0.0, Record.BarrelHeat - Cooling * 0.1);
        if (Record.bOverheatLocked && !Record.bOverheatMatchLocked && Record.BarrelHeat <= 1e-6)
        {
            Record.bOverheatLocked = false;
            PushCombatBroadcast(BroadcastTeam(Team), Slot.DisplayName(), TEXT("BARREL COOLED TO 0"),
                0, TEXT("SHOOTER & VIDEO RESTORED"), 2.5);
        }
        if (Record.Hp <= 0) continue;
        // Official RMUC 10Hz chassis buffer energy & tiered overpower HP deduction (no 5s chassis cut)
        const double NetPower = Record.ChassisPowerW - PowerLimit;
        if (NetPower > 0.0)
        {
            if (Record.ChassisBufferEnergyJ > 1e-6)
            {
                Record.ChassisBufferEnergyJ = FMath::Max(0.0, Record.ChassisBufferEnergyJ - NetPower * 0.1);
            }
            if (Record.ChassisBufferEnergyJ <= 1e-6)
            {
                Record.OverpowerDamageAccum += ComputeRMUCOverpowerDamagePerTick(
                    Record.ChassisPowerW, PowerLimit, Record.ChassisBufferEnergyJ, MaxHp);
                const int32 PowerDmg = FMath::FloorToInt(Record.OverpowerDamageAccum + 1e-9);
                if (PowerDmg > 0)
                {
                    Record.OverpowerDamageAccum -= PowerDmg;
                    ApplyRobotDamage(Slot, nullptr, 0, PowerDmg, ERMUCHpDeductionReason::OverPower);
                }
                if (MatchElapsedSeconds >= Record.NextOverpowerBannerSec)
                {
                    Record.NextOverpowerBannerSec = MatchElapsedSeconds + 2.0;
                    PushCombatBroadcast(BroadcastTeam(Team), Slot.DisplayName(), TEXT("OVERPOWER"), 0, TEXT("HP PENALTY"), 2.0);
                }
            }
        }
        else
        {
            Record.OverpowerDamageAccum = 0.0;
            Record.ChassisBufferEnergyJ = FMath::Min(60.0, Record.ChassisBufferEnergyJ + (-NetPower) * 0.1);
        }
    }
    const double Ratio = Record.ChassisBufferEnergyJ / 60.0;
    Record.BuffRemainingEnergy = Ratio < 0.5 ? static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(Ratio * 100.0), 0, 50)) : 0x32;
}

void ARMUCGameReferee::StepPowerAndHeat(FieldTeam Team, double DeltaSeconds)
{
    if (FMatchRobotSlot* Slot = FindSentrySlot(Team)) StepPowerAndHeatSlot(*Slot, DeltaSeconds);
}

void ARMUCGameReferee::AwardInfantryExperience(FMatchRobotSlot& Slot, int32 BaseTenths, bool bApplyRuneBonus)
{
    if (!Slot.IsInfantry() || BaseTenths <= 0) return;
    const unsigned TeamIdx = FRMUCFieldRules::Index(Slot.Team);
    Slot.TeamLevelCap = TechCoreRules.TeamLevelCap(TeamIdx);
    // RMUC 2027 §5.4.3 p.85: Once a robot reaches the team level cap, it no longer gains XP.
    if (Slot.Level() >= Slot.TeamLevelCap) return;
    const int32 TotalTenths = bApplyRuneBonus
        ? (BaseTenths + RuneRules.AwardExperienceBonus(Slot.Team == FieldTeam::Red, BaseTenths))
        : BaseTenths;
    const int32 BeforeMax = Slot.MaxHp();
    const int32 CapExp = FMatchRobotSlot::ExperienceCapForLevel(Slot.TeamLevelCap);
    Slot.State.ExperienceTenths = FMath::Min(CapExp, Slot.State.ExperienceTenths + TotalTenths);
    const int32 MaxHpGain = Slot.MaxHp() - BeforeMax;
    if (Slot.State.Hp > 0 && MaxHpGain > 0)
    {
        Slot.State.Hp = FMath::Min(Slot.MaxHp(), Slot.State.Hp + MaxHpGain);
    }
}

void ARMUCGameReferee::SplitInfantryExperience(FieldTeam Team, int32 TotalBaseTenths, bool bApplyRuneBonus)
{
    if (TotalBaseTenths <= 0) return;
    TArray<FMatchRobotSlot*, TInlineAllocator<4>> AliveInfantry;
    for (FMatchRobotSlot& Slot : MatchRobots)
    {
        if (Slot.Team == Team && Slot.IsInfantry() && Slot.State.Hp > 0 && IsValid(Slot.Vehicle.Get()))
        {
            AliveInfantry.Add(&Slot);
        }
    }
    if (AliveInfantry.IsEmpty()) return;
    const int32 TotalTenths = bApplyRuneBonus
        ? (TotalBaseTenths + RuneRules.AwardExperienceBonus(Team == FieldTeam::Red, TotalBaseTenths))
        : TotalBaseTenths;
    const int32 Share = FMath::RoundToInt(double(TotalTenths) / double(AliveInfantry.Num()));
    for (FMatchRobotSlot* Slot : AliveInfantry)
    {
        AwardInfantryExperience(*Slot, Share, false);
    }
}

int32 ARMUCGameReferee::ComputeStructureHitDamage(FieldTeam Attacker, FieldTeam Defender, int32 RawDamage, bool bDart) const
{
    if (RawDamage <= 0) return 0;
    if (bDart) return RawDamage;
    const bool bAtkRed = Attacker == FieldTeam::Red;
    const bool bDefRed = Defender == FieldTeam::Red;
    const auto& Attack = RuneRules.Get(bAtkRed);
    const auto& Defence = RuneRules.Get(bDefRed);
    const double AttackMultiplier = RuneRules.EffectiveBuffRemaining(bAtkRed) > 0. && Attack.AttackPercent > 0
        ? Attack.AttackPercent / 100. : 1.;
    const int32 RuneDefence = RuneRules.EffectiveBuffRemaining(bDefRed) > 0. ? Defence.DefencePercent : 0;
    const int32 TechCoreDefence = TechCoreRules.PermanentDefencePercent(bDefRed ? 0 : 1);
    const int32 DefencePercent = FMath::Max(RuneDefence, TechCoreDefence);
    return FMath::Max(1, FMath::RoundToInt(double(RawDamage) * AttackMultiplier * (1.0 - double(DefencePercent) / 100.0)));
}

void ARMUCGameReferee::RecordSlotHit(FMatchRobotSlot& Attacker, int32 Damage)
{
    ++Attacker.State.TotalHitsLanded;
    Attacker.State.HitConfirmHudFlash = 0.30;
    Attacker.State.LastHitDamageShown = Damage;
    (Attacker.Team == FieldTeam::Red ? RedAttackDamage : BlueAttackDamage) += Damage;
}

void ARMUCGameReferee::RecordHit(FieldTeam Attacker, int32 Damage)
{
    if (FMatchRobotSlot* Slot = FindSentrySlot(Attacker))
    {
        RecordSlotHit(*Slot, Damage);
        return;
    }
    auto& Record = Competitor(Attacker);
    ++Record.TotalHitsLanded;
    Record.HitConfirmHudFlash = 0.30;
    Record.LastHitDamageShown = Damage;
    (Attacker == FieldTeam::Red ? RedAttackDamage : BlueAttackDamage) += Damage;
}

bool ARMUCGameReferee::ApplyRobotDamage(FMatchRobotSlot& Target, FMatchRobotSlot* Attacker, int32 ArmorId,
    int32 RawDamage, ERMUCHpDeductionReason Reason)
{
    auto& Record = Target.State;
    const bool bRulePenalty = (Reason == ERMUCHpDeductionReason::OverPower || Reason == ERMUCHpDeductionReason::OverHeat);
    const bool bDartDamage = Reason == ERMUCHpDeductionReason::Dart;
    const bool bDirectDamage = bRulePenalty || bDartDamage;
    if (GameProgress != ERMUCGameProgress::Running || Record.Hp <= 0 || (!bDirectDamage && Record.InvulnerableTimer > 0.0) || RawDamage <= 0)
        return false;
    const int32 Attack = Attacker ? Attacker->State.BuffAttack : 0;
    const double Scale = bDirectDamage ? 1.0 :
        ((Attack > 0 ? Attack / 100. : 1.) * (1. + (Record.BuffVulnerability - Record.BuffDefence) / 100.));
    const int32 Damage = FMath::Min(Record.Hp, FMath::Max(1, FMath::RoundToInt(RawDamage * Scale)));
    Record.Hp -= Damage;
    if (!bRulePenalty)
    {
        Record.OwnLogistics.MarkCombat(MatchElapsedSeconds);
    }
    Record.LastArmorId = static_cast<uint8>(ArmorId);
    Record.LastDeductionReason = Reason;
    Record.bHpDeducedThisStep = true;
    Record.OwnHitHudFlash = bRulePenalty ? 0.30 : 0.55;
    Record.OwnLedFlash = 0.30;
    if (Attacker)
    {
        RecordSlotHit(*Attacker, Damage);
        // RMUC 2027 Table 5-14: +4 XP per damage dealt to enemy robot
        if (!bDirectDamage && Attacker->IsInfantry())
        {
            AwardInfantryExperience(*Attacker, Damage * 40, true);
        }
    }
    if (Record.Hp == 0)
    {
        Target.HighlandTraversal.ClearAllOnDeath();
        RadarRules.OnRobotDeathOrRespawn(Target.Team == FieldTeam::Red, Target.RobotNumber);
        // RMUC 2027 §5.3.1: Death cancels any pending Remote Heal immediately with NO gold refund.
        Record.OwnLogistics.DeliverRemoteHeal(MatchElapsedSeconds, false, Target.MaxHp(), Record.Hp);
        Record.BarrelHeat = 0.0;
        Record.ChassisBufferEnergyJ = 60.0;
        Record.OverpowerDamageAccum = 0.0;
        Record.OverheatDamageAccum = 0.0;
        Record.bOverheatLocked = false;
        Record.RespawnTimer = 0.0;
        Record.RespawnBaseRequirement = ComputeRMUCRespawnDurationSeconds(MatchElapsedSeconds, Record.OwnBuybackCount);
        Record.OwnRespawnDuration = Record.RespawnBaseRequirement / FRMUCFieldRules::LogisticsFactor(FieldRules.Get(Target.Team).BaseHp);
        Record.bNaturalRespawnWeak = false;
        Record.WeakTimer = 0.0;
        Record.InvulnerableTimer = 0.0;
        Record.BuybackPowerTimer = 0.0;
        // RMUC 2027 Table 5-14: Robot elimination XP (dart hits use fixed dart XP, no kill bonus)
        if (!bDartDamage)
        {
            const int32 VictimLv = Target.IsSentry() ? 1 : Target.Level();
            if (Attacker && Attacker->IsInfantry())
            {
                const int32 Diff = FMath::Max(0, VictimLv - Attacker->Level());
                const int32 KillXpTenths = FMath::RoundToInt(500.0 * VictimLv * (1.0 + 0.2 * Diff));
                AwardInfantryExperience(*Attacker, KillXpTenths, true);
            }
            else if (!bRulePenalty)
            {
                const FieldTeam Opposing = FRMUCFieldRules::Other(Target.Team);
                int32 SumExp = 0, Count = 0;
                for (const FMatchRobotSlot& Mate : MatchRobots)
                {
                    if (Mate.Team == Opposing && Mate.IsInfantry() && Mate.State.Hp > 0 && IsValid(Mate.Vehicle.Get()))
                    {
                        SumExp += Mate.State.ExperienceTenths;
                        ++Count;
                    }
                }
                if (Count > 0)
                {
                    const int32 AvgLv = FMatchRobotSlot::LevelForExperienceTenths(SumExp / Count,
                        TechCoreRules.TeamLevelCap(FRMUCFieldRules::Index(Opposing)));
                    const int32 Diff = FMath::Max(0, VictimLv - AvgLv);
                    const int32 KillXpTenths = FMath::RoundToInt(500.0 * VictimLv * (1.0 + 0.2 * Diff));
                    SplitInfantryExperience(Opposing, KillXpTenths, true);
                }
            }
        }
        const FieldTeam SourceTeam = Attacker ? Attacker->Team : FRMUCFieldRules::Other(Target.Team);
        const FString SourceName = bDartDamage ? (SourceTeam == FieldTeam::Red ? TEXT("红方飞镖") : TEXT("蓝方飞镖"))
            : Attacker ? Attacker->DisplayName() : FString(SentryName(SourceTeam));
        PushCombatBroadcast(BroadcastTeam(SourceTeam), SourceName, TEXT("ELIMINATED"),
            BroadcastTeam(Target.Team), Target.DisplayName(), 4.0);
        if (AVehicleRig* Vehicle = Target.Vehicle.Get(); IsValid(Vehicle))
        {
            Vehicle->SetMatchControlEnabled(false, false);
            Vehicle->SetContactDrive(0.0, 0.0, true);
        }
    }
    SyncSharedTeamState();
    return true;
}

bool ARMUCGameReferee::ApplySentryDamage(FieldTeam Target, std::optional<FieldTeam> Attacker, int32 ArmorId,
    int32 RawDamage, ERMUCHpDeductionReason Reason)
{
    if (FMatchRobotSlot* TargetSlot = FindSentrySlot(Target))
    {
        FMatchRobotSlot* AttackerSlot = Attacker ? FindSentrySlot(*Attacker) : nullptr;
        return ApplyRobotDamage(*TargetSlot, AttackerSlot, ArmorId, RawDamage, Reason);
    }
    return false;
}

void ARMUCGameReferee::Advance(
    double DeltaSeconds,
    bool bFirePressed,
    const FTransform& MuzzleTransform,
    const FVector& AimTargetWorldCm,
    bool bHasAimTarget,
    bool bHasMuzzle)
{
    const double Dt = FMath::Clamp(DeltaSeconds, 0.0, 0.1);
    const ERMUCGameProgress PreviousProgress = GameProgress;
    for (auto& Record : Competitors) Record.bHpDeducedThisStep = false;
    for (FMatchRobotSlot& Slot : MatchRobots) Slot.State.bHpDeducedThisStep = false;
    StepMatchClock(Dt);
    StepFieldDevices(Dt);
    if (GameProgress == ERMUCGameProgress::Running)
    {
        const double RunningSeconds = FMath::Min(Dt, MatchElapsedSeconds);
        for (FMatchRobotSlot& Slot : MatchRobots) StepRespawnSlot(Slot, RunningSeconds);
    }
    if (RuneClientBridge) RuneClientBridge->Tick(*this);
#if WITH_DEV_AUTOMATION_TESTS
    static const bool bRespawnParityProbe = FParse::Param(FCommandLine::Get(), TEXT("RefereeRespawnParityProbe"));
    if (bRespawnParityProbe && GameProgress == ERMUCGameProgress::Running) StepRespawnParityProbe();
    static const FString ArmorProof = []
    {
        FString Directory;
        FParse::Value(FCommandLine::Get(), TEXT("RefereeArmorPresentationProof="), Directory);
        return Directory;
    }();
    if (!ArmorProof.IsEmpty() && MatchElapsedSeconds >= 3.)
    {
        const bool bPassed = VerifyArmorPresentation(ArmorProof);
        FPlatformMisc::RequestExitWithStatus(false, bPassed ? 0 : 2);
        return;
    }
    static const bool bRespawnProof = FParse::Param(FCommandLine::Get(), TEXT("RefereeRespawnProof"));
    if (bRespawnProof && bPhysicalMatch && GameProgress == ERMUCGameProgress::Running)
    {
        static int32 RespawnProofStage = 0;
        if ((RespawnProofStage == 0 && MatchElapsedSeconds >= 12.0) ||
            (RespawnProofStage == 1 && IsOwnAlive() && Own().InvulnerableTimer <= 0.0))
        {
            InjectSelfArmorHit(0, GetOwnMaxHp() * 2);
            if (!IsOwnAlive()) ++RespawnProofStage;
        }
        else if (RespawnProofStage == 2 && Own().RespawnTimer >= 1.3 && RequestInstantRespawn())
        {
            ++RespawnProofStage;
        }
    }
    if (FParse::Param(FCommandLine::Get(), TEXT("RefereeProjectileSelfTest")))
    {
        const bool bPassed = VerifyProjectileQueries();
        AdvanceHudAudio(PreviousProgress);
        FPlatformMisc::RequestExitWithStatus(true, bPassed ? 0 : 2);
        return;
    }
    static const bool bThermalProof = FParse::Param(FCommandLine::Get(), TEXT("RefereeHudAudioThermalProof"));
    if (bThermalProof && GameProgress == ERMUCGameProgress::Running)
        bFirePressed = MatchElapsedSeconds < 11.0 || (MatchElapsedSeconds >= 14.0 && MatchElapsedSeconds < 23.0);
#endif
    if (!IsRosCompetitor(Rig) && !IsInfantryAiControlledFor(Rig)) SetRosFlywheels(Rig, bFirePressed && bHasMuzzle);
    if (GameProgress == ERMUCGameProgress::Running)
    {
        StepRadarSystem(Dt);
        for (FMatchRobotSlot& Slot : MatchRobots)
        {
            StepRfidAndBuffsSlot(Slot, Dt);
            StepPowerAndHeatSlot(Slot, Dt);
        }
        if (bFirePressed && bHasMuzzle) FireProjectile(MuzzleTransform);
    }
    StepAerialSystem(Dt);
    StepProjectiles(Dt);
    StepInfantryAI(Dt);
#if WITH_DEV_AUTOMATION_TESTS
    StepRuneLifecycleProbe();
#endif
    AdvanceHudAudio(PreviousProgress);
    StepDynamicArenaAndEnemy(Dt);
}

bool ARMUCGameReferee::RequestRadarDoubleVulnerability(bool bRed)
{
    if (GameProgress != ERMUCGameProgress::Running) return false;
    if (!RadarRules.TriggerDoubleVulnerability(bRed))
    {
        if (bCommanderSeatActive && bRed == bFriendlyRed)
        {
            const auto& T = RadarRules.Teams[bRed ? 0 : 1];
            if (RadarRules.IsDoubleVulnExhausted(bRed))
            {
                PushBannerEvent(TEXT("双倍易伤本场额度已耗尽 (2/2)"), 2.4);
            }
            else if (T.ActiveDoubleVulnSec > 0.0)
            {
                PushBannerEvent(FString::Printf(TEXT("双倍易伤生效中 (剩余 %.1fs · 已用 %d/2)"),
                    T.ActiveDoubleVulnSec, T.DoubleVulnUsed), 2.2);
            }
            else
            {
                PushBannerEvent(FString::Printf(TEXT("双倍易伤未就绪 (充能 %.0f/60s · 剩余额度 %d/2)"),
                    T.DoubleVulnAccumSec, FRMUCRadarRules::MaxDoubleVulnCharges - T.DoubleVulnUsed), 2.2);
            }
        }
        return false;
    }
    const auto& T = RadarRules.Teams[bRed ? 0 : 1];
    const TCHAR* SideCn = bRed ? TEXT("红方雷达") : TEXT("蓝方雷达");
    const TCHAR* TargetCn = bRed ? TEXT("蓝方全队 (易伤翻倍 30s)") : TEXT("红方全队 (易伤翻倍 30s)");
    PushCombatBroadcast(bRed ? 1 : -1, SideCn, FString::Printf(TEXT("触发双倍易伤 (%d/2)"), T.DoubleVulnUsed),
        bRed ? -1 : 1, TargetCn, 4.0);
    PushBannerEvent(FString::Printf(TEXT("%s 触发双倍易伤 (%d/2)  //  敌方雷达易伤翻倍 30 秒"), SideCn, T.DoubleVulnUsed), 4.0);
    FRMUCHudAudio::Play(GetWorld(), ERMUCHudAudioCue::Start);
    return true;
}

bool ARMUCGameReferee::RequestRadarJammerUpgrade(bool bRed)
{
    if (GameProgress != ERMUCGameProgress::Running) return false;
    if (!RadarRules.UpgradeJammerLevel(bRed))
    {
        if (bCommanderSeatActive && bRed == bFriendlyRed)
        {
            const auto& T = RadarRules.Teams[bRed ? 0 : 1];
            PushBannerEvent(T.JammerLevel >= FRMUCRadarRules::MaxJammerLevel
                ? TEXT("电磁干扰波已达最高等级 Lv.3")
                : FString::Printf(TEXT("干扰波冷却中 (剩余 %.1fs)"), T.JammerCooldownSec), 2.0);
        }
        return false;
    }
    const int32 NewLv = RadarRules.Teams[bRed ? 0 : 1].JammerLevel;
    const bool bSuppressesEnemy = RadarRules.IsRadarSuppressed(!bRed);
    const TCHAR* SideCn = bRed ? TEXT("红方雷达") : TEXT("蓝方雷达");
    PushCombatBroadcast(bRed ? 1 : -1, SideCn, FString::Printf(TEXT("电磁干扰波 Lv.%d"), NewLv),
        bRed ? -1 : 1, bSuppressesEnemy ? TEXT("敌方雷达易伤已被压制") : TEXT("提升信道等级"), 3.2);
    PushBannerEvent(FString::Printf(TEXT("%s 电磁干扰波升至 Lv.%d%s"), SideCn, NewLv,
        bSuppressesEnemy ? TEXT("  //  已压制敌方雷达易伤") : TEXT("")), 3.2);
    return true;
}

bool ARMUCGameReferee::RequestRadarJammerAction(bool bRed)
{
    if (GameProgress != ERMUCGameProgress::Running) return false;
    const auto& OwnRad = RadarRules.Teams[bRed ? 0 : 1];
    const auto& OppRad = RadarRules.Teams[bRed ? 1 : 0];
    // In Commander seat, when opponent holds a suppressing or equal active jammer wave (Lv >= 1),
    // pressing [J] opens the timed Rhine Lab EM Decryption Puzzle (3 stages x 3 modes) to shatter & flip!
    const bool bShouldDecrypt = bCommanderSeatActive && bRed == bFriendlyRed &&
        OppRad.JammerLevel >= 1 && (RadarRules.IsRadarSuppressed(bRed) || OppRad.JammerLevel >= OwnRad.JammerLevel);
    if (bShouldDecrypt)
    {
        if (CommanderDecryptPuzzle.bActive) return false;
        if (OwnRad.CounterCooldownSec > 0.0)
        {
            PushBannerEvent(FString::Printf(TEXT("密钥破译终端冷却中 (剩余 %.1fs)"), OwnRad.CounterCooldownSec), 2.0);
            return false;
        }
        const int32 Stage = FMath::Clamp(OppRad.JammerLevel, 1, 3);
        const ERMUCDecryptMode Mode = static_cast<ERMUCDecryptMode>(NextDecryptModeCycle % 3);
        ++NextDecryptModeCycle;
        const uint32 Seed = static_cast<uint32>(FMath::Rand()) ^ static_cast<uint32>(MatchElapsedSeconds * 1000.0);
        CommanderDecryptPuzzle.Begin(bRed, Stage, Mode, Seed);
        return true;
    }
    return RequestRadarJammerUpgrade(bRed);
}

void ARMUCGameReferee::HandleCommanderDecryptOutcome(ERMUCDecryptOutcome Outcome)
{
    if (Outcome == ERMUCDecryptOutcome::None || Outcome == ERMUCDecryptOutcome::InProgress) return;
    const bool bRed = CommanderDecryptPuzzle.bTeamRed;
    const int32 Stage = CommanderDecryptPuzzle.Stage;
    const TCHAR* SideCn = bRed ? TEXT("红方指挥官") : TEXT("蓝方指挥官");
    if (Outcome == ERMUCDecryptOutcome::Solved)
    {
        RadarRules.ApplyCounterDecryptionSuccess(bRed);
        const int32 OwnLv = RadarRules.Teams[bRed ? 0 : 1].JammerLevel;
        const int32 OppLv = RadarRules.Teams[bRed ? 1 : 0].JammerLevel;
        PushCombatBroadcast(bRed ? 1 : -1, SideCn, FString::Printf(TEXT("破译 Lv.%d 干扰成功"), Stage),
            bRed ? -1 : 1, FString::Printf(TEXT("反超压制 (Lv.%d vs Lv.%d)"), OwnLv, OppLv), 4.0);
        PushBannerEvent(FString::Printf(TEXT("密钥破译成功  //  已击碎敌方 Lv.%d 干扰波并反超压制 (Lv.%d vs Lv.%d)"),
            Stage, OwnLv, OppLv), 4.0);
        FRMUCHudAudio::Play(GetWorld(), ERMUCHudAudioCue::Start);
    }
    else
    {
        RadarRules.ApplyCounterDecryptionFailure(bRed);
        PushBannerEvent(Outcome == ERMUCDecryptOutcome::FailedAborted
            ? TEXT("已中止密钥破译  //  破译终端冷却 10 秒")
            : TEXT("密钥破译超时失败  //  敌方继续压制 (冷却 10 秒)"), 3.0);
    }
}

void ARMUCGameReferee::SubmitCommanderDecryptDir(ERMUCDecryptDir Dir)
{
    if (!CommanderDecryptPuzzle.bActive) return;
    HandleCommanderDecryptOutcome(CommanderDecryptPuzzle.InputDir(Dir));
}

void ARMUCGameReferee::SubmitCommanderDecryptConfirm()
{
    if (!CommanderDecryptPuzzle.bActive) return;
    HandleCommanderDecryptOutcome(CommanderDecryptPuzzle.InputConfirm());
}

void ARMUCGameReferee::AbortCommanderDecrypt()
{
    if (!CommanderDecryptPuzzle.bActive) return;
    HandleCommanderDecryptOutcome(CommanderDecryptPuzzle.Abort());
}

ERMUCRadarSampleQuality ARMUCGameReferee::EvaluateRadarLosSample(bool bRadarRed, const AVehicleRig& Target) const
{
    const UWorld* World = GetWorld();
    if (!World) return ERMUCRadarSampleQuality::Miss;
    const FVector OriginCm = GetRadarStandLocationCm(bRadarRed);
    const FVector BaseLocCm = Target.GetActorLocation();
    const FVector ToTarget = (BaseLocCm - OriginCm).GetSafeNormal2D();
    const FVector RightPerp(-ToTarget.Y, ToTarget.X, 0.0);
    // 4-point multi-ray body occlusion check (center chest, upper turret, left/right flanks)
    const FVector SampleTargets[4] = {
        BaseLocCm + FVector(0.0, 0.0, 38.0),
        BaseLocCm + FVector(0.0, 0.0, 82.0),
        BaseLocCm + RightPerp * 26.0 + FVector(0.0, 0.0, 44.0),
        BaseLocCm - RightPerp * 26.0 + FVector(0.0, 0.0, 44.0)
    };
    FCollisionQueryParams Params(SCENE_QUERY_STAT(RMSimRadarLos), false);
    Params.AddIgnoredActor(this);
    int32 VisibleRays = 0;
    for (const FVector& DestCm : SampleTargets)
    {
        FHitResult Hit;
        const bool bBlocked = World->LineTraceSingleByChannel(Hit, OriginCm, DestCm, ECC_Visibility, Params);
        if (!bBlocked || Hit.GetActor() == &Target)
        {
            ++VisibleRays;
        }
    }
    if (VisibleRays == 0) return ERMUCRadarSampleQuality::Miss;

    const double DistM = FVector::Dist(OriginCm, BaseLocCm) * 0.01;
    const FVector VelCm = Target.GetCommandOriginVelocity();
    const double SpeedMps = FVector2D(VelCm.X, VelCm.Y).Size() * 0.01;
    const double YawRate = FMath::Abs(Target.GetMeasuredYawRate());

    // Realistic recognition degradation: partial cover, far distance, high linear speed & gyro spin
    double VisibilityFrac = double(VisibleRays) / 4.0; // 0.25, 0.50, 0.75, 1.0
    double QualityScore = VisibilityFrac;
    if (DistM > 12.0) QualityScore -= FMath::Clamp((DistM - 12.0) / 26.0, 0.0, 0.45);
    if (SpeedMps > 1.5) QualityScore -= FMath::Clamp((SpeedMps - 1.5) / 5.0, 0.0, 0.35);
    if (YawRate > 3.5) QualityScore -= FMath::Clamp((YawRate - 3.5) / 11.0, 0.0, 0.32);
    QualityScore = FMath::Clamp(QualityScore, 0.05, 1.0);

    const double Draw = FMath::FRand();
    // Heavy partial occlusion (only 1/4 ray peeking) can never be Accurate and frequently drops
    if (VisibleRays == 1)
    {
        return Draw < (QualityScore * 0.85) ? ERMUCRadarSampleQuality::SemiAccurate : ERMUCRadarSampleQuality::Miss;
    }
    // High-confidence clear slow/near sight -> mostly Accurate; fast/far/spinning -> SemiAccurate or stochastic Miss
    const double AccurateProb = (VisibleRays >= 3) ? FMath::Clamp((QualityScore - 0.42) * 1.45, 0.0, 0.92) : 0.0;
    const double DetectProb = FMath::Clamp(QualityScore * 1.18, 0.18, 0.98);
    if (Draw < AccurateProb) return ERMUCRadarSampleQuality::Accurate;
    if (Draw < DetectProb) return ERMUCRadarSampleQuality::SemiAccurate;
    return ERMUCRadarSampleQuality::Miss;
}

void ARMUCGameReferee::StepRadarAutoCommander()
{
    for (const bool bTeamRed : { true, false })
    {
        if (bCommanderSeatActive && bTeamRed == bFriendlyRed) continue;
        if (bDartOnlyTestMode) continue;
        const int32 TIdx = bTeamRed ? 0 : 1;
        const auto& OwnRad = RadarRules.Teams[TIdx];
        const auto& OppRad = RadarRules.Teams[1 - TIdx];
        const FieldTeam EnemyTeam = bTeamRed ? FieldTeam::Blue : FieldTeam::Red;
        const FieldTeam OwnTeam = bTeamRed ? FieldTeam::Red : FieldTeam::Blue;

        // 1. Realistic AI EM Jammer tug-of-war:
        //    - When suppressed: AI attempts timed counter-decryption (11/14/17s, 75%/55%/40% success).
        //      If decryption fails (entering counter cooldown) or AI lags behind, AI ALSO steadily climbs
        //      its own JammerLevel (0->1->2->3) whenever JammerCooldown expires so it never stalls!
        //    - When not suppressed: AI proactively escalates Lv.1 -> Lv.2 -> Lv.3 across the match
        //      (whenever radar pressure builds or stage pacing reaches 25s / 70s / 120s) to drive full
        //      Stage 1 -> Stage 2 -> Stage 3 decryption duels for human commanders.
        if (RadarRules.IsRadarSuppressed(bTeamRed))
        {
            if (OwnRad.CounterCooldownSec <= 0.0)
            {
                RadarAiDecryptAccum[TIdx] += 1.0;
                const int32 OppStage = FMath::Clamp(OppRad.JammerLevel, 1, 3);
                const double RequiredSec = 8.0 + 3.0 * OppStage;
                if (RadarAiDecryptAccum[TIdx] >= RequiredSec)
                {
                    RadarAiDecryptAccum[TIdx] = 0.0;
                    const double SuccessProb = (OppStage == 1) ? 0.75 : (OppStage == 2 ? 0.55 : 0.40);
                    if (FMath::FRand() < SuccessProb)
                    {
                        RadarRules.ApplyCounterDecryptionSuccess(bTeamRed);
                        const TCHAR* SideCn = bTeamRed ? TEXT("红方雷达") : TEXT("蓝方雷达");
                        PushCombatBroadcast(bTeamRed ? 1 : -1, SideCn, FString::Printf(TEXT("破译 Lv.%d 干扰成功"), OppStage),
                            bTeamRed ? -1 : 1, TEXT("已反超压制敌方雷达"), 3.5);
                        if (bCommanderSeatActive)
                        {
                            PushBannerEvent(FString::Printf(TEXT("警告: %s 破译了你的干扰波  //  按 [J] 立即反破译!"), SideCn), 3.8);
                        }
                    }
                    else
                    {
                        RadarRules.ApplyCounterDecryptionFailure(bTeamRed);
                        // Fallback steady climb after a failed decryption so AI keeps applying pressure
                        if (OwnRad.JammerLevel < FRMUCRadarRules::MaxJammerLevel && OwnRad.JammerCooldownSec <= 0.0)
                        {
                            RequestRadarJammerUpgrade(bTeamRed);
                        }
                    }
                }
            }
            else
            {
                RadarAiDecryptAccum[TIdx] = 0.0;
                if (OwnRad.JammerLevel < FRMUCRadarRules::MaxJammerLevel && OwnRad.JammerCooldownSec <= 0.0)
                {
                    RequestRadarJammerUpgrade(bTeamRed);
                }
            }
        }
        else
        {
            RadarAiDecryptAccum[TIdx] = 0.0;
            if (OwnRad.JammerLevel < FRMUCRadarRules::MaxJammerLevel && OwnRad.JammerCooldownSec <= 0.0)
            {
                bool bRadarPressure = false;
                for (const FMatchRobotSlot& Slot : MatchRobots)
                {
                    if (Slot.State.Hp <= 0) continue;
                    if (Slot.Team == OwnTeam && RadarRules.EnemyMarkProgress(!bTeamRed, Slot.RobotNumber) >= 60.0)
                    {
                        bRadarPressure = true;
                        break;
                    }
                    if (Slot.Team == EnemyTeam && RadarRules.EnemyMarkProgress(bTeamRed, Slot.RobotNumber) >= 80.0)
                    {
                        bRadarPressure = true;
                        break;
                    }
                }
                const double EscalateAtSec = 25.0 + OwnRad.JammerLevel * 45.0;
                const double ForceAtSec = 45.0 + OwnRad.JammerLevel * 55.0;
                if ((bRadarPressure && MatchElapsedSeconds >= EscalateAtSec) ||
                    MatchElapsedSeconds >= ForceAtSec)
                {
                    RequestRadarJammerUpgrade(bTeamRed);
                }
            }
        }

        // 2. Double Vulnerability: trigger at combat peaks when enemy is marked and our radar is not suppressed
        if (OwnRad.DoubleVulnCharges > 0 && OwnRad.ActiveDoubleVulnSec <= 0.0 && !RadarRules.IsRadarSuppressed(bTeamRed))
        {
            int32 MarkedAliveEnemies = 0;
            bool bMarkedEnemyInCombat = false;
            for (const FMatchRobotSlot& Slot : MatchRobots)
            {
                if (Slot.Team != EnemyTeam || Slot.State.Hp <= 0) continue;
                if (RadarRules.IsEnemyMarkedOnMinimap(bTeamRed, Slot.RobotNumber))
                {
                    ++MarkedAliveEnemies;
                    if (!Slot.State.OwnLogistics.IsOutOfCombat(MatchElapsedSeconds))
                    {
                        bMarkedEnemyInCombat = true;
                    }
                }
            }
            if (MarkedAliveEnemies >= 2 || (MarkedAliveEnemies >= 1 && (bMarkedEnemyInCombat || StageRemainSeconds <= 75.0)))
            {
                RequestRadarDoubleVulnerability(bTeamRed);
            }
        }
    }
}

void ARMUCGameReferee::StepRadarSystem(double DeltaSeconds)
{
    if (DeltaSeconds <= 0.0) return;

    if (CommanderDecryptPuzzle.bActive)
    {
        HandleCommanderDecryptOutcome(CommanderDecryptPuzzle.Step(DeltaSeconds));
    }

    RadarScanAccum += DeltaSeconds;
    while (RadarScanAccum >= 0.5)
    {
        RadarScanAccum -= 0.5;
        for (const FMatchRobotSlot& Slot : MatchRobots)
        {
            const AVehicleRig* Vehicle = Slot.Vehicle.Get();
            if (!IsValid(Vehicle) || Slot.State.Hp <= 0) continue;
            const bool bSlotRed = (Slot.Team == FieldTeam::Red);
            const bool bAttackerRed = !bSlotRed;
            const ERMUCRadarSampleQuality EnemyQ = EvaluateRadarLosSample(bAttackerRed, *Vehicle);
            const bool bNewlyMarked = RadarRules.RecordSample(bAttackerRed, true, Slot.RobotNumber, EnemyQ);
            if (bNewlyMarked && (bAttackerRed == bFriendlyRed || bCommanderSeatActive))
            {
                const TCHAR* SideCn = bAttackerRed ? TEXT("红方雷达") : TEXT("蓝方雷达");
                PushCombatBroadcast(bAttackerRed ? 1 : -1, SideCn, TEXT("锁定标记 (+15% 易伤)"),
                    bSlotRed ? 1 : -1, Slot.DisplayName(), 3.0);
            }
            const ERMUCRadarSampleQuality FriendlyQ = EvaluateRadarLosSample(bSlotRed, *Vehicle);
            RadarRules.RecordSample(bSlotRed, false, Slot.RobotNumber, FriendlyQ);
        }
    }

    bool bRedEffective = false;
    bool bBlueEffective = false;
    for (const FMatchRobotSlot& Slot : MatchRobots)
    {
        if (Slot.State.Hp <= 0 || !IsValid(Slot.Vehicle.Get())) continue;
        const bool bSlotRed = (Slot.Team == FieldTeam::Red);
        if (RadarRules.EffectiveVulnerabilityOnRobot(bSlotRed, Slot.RobotNumber) > 0)
        {
            if (bSlotRed) bBlueEffective = true;
            else bRedEffective = true;
        }
    }
    RadarRules.Step(DeltaSeconds, bRedEffective, bBlueEffective);

    RadarAiAccum += DeltaSeconds;
    if (RadarAiAccum >= 1.0)
    {
        RadarAiAccum -= 1.0;
        StepRadarAutoCommander();
    }
}

void ARMUCGameReferee::StepAerialSystem(double DeltaSeconds)
{
    if (bDartOnlyTestMode || DeltaSeconds <= 0.0) return;
    if (!AerialVisuals.IsSpawned() && GetWorld())
    {
        AerialVisuals.Spawn(*GetWorld());
    }

    const auto& RedSite = FieldRules.Get(FieldTeam::Red);
    const auto& BlueSite = FieldRules.Get(FieldTeam::Blue);
    FRMUCAerialFieldTargets Targets;
    Targets.bRedOutpostAlive = RedSite.OutpostHp > 0;
    Targets.bBlueOutpostAlive = BlueSite.OutpostHp > 0;
    Targets.bRedBaseProtected = FieldRules.BaseProtected(FieldTeam::Red);
    Targets.bBlueBaseProtected = FieldRules.BaseProtected(FieldTeam::Blue);
    Targets.bRedBaseAlive = RedSite.BaseHp > 0;
    Targets.bBlueBaseAlive = BlueSite.BaseHp > 0;

    std::array<FRMUCAerialImpactEvent, 8> Impacts{};
    int32 ImpactCount = 0;
    std::array<FRMUCAerialPenaltyEvent, 8> Penalties{};
    int32 PenaltyCount = 0;

    AerialRules.Step(DeltaSeconds, GameProgress == ERMUCGameProgress::Running, Targets,
        Impacts, ImpactCount, Penalties, PenaltyCount);

    for (int32 K = 0; K < ImpactCount; ++K)
    {
        const FRMUCAerialImpactEvent& Ev = Impacts[K];
        const int32 Applied = ApplyFieldStructureHit(!Ev.bAttackerRed, Ev.bHitOutpost, Ev.bAttackerRed, Ev.RawDamage, false);
        if (Applied > 0)
        {
            const FString DroneTag = FString::Printf(TEXT("%s空中 #%d"),
                Ev.bAttackerRed ? TEXT("红方") : TEXT("蓝方"), Ev.DroneIndex + 1);
            const FString TargetTag = FString::Printf(TEXT("%s%s"),
                Ev.bAttackerRed ? TEXT("蓝方") : TEXT("红方"),
                Ev.bHitOutpost ? TEXT("前哨站中部装甲") : TEXT("基地装甲模块"));
            PushCombatBroadcast(Ev.bAttackerRed ? 1 : -1, DroneTag,
                FString::Printf(TEXT("俯冲冲击 (-%d)"), Applied),
                Ev.bAttackerRed ? -1 : 1, TargetTag, 3.5);
        }
    }

    for (int32 K = 0; K < PenaltyCount; ++K)
    {
        const FRMUCAerialPenaltyEvent& P = Penalties[K];
        const FString DroneTag = FString::Printf(TEXT("%s空中 #%d"),
            P.bTeamRed ? TEXT("红方") : TEXT("蓝方"), P.DroneIndex + 1);
        PushCombatBroadcast(P.bTeamRed ? 1 : -1, DroneTag,
            P.bIsR48OutOfBounds ? TEXT("R48 越界红牌停飞") : TEXT("R49 坠毁停飞"),
            0, TEXT("本场禁飞"), 4.0);
    }

    AerialVisuals.Sync(AerialRules, MatchElapsedSeconds);
}

FString ARMUCGameReferee::CompactStatusText() const
{
    const int32 Mins = HudClockSeconds() / 60;
    const int32 Secs = HudClockSeconds() % 60;
    return FString::Printf(
        TEXT("RMUC2027 %s %02d:%02d | %s%d HP %d/%d | Ammo %d | Heat %.0f/%.0f | Pwr %.0fW Buf %.0fJ"),
        *ProgressName(GameProgress), Mins, Secs,
        bFriendlyRed ? TEXT("RED") : TEXT("BLUE"), PrimaryRobotNumber,
        GetOwnHp(), GetOwnMaxHp(), Own().ProjectileAllowance17mm, Own().BarrelHeat, GetOwnHeatLimit(),
        Own().ChassisPowerW, Own().ChassisBufferEnergyJ);
}

namespace RmUi
{
FORCEINLINE FLinearColor Srgb(uint8 R, uint8 G, uint8 B, uint8 A = 255)
{
    return FLinearColor::FromSRGBColor(FColor(R, G, B, A));
}

void DrawConvexPoly(UCanvas* Canvas, const TArray<FVector2D>& Pts, const FLinearColor& Color)
{
    if (!Canvas || Pts.Num() < 3) return;
    TArray<FCanvasUVTri> Tris;
    Tris.Reserve(Pts.Num() - 2);
    for (int32 I = 1; I + 1 < Pts.Num(); ++I)
    {
        FCanvasUVTri Tri;
        Tri.V0_Pos = Pts[0];     Tri.V0_UV = FVector2D(0, 0); Tri.V0_Color = Color;
        Tri.V1_Pos = Pts[I];     Tri.V1_UV = FVector2D(1, 0); Tri.V1_Color = Color;
        Tri.V2_Pos = Pts[I + 1]; Tri.V2_UV = FVector2D(1, 1); Tri.V2_Color = Color;
        Tris.Add(Tri);
    }
    FCanvasTriangleItem Item(Tris, GWhiteTexture);
    Item.SetColor(Color);
    Item.BlendMode = SE_BLEND_Translucent;
    Canvas->DrawItem(Item);
}

void DrawQuad(UCanvas* Canvas, const FVector2D& TL, const FVector2D& TR, const FVector2D& BR, const FVector2D& BL, const FLinearColor& Color)
{
    TArray<FVector2D> Pts = { TL, TR, BR, BL };
    DrawConvexPoly(Canvas, Pts, Color);
}

// Smooth horizontal gradient across any slanted quadrilateral (16 strips, rock-solid on UE5 Canvas)
void DrawGradientQuad(UCanvas* Canvas, const FVector2D& TL, const FVector2D& TR, const FVector2D& BR, const FVector2D& BL,
    const FLinearColor& LeftCol, const FLinearColor& RightCol, int32 Strips = 16)
{
    if (!Canvas || Strips < 1) return;
    for (int32 I = 0; I < Strips; ++I)
    {
        const float T0 = float(I) / float(Strips);
        const float T1 = float(I + 1) / float(Strips);
        const FLinearColor C = FMath::Lerp(LeftCol, RightCol, 0.5f * (T0 + T1));
        DrawQuad(Canvas,
            FMath::Lerp(TL, TR, T0), FMath::Lerp(TL, TR, T1),
            FMath::Lerp(BL, BR, T1), FMath::Lerp(BL, BR, T0), C);
    }
}

void DrawPolyOutline(AHUD* Hud, const TArray<FVector2D>& Pts, const FLinearColor& Color, float Thickness, bool bClose = true)
{
    if (!Hud || Pts.Num() < 2) return;
    const int32 Count = bClose ? Pts.Num() : Pts.Num() - 1;
    for (int32 I = 0; I < Count; ++I)
    {
        const FVector2D& A = Pts[I];
        const FVector2D& B = Pts[(I + 1) % Pts.Num()];
        Hud->DrawLine(A.X, A.Y, B.X, B.Y, Color, Thickness);
    }
}

void DrawCircleFilled(UCanvas* Canvas, const FVector2D& Center, float Radius, const FLinearColor& Color, int32 Segs = 32)
{
    if (!Canvas || Radius <= 0.5f) return;
    TArray<FVector2D> Pts;
    Pts.Reserve(Segs);
    for (int32 I = 0; I < Segs; ++I)
    {
        const float Ang = 2.0f * PI * float(I) / float(Segs);
        Pts.Add(Center + FVector2D(FMath::Cos(Ang) * Radius, FMath::Sin(Ang) * Radius));
    }
    DrawConvexPoly(Canvas, Pts, Color);
}

void DrawArcLine(AHUD* Hud, const FVector2D& Center, float Radius, float DegStart, float DegEnd,
    const FLinearColor& Color, float Thickness, int32 Segs = 36)
{
    if (!Hud || Radius <= 0.5f) return;
    FVector2D Prev = FVector2D::ZeroVector;
    for (int32 I = 0; I <= Segs; ++I)
    {
        const float Ang = FMath::DegreesToRadians(FMath::Lerp(DegStart, DegEnd, float(I) / float(Segs)));
        const FVector2D P = Center + FVector2D(FMath::Cos(Ang) * Radius, FMath::Sin(Ang) * Radius);
        if (I > 0) Hud->DrawLine(Prev.X, Prev.Y, P.X, P.Y, Color, Thickness);
        Prev = P;
    }
}

void DrawVerticalGradientRect(UCanvas* Canvas, float X, float Y, float W, float H,
    const FLinearColor& TopCol, const FLinearColor& BotCol, int32 Strips = 14)
{
    for (int32 I = 0; I < Strips; ++I)
    {
        const float T0 = float(I) / float(Strips);
        const float T1 = float(I + 1) / float(Strips);
        const FLinearColor C = FMath::Lerp(TopCol, BotCol, 0.5f * (T0 + T1));
        const float Y0 = Y + H * T0;
        const float Y1 = Y + H * T1;
        DrawQuad(Canvas, FVector2D(X, Y0), FVector2D(X + W, Y0), FVector2D(X + W, Y1), FVector2D(X, Y1), C);
    }
}

void DrawShadowText(AHUD* Hud, const FString& Text, const FLinearColor& Color, float X, float Y, UFont* Font, float Scale)
{
    if (!Hud || !Font) return;
    Hud->DrawText(Text, Srgb(8, 10, 14, 210), X + 1.2f, Y + 1.2f, Font, Scale);
    Hud->DrawText(Text, Color, X, Y, Font, Scale);
}

void DrawArcBand(UCanvas* Canvas, const FVector2D& Center, float InnerR, float OuterR, float DegStart, float DegEnd,
    const FLinearColor& ColStart, const FLinearColor& ColEnd, int32 Segs = 32)
{
    if (!Canvas || OuterR <= InnerR || FMath::IsNearlyEqual(DegStart, DegEnd)) return;
    for (int32 I = 0; I < Segs; ++I)
    {
        const float T0 = float(I) / float(Segs);
        const float T1 = float(I + 1) / float(Segs);
        const float A0 = FMath::DegreesToRadians(FMath::Lerp(DegStart, DegEnd, T0));
        const float A1 = FMath::DegreesToRadians(FMath::Lerp(DegStart, DegEnd, T1));
        const FVector2D D0(FMath::Cos(A0), FMath::Sin(A0));
        const FVector2D D1(FMath::Cos(A1), FMath::Sin(A1));
        DrawQuad(Canvas, Center + D0 * OuterR, Center + D1 * OuterR, Center + D1 * InnerR, Center + D0 * InnerR,
            FMath::Lerp(ColStart, ColEnd, 0.5f * (T0 + T1)));
    }
}

void DrawCenteredText(AHUD* Hud, const FString& Text, const FLinearColor& Color, float CX, float CY, UFont* Font, float Scale)
{
    if (!Hud || !Font) return;
    float TW = 0.0f, TH = 0.0f;
    Hud->GetTextSize(Text, TW, TH, Font, Scale);
    DrawShadowText(Hud, Text, Color, CX - TW * 0.5f, CY - TH * 0.5f, Font, Scale);
}

void DrawRightText(AHUD* Hud, const FString& Text, const FLinearColor& Color, float RightX, float TopY, UFont* Font, float Scale)
{
    if (!Hud || !Font) return;
    float TW = 0.0f, TH = 0.0f;
    Hud->GetTextSize(Text, TW, TH, Font, Scale);
    DrawShadowText(Hud, Text, Color, RightX - TW, TopY, Font, Scale);
}

// Iconic RoboMaster "R" emblem inside team circles (clean geometric strokes)
void DrawRmEmblemR(UCanvas* Canvas, AHUD* Hud, const FVector2D& C, float R, const FLinearColor& CircleCol, const FLinearColor& RingCol)
{
    DrawCircleFilled(Canvas, C, R + 2.5f, Srgb(12, 16, 22, 180), 32);
    DrawCircleFilled(Canvas, C, R, CircleCol, 32);
    DrawArcLine(Hud, C, R, 0.0f, 360.0f, RingCol, 1.8f, 36);
    const float S = R * 0.52f;
    const FLinearColor WCol = Srgb(255, 255, 255, 248);
    // Slanted RoboMaster "R" bars
    DrawQuad(Canvas, C + FVector2D(-0.55f * S, -0.75f * S), C + FVector2D(0.55f * S, -0.75f * S),
        C + FVector2D(0.35f * S, -0.35f * S), C + FVector2D(-0.65f * S, -0.35f * S), WCol);
    DrawQuad(Canvas, C + FVector2D(-0.62f * S, -0.75f * S), C + FVector2D(-0.24f * S, -0.75f * S),
        C + FVector2D(-0.52f * S, 0.78f * S), C + FVector2D(-0.88f * S, 0.78f * S), WCol);
    DrawQuad(Canvas, C + FVector2D(0.18f * S, -0.75f * S), C + FVector2D(0.62f * S, -0.75f * S),
        C + FVector2D(0.50f * S, 0.08f * S), C + FVector2D(0.08f * S, 0.08f * S), WCol);
    DrawQuad(Canvas, C + FVector2D(-0.35f * S, -0.15f * S), C + FVector2D(0.45f * S, -0.15f * S),
        C + FVector2D(0.32f * S, 0.16f * S), C + FVector2D(-0.42f * S, 0.16f * S), WCol);
    DrawQuad(Canvas, C + FVector2D(-0.08f * S, 0.05f * S), C + FVector2D(0.30f * S, 0.05f * S),
        C + FVector2D(0.72f * S, 0.78f * S), C + FVector2D(0.30f * S, 0.78f * S), WCol);
}

// Official RoboMaster slanted robot slot card (\ for Red leaning inward, / for Blue leaning inward)
void DrawSlantedRobotCard(UCanvas* Canvas, AHUD* Hud, UFont* Font, float X, float Y, float W, float H,
    const TCHAR* NumStr, const TCHAR* RoleStr, int32 Hp, int32 MaxHp, bool bIsRed, bool bHighlight, float S)
{
    const float Skew = 13.0f * S;
    const bool bAlive = Hp > 0;
    // Red (\): top-left is further left, bottom shifts RIGHT toward center
    // Blue (/): top-left shifts RIGHT, bottom-left is further left toward center
    const FVector2D TL = bIsRed ? FVector2D(X, Y)               : FVector2D(X + Skew, Y);
    const FVector2D TR = bIsRed ? FVector2D(X + W, Y)           : FVector2D(X + W + Skew, Y);
    const FVector2D BR = bIsRed ? FVector2D(X + W + Skew, Y + H): FVector2D(X + W, Y + H);
    const FVector2D BL = bIsRed ? FVector2D(X + Skew, Y + H)    : FVector2D(X, Y + H);

    const FLinearColor CardBg = bHighlight
        ? Srgb(38, 46, 58, 224)
        : (bAlive ? Srgb(24, 28, 36, 198) : Srgb(14, 16, 20, 145));
    DrawQuad(Canvas, TL, TR, BR, BL, CardBg);
    DrawPolyOutline(Hud, { TL, TR, BR, BL },
        bHighlight ? Srgb(250, 212, 92, 240) : Srgb(120, 134, 152, 135), bHighlight ? 1.8f : 1.0f);

    // Stylized miniature mech silhouette inside card (turret + chassis blocks)
    const FVector2D Mid = (TL + TR + BR + BL) * 0.25f;
    const FLinearColor MechCol = bAlive ? Srgb(198, 210, 225, 115) : Srgb(80, 84, 90, 85);
    DrawQuad(Canvas, Mid + FVector2D(-14 * S, -2 * S), Mid + FVector2D(14 * S, -2 * S),
        Mid + FVector2D(16 * S, 6 * S), Mid + FVector2D(-16 * S, 6 * S), MechCol);
    DrawQuad(Canvas, Mid + FVector2D(-8 * S, -10 * S), Mid + FVector2D(8 * S, -10 * S),
        Mid + FVector2D(10 * S, -2 * S), Mid + FVector2D(-10 * S, -2 * S), MechCol * FLinearColor(1.1f, 1.1f, 1.1f, 1.2f));
    DrawCenteredText(Hud, RoleStr, bAlive ? Srgb(232, 240, 248, 240) : Srgb(112, 118, 125, 175),
        Mid.X, Mid.Y - 3.5f * S, Font, 0.78f * S);

    // Glowing slanted bottom HP underline bar (signature official RMUC style)
    const float BarH = 5.5f * S;
    const float Pct = FMath::Clamp(float(Hp) / float(FMath::Max(1, MaxHp)), 0.0f, 1.0f);
    const FVector2D BTL = FMath::Lerp(TL, BL, 1.0f - BarH / H);
    const FVector2D BTR = FMath::Lerp(TR, BR, 1.0f - BarH / H);
    DrawQuad(Canvas, BTL, BTR, BR, BL, Srgb(16, 18, 24, 230));
    if (Pct > 0.005f)
    {
        const FLinearColor ColA = bIsRed ? Srgb(236, 36, 36, 250) : Srgb(22, 128, 248, 250);
        const FLinearColor ColB = bIsRed ? Srgb(255, 114, 48, 250) : Srgb(62, 226, 255, 250);
        if (bIsRed)
        {
            DrawGradientQuad(Canvas, FMath::Lerp(BTR, BTL, Pct), BTR, BR, FMath::Lerp(BR, BL, Pct), ColA, ColB, 8);
        }
        else
        {
            DrawGradientQuad(Canvas, BTL, FMath::Lerp(BTL, BTR, Pct), FMath::Lerp(BL, BR, Pct), BL, ColA, ColB, 8);
        }
    }

    // Crisp corner robot number cleanly OUTSIDE the slanted card (no overlap!)
    const float NumX = bIsRed ? (BL.X - 11.0f * S) : (BR.X + 11.0f * S);
    DrawCenteredText(Hud, NumStr, bAlive ? Srgb(255, 255, 255, 255) : Srgb(120, 125, 130, 190),
        NumX, BL.Y - 7.5f * S, Font, 1.22f * S);
}
// Crisp DIN/Bahnschrift Bold dynamic numeral renderer backed by digits_atlas.png (16 cells of 64x128)
// Align: -1 = Left, 0 = Center, +1 = Right
void DrawDinText(AHUD* Hud, UTexture2D* Atlas, const FString& Text, float AnchorX, float CenterY,
    float HeightPx, int32 Align = 0, const FLinearColor& Tint = FLinearColor::White)
{
    if (!Hud || !Atlas || Text.IsEmpty()) return;
    static const TCHAR* GlyphOrder = TEXT("0123456789:/.WJ-");
    auto GlyphAdvance = [HeightPx](TCHAR Ch) -> float
    {
        if (Ch == TEXT(' ')) return HeightPx * 0.30f;
        if (Ch == TEXT(':') || Ch == TEXT('.')) return HeightPx * 0.28f;
        if (Ch == TEXT('/') || Ch == TEXT('-')) return HeightPx * 0.42f;
        if (Ch == TEXT('W')) return HeightPx * 0.68f;
        if (Ch == TEXT('1')) return HeightPx * 0.44f;
        return HeightPx * 0.54f;
    };
    float TotalW = 0.0f;
    for (int32 I = 0; I < Text.Len(); ++I) TotalW += GlyphAdvance(Text[I]);

    float CurX = AnchorX;
    if (Align == 0) CurX -= TotalW * 0.5f;
    else if (Align > 0) CurX -= TotalW;

    const float CellDrawW = HeightPx * 0.56f;
    const float CellDrawH = HeightPx * 1.12f;
    const float DrawY = CenterY - CellDrawH * 0.5f;
    constexpr float Inv16 = 1.0f / 16.0f;

    for (int32 I = 0; I < Text.Len(); ++I)
    {
        const TCHAR Ch = Text[I];
        const float Adv = GlyphAdvance(Ch);
        int32 Idx = -1;
        for (int32 K = 0; K < 16; ++K)
        {
            if (GlyphOrder[K] == Ch) { Idx = K; break; }
        }
        if (Idx >= 0)
        {
            const float DrawX = CurX + (Adv - CellDrawW) * 0.5f;
            Hud->DrawTexture(Atlas, DrawX, DrawY, CellDrawW, CellDrawH,
                float(Idx) * Inv16, 0.0f, Inv16, 1.0f, Tint, BLEND_Translucent);
        }
        CurX += Adv;
    }
}
} // namespace RmUi

namespace
{
FBox2D DartBlackoutMapBounds(const FVector2D& Viewport)
{
    constexpr double Aspect = 1120. / 640.;
    const double Width = FMath::Min(Viewport.X * .84, Viewport.Y * .68 * Aspect);
    const FVector2D Extent(Width, Width / Aspect);
    const FVector2D Origin = (Viewport - Extent) * .5 + FVector2D(0., Viewport.Y * .075);
    return FBox2D(Origin, Origin + Extent);
}
}

double ARMUCGameReferee::GetOwnDartBlackoutRemaining() const
{
    return (bFriendlyRed ? BlueDart : RedDart).OpponentBlackoutRemaining();
}

bool ARMUCGameReferee::DartBlackoutMapScreenToWorld(
    const FVector2D& ViewportPixels, const FVector2D& Pixel, FVector2D& OutRos) const
{
    if (GetOwnDartBlackoutRemaining() <= 0. || ViewportPixels.ContainsNaN() || Pixel.ContainsNaN() ||
        ViewportPixels.X <= 0. || ViewportPixels.Y <= 0.) return false;
    const FBox2D Map = DartBlackoutMapBounds(ViewportPixels);
    const FVector2D Size = Map.GetSize();
    const FVector2D Pad(Size.X * 24. / 1120., Size.Y * 20. / 640.);
    const FVector2D MapPixel = Pixel - Map.Min - Pad;
    const FVector2D Content = Size - 2. * Pad;
    if (MapPixel.X < 0. || MapPixel.Y < 0. || MapPixel.X > Content.X || MapPixel.Y > Content.Y) return false;
    OutRos = FVector2D(14. - 28. * MapPixel.X / Content.X, 8. - 16. * MapPixel.Y / Content.Y);
    return true;
}

bool ARMUCGameReferee::DrawDartBlackout(AHUD* Hud, UCanvas* Canvas) const
{
    const double Remaining = GetOwnDartBlackoutRemaining();
    if (Remaining <= 0. || !Hud || !Canvas) return false;
    // Unified Rhine Lab blackout for Commander, Infantry & Sentry:
    // keep Rhine Lab UI visible, paint retro TV snow behind it, mark minimap offline & hide robot HP.
    // Off-field Radar High Stand ([4]) simulates an independent physical radar station camera, so it is NOT snowed out.
    if (bUseRhineLab3DHud || bCommanderSeatActive || bDartOnlyTestMode)
    {
        const bool bIndependentRadarStand = bCommanderSeatActive && CommanderCameraLabel.Contains(TEXT("雷达高台"));
        if (!bIndependentRadarStand)
        {
            DrawDartBlackoutSnow(Hud, Canvas, Remaining);
        }
        return false;
    }
    if (Rhine3DHud.IsValid()) Rhine3DHud->SetEnabled(GetWorld(), false);
    const FVector2D Viewport(Canvas->SizeX, Canvas->SizeY);
    const FBox2D Map = DartBlackoutMapBounds(Viewport);
    const FVector2D Size = Map.GetSize();
    Hud->DrawRect(RmUi::Srgb(12, 17, 27, 255), 0., 0., Viewport.X, Viewport.Y);
    DrawTacticalMinimap(Hud, Canvas, Map.Min.X, Map.Min.Y, Size.X, Size.Y, false);
    UFont* Font = GEngine ? GEngine->GetMediumFont() : nullptr;
    RmUi::DrawCenteredText(Hud, FString::Printf(TEXT("DART BLACKOUT   %.1fs"), Remaining),
        RmUi::Srgb(231, 238, 249, 255), Viewport.X * .5, Viewport.Y * .041, Font, 1.25f);
    RmUi::DrawCenteredText(Hud, TEXT("LMB  MOVE  /  3s BETWEEN COMMANDS     ESC  CANCEL"),
        RmUi::Srgb(175, 201, 224, 255), Viewport.X * .5, Viewport.Y * .95, Font, .95f);
    return true;
}

void ARMUCGameReferee::DrawTacticalMinimap(AHUD* Hud, UCanvas* Canvas, float X, float Y,
    float W, float H, bool bShowRobotPositions) const
{
    using namespace RmUi;
    UFont* Font = GEngine ? GEngine->GetSmallFont() : nullptr;
    const float S = W / 380.0f;

    // Exact coordinate projection matching generate_rmuc2026_ui.py (pad_x=24/1120, pad_y=20/640)
    const float PadX = W * (24.0f / 1120.0f);
    const float PadY = H * (20.0f / 640.0f);
    const float InnerW = W - 2.0f * PadX;
    const float InnerH = H - 2.0f * PadY;
    auto ToMini = [&](double RosX, double RosY) -> FVector2D
    {
        const float U = FMath::Clamp(float((14.0 - RosX) / 28.0), 0.0f, 1.0f);
        const float V = FMath::Clamp(float((8.0 - RosY) / 16.0), 0.0f, 1.0f);
        return FVector2D(X + PadX + U * InnerW, Y + PadY + V * InnerH);
    };

    if (TexMinimap)
    {
        Hud->DrawTexture(TexMinimap, X, Y, W, H, 0.0f, 0.0f, 1.0f, 1.0f, FLinearColor::White, BLEND_Translucent);
    }
    else
    {
        DrawQuad(Canvas, FVector2D(X, Y), FVector2D(X + W, Y), FVector2D(X + W, Y + H), FVector2D(X, Y + H), Srgb(24, 30, 38, 224));
        DrawPolyOutline(Hud, { FVector2D(X, Y), FVector2D(X + W, Y), FVector2D(X + W, Y + H), FVector2D(X, Y + H) },
            Srgb(122, 138, 156, 210), 1.6f);
    }

    const auto TeamColor = [](FieldTeam Team, uint8 Alpha = 255)
    {
        return Team == FieldTeam::Red ? RmUi::Srgb(255, 91, 82, Alpha) : RmUi::Srgb(82, 177, 255, Alpha);
    };
    const auto TeamName = [](FieldTeam Team) { return Team == FieldTeam::Red ? TEXT("RED") : TEXT("BLUE"); };
    for (const FieldTeam Site : FRMUCFieldRules::Teams)
    {
        const unsigned Index = FRMUCFieldRules::Index(Site);
        const auto& Post = FieldRules.Get(Site);
        const auto& Control = Post.OutpostControl;
        const auto ZoneSide = Site == FieldTeam::Red ? ERMUCFieldZoneSide::Red : ERMUCFieldZoneSide::Blue;
        const FLinearColor OwnerColor = Post.OutpostHp > 0 ? TeamColor(Post.OutpostOwner) : Srgb(172, 181, 192, 255);
        const FLinearColor ControllerColor = TeamColor(Control.Controller);
        for (const auto Kind : {ERMUCFieldZoneKind::Outpost, ERMUCFieldZoneKind::CentralHighland})
        {
            const auto* Zone = FieldZones.Find(Kind, ZoneSide);
            if (!Zone) continue;
            TArray<FVector2D> Outline;
            Outline.Reserve(Zone->OuterM.Num());
            for (const FVector2D& Point : Zone->OuterM) Outline.Add(ToMini(Point.X, Point.Y));
            DrawPolyOutline(Hud, Outline, TeamColor(Site, Kind == ERMUCFieldZoneKind::Outpost ? 230 : 148), 1.2f * S);
            if (Kind == ERMUCFieldZoneKind::Outpost)
            {
                const FVector2D Marker = ToMini(Zone->ReferenceM.X, Zone->ReferenceM.Y);
                DrawCircleFilled(Canvas, Marker, 6.4f * S, OwnerColor, 16);
                DrawCircleFilled(Canvas, Marker, 4.2f * S, ControllerColor, 16);
            }
        }

        const float RowY = Y - (46.0f - 22.0f * Index) * S;
        const FVector2D A(X, RowY), B(X + W, RowY + 20.0f * S);
        DrawQuad(Canvas, A, FVector2D(B.X, A.Y), B, FVector2D(A.X, B.Y), Srgb(15, 23, 36, 225));
        const FString Phase = FString(OutpostControlPhase(Site)).ToUpper();
        const FString Tower = Post.OutpostHp > 0
            ? FString::Printf(TEXT("%c POST  %s %d HP"), TeamName(Site)[0], TeamName(Post.OutpostOwner), Post.OutpostHp)
            : FString::Printf(TEXT("%c POST  DESTROYED"), TeamName(Site)[0]);
        const bool bShowProgress = GameProgress == ERMUCGameProgress::Running &&
            (Phase == TEXT("CAPTURING") || Phase == TEXT("RETURNING") || Phase == TEXT("DECAYING") ||
                (Phase == TEXT("CONTESTED") && Control.TransitionSeconds > 0.0));
        const FieldTeam Challenger = FRMUCFieldRules::Other(Control.Controller);
        const bool bShowChallenger = Phase == TEXT("CAPTURING") || Phase == TEXT("RETURNING") || Phase == TEXT("DECAYING");
        const FieldTeam DisplayTeam = bShowChallenger ? Challenger : Control.Controller;
        FString Label = Phase == TEXT("CONTESTED") || Phase == TEXT("UNAVAILABLE")
            ? Phase : FString::Printf(TEXT("%s %s"), TeamName(DisplayTeam), *Phase);
        const double Required = FRMUCFieldRules::ControlTransitionSeconds;
        if (bShowProgress) Label += FString::Printf(TEXT("  %.1f/%.0fs"), Control.TransitionSeconds, Required);
        DrawShadowText(Hud, Tower, OwnerColor, X + 7.0f * S, RowY + 2.0f * S, Font, .80f * S);
        DrawShadowText(Hud, Label, TeamColor(DisplayTeam), X + 167.0f * S, RowY + 2.0f * S, Font, .80f * S);
        if (bShowProgress && Control.TransitionSeconds > 0.0)
        {
            Hud->DrawLine(X, B.Y - S, X + W * FMath::Clamp(Control.TransitionSeconds / Required, 0., 1.),
                B.Y - S, TeamColor(Challenger), 2.0f * S);
        }
    }

    if (!bShowRobotPositions) return;
    // Live Central Highland occupied glow pulse on minimap
    if (Own().bRfidCentralHighland)
    {
        const FVector2D C = ToMini(0.0, 0.0);
        DrawArcLine(Hud, C, 24.0f * S, 0, 360, Srgb(82, 255, 165, 220), 2.0f * S, 24);
    }

    // Live circular numbered markers for spawned robots (Infantry/Sentry HUD hides unmarked enemies until radar marks P >= 100)
    const FieldTeam OwnTeamForMap = FriendlyTeam();
    for (int32 Idx = MatchRobots.Num() - 1; Idx >= 0; --Idx)
    {
        const FMatchRobotSlot& Slot = MatchRobots[Idx];
        const AVehicleRig* Vehicle = Slot.Vehicle.Get();
        if (!IsValid(Vehicle)) continue;
        const bool bEnemyRadarMarked = (Slot.Team != OwnTeamForMap) &&
            RadarRules.IsEnemyMarkedOnMinimap(bFriendlyRed, Slot.RobotNumber);
        if (!bCommanderSeatActive && !bDartOnlyTestMode && Slot.Team != OwnTeamForMap && !bEnemyRadarMarked) continue;
        const bool bIsSelf = (Idx == 0);
        const bool bIsRed = (Slot.Team == FieldTeam::Red);
        const FVector Pos = UeCmToRosMeters(Vehicle->GetActorLocation());
        const FVector2D P = ToMini(Pos.X, Pos.Y);
        const FString NumStr = FString::FromInt(Slot.RobotNumber);

        if (bIsSelf)
        {
            FVector GimbalFwd = Vehicle->GetActorForwardVector();
            if (USceneCaptureComponent2D* const* AimCam = Vehicle->GetCameras().Find(TEXT("aim_camera")); AimCam && *AimCam)
            {
                GimbalFwd = (*AimCam)->GetForwardVector();
            }
            else if (!Vehicle->GetCameras().IsEmpty())
            {
                if (USceneCaptureComponent2D* FirstCam = Vehicle->GetCameras().CreateConstIterator()->Value)
                {
                    GimbalFwd = FirstCam->GetForwardVector();
                }
            }
            const FVector2D Dir = FVector2D(float(-GimbalFwd.X), float(GimbalFwd.Y)).GetSafeNormal();
            const FVector2D Perp(-Dir.Y, Dir.X);
            DrawConvexPoly(Canvas, { P, P + (Dir * 30.0f + Perp * 14.0f) * S, P + (Dir * 30.0f - Perp * 14.0f) * S },
                Srgb(120, 238, 255, 78));
            const FLinearColor OCol = bIsRed ? Srgb(242, 46, 40, 252) : Srgb(24, 148, 255, 252);
            DrawCircleFilled(Canvas, P, 11.0f * S, Srgb(12, 16, 22, 215), 24);
            DrawCircleFilled(Canvas, P, 9.2f * S, OCol, 24);
            DrawArcLine(Hud, P, 11.2f * S, 0, 360, Srgb(255, 232, 112, 245), 1.8f * S, 24);
            if (TexDigitsAtlas) DrawDinText(Hud, TexDigitsAtlas, NumStr, P.X, P.Y, 12.5f * S, 0);
            else DrawCenteredText(Hud, NumStr, Srgb(255, 255, 255, 255), P.X, P.Y, Font, 0.90f * S);
        }
        else
        {
            const uint8 Alpha = Slot.State.Hp > 0 ? 248 : 110;
            const FLinearColor Col = bIsRed ? Srgb(238, 48, 42, Alpha) : Srgb(28, 148, 255, Alpha);
            DrawCircleFilled(Canvas, P, 9.5f * S, Srgb(12, 16, 22, 210), 20);
            DrawCircleFilled(Canvas, P, 8.2f * S, Col, 20);
            DrawArcLine(Hud, P, 8.2f * S, 0, 360, Srgb(255, 255, 255, Alpha), 1.4f * S, 20);
            if (TexDigitsAtlas) DrawDinText(Hud, TexDigitsAtlas, NumStr, P.X, P.Y, 11.5f * S, 0);
            else DrawCenteredText(Hud, NumStr, Srgb(255, 255, 255, 255), P.X, P.Y, Font, 0.85f * S);
        }
    }
}

void ARMUCGameReferee::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    ClearDartFlights();
    AerialVisuals.Destroy();
    RuneClientBridge.Reset();
    if (Rhine3DHud.IsValid())
    {
        Rhine3DHud->Destroy(GetWorld());
        Rhine3DHud.Reset();
    }
    Super::EndPlay(EndPlayReason);
}

namespace RmUi
{
struct FClientRuneStatus
{
    FString Text;
    bool bAvailable = false;
};

FClientRuneStatus ClientRuneStatus(const FRMUCRuneRules& Rules, ERMUCGameProgress MatchPhase,
    double Elapsed, bool bRed, bool bAlive, bool bAssetsReady)
{
    using Phase = FRMUCRuneRules::Phase;
    const bool bRunning = MatchPhase == ERMUCGameProgress::Running;
    const int32 Chances = bRunning ? Rules.Available(bRed) : 0;
    const auto& Rune = Rules.Get(bRed);
    const TCHAR* Attempt = Rune.bBig ? TEXT("LARGE") : TEXT("SMALL");
    FString Status;
    bool bAvailable = false;
    if (!bRunning)
    {
        Status = MatchPhase == ERMUCGameProgress::GameOver ? TEXT("MATCH COMPLETE") : TEXT("WAITING FOR MATCH");
    }
    else if (!bAssetsReady)
    {
        Status = TEXT("FIELD DEVICE UNAVAILABLE");
    }
    else if (Rune.State == Phase::Activating)
    {
        Status = FString::Printf(TEXT("%s WINDOW  %d/5  %ds"), Attempt, Rune.Groups,
            FMath::CeilToInt(FMath::Max(0., Rune.AttemptUntil - Elapsed)));
    }
    else if (Rune.State == Phase::Failed)
    {
        Status = TEXT("FAILED GROUP  /  RESETTING");
    }
    else if (Rune.State == Phase::Activated)
    {
        Status = FString::Printf(TEXT("%s BUFF  %ds"), Attempt,
            FMath::CeilToInt(FMath::Max(0., Rune.BuffUntil - Elapsed)));
    }
    else if (!bAlive)
    {
        Status = TEXT("S7 INACTIVE");
    }
    else
    {
        bAvailable = Chances > 0;
        Status = bAvailable ? TEXT("READY") : TEXT("NO CHANCES LEFT IN PHASE");
    }
    return { FString::Printf(TEXT("%s PHASE  |  CHANCES %d  |  %s"),
        Elapsed >= 180. ? TEXT("LARGE") : TEXT("SMALL"), Chances, *Status), bAvailable };
}
} // namespace RmUi

void ARMUCGameReferee::DrawMatchHud(AHUD* Hud, UCanvas* Canvas, double GyroRadS, bool bManualAimLocked) const
{
    using namespace RmUi;
    if (!Hud || !Canvas) return;

    // F11 runtime toggle (or test console button) between Rhine Lab 3D Transparent HUD & Official RMUC 2026 UI
    if (APlayerController* PC = GetWorld() ? GetWorld()->GetFirstPlayerController() : nullptr)
    {
        const bool bF11 = PC->IsInputKeyDown(EKeys::F11);
        if (bF11 && !bPrevF11Down)
        {
            bUseRhineLab3DHud = !bUseRhineLab3DHud;
        }
        bPrevF11Down = bF11;
    }
    if (Rhine3DHud.IsValid() && Rhine3DHud->ConsumeUiSwitchRequest())
    {
        bUseRhineLab3DHud = !bUseRhineLab3DHud;
    }

    if (bUseRhineLab3DHud)
    {
        if (!bCommanderSeatActive && !bDartOnlyTestMode && IsFpvVideoCut())
        {
            // Overheat FPV video cut (§5.1.3): full-screen retro TV snow static behind Rhine Lab UI.
            DrawDartBlackoutSnow(Hud, Canvas, 0.0);
        }
        DrawRhineLab3DHud(Hud, Canvas, GyroRadS, bManualAimLocked);
        return;
    }
    else if (Rhine3DHud.IsValid())
    {
        Rhine3DHud->SetEnabled(GetWorld(), false);
    }

    UFont* LargeFont = GEngine ? GEngine->GetLargeFont() : nullptr;
    UFont* MedFont = GEngine ? GEngine->GetMediumFont() : LargeFont;
    if (!LargeFont) LargeFont = MedFont;
    UFont* SmallFont = GEngine ? GEngine->GetSmallFont() : MedFont;
    const float W = Canvas->SizeX;
    const float H = Canvas->SizeY;
    const float S = FMath::Clamp(FMath::Min(W / 1920.0f, H / 1080.0f), 0.58f, 1.5f);
    const float CX = W * 0.5f;
    const float CY = H * 0.5f;
    const float TopOriginX = CX - 960.0f * S;

    // =========================================================================
    // 1. TOP OFFICIAL 1:1 ROBOMASTER SCOREBOARD (Texture Chrome + Live Dynamic Fills + DIN Numerals)
    // =========================================================================
    if (TexTopChrome)
    {
        Hud->DrawTexture(TexTopChrome, TopOriginX, 0.0f, 1920.0f * S, 168.0f * S,
            0.0f, 0.0f, 1.0f, 1.0f, FLinearColor::White, BLEND_Translucent);
    }

    const int32 RedBaseHpNow = FieldRules.Get(FieldTeam::Red).BaseHp;
    const int32 BlueBaseHpNow = FieldRules.Get(FieldTeam::Blue).BaseHp;
    const int32 RedOutpostHpNow = FieldRules.Get(FieldTeam::Red).OutpostHp;
    const int32 BlueOutpostHpNow = FieldRules.Get(FieldTeam::Blue).OutpostHp;

    // Live Red Base HP gradient fill (stops cleanly at R emblem edge X=736 so circular emblem stays crisp!)
    const float BaseY = 36.0f * S;
    const float BaseH = 28.0f * S;
    const float BaseSk = 14.0f * S;
    const float RedBasePct = FMath::Clamp(float(RedBaseHpNow) / float(BaseMaxHp), 0.0f, 1.0f);
    const float RBaseL = TopOriginX + 359.0f * S;
    const float RBaseR = TopOriginX + 736.0f * S;
    if (RedBasePct > 0.004f)
    {
        const float FillTop = FMath::Lerp(RBaseR, RBaseL - BaseSk + 2.0f * S, RedBasePct);
        const float FillBot = FMath::Lerp(RBaseR, RBaseL + 2.0f * S, RedBasePct);
        DrawGradientQuad(Canvas,
            FVector2D(FillTop, BaseY + 2.0f * S), FVector2D(RBaseR, BaseY + 2.0f * S),
            FVector2D(RBaseR, BaseY + BaseH - 2.0f * S), FVector2D(FillBot, BaseY + BaseH - 2.0f * S),
            Srgb(254, 166, 42, 248), Srgb(232, 34, 34, 248), 20);
        Hud->DrawLine(FillTop + 2.0f * S, BaseY + 3.0f * S, RBaseR, BaseY + 3.0f * S, Srgb(255, 245, 220, 95), 1.2f);
    }

    // Live Blue Base HP gradient fill (starts cleanly at R emblem right edge X=1184)
    const float BlueBasePct = FMath::Clamp(float(BlueBaseHpNow) / float(BaseMaxHp), 0.0f, 1.0f);
    const float BBaseL = TopOriginX + 1184.0f * S;
    const float BBaseR = TopOriginX + 1561.0f * S;
    if (BlueBasePct > 0.004f)
    {
        const float FillTop = FMath::Lerp(BBaseL, BBaseR + BaseSk - 2.0f * S, BlueBasePct);
        const float FillBot = FMath::Lerp(BBaseL, BBaseR - 2.0f * S, BlueBasePct);
        DrawGradientQuad(Canvas,
            FVector2D(BBaseL, BaseY + 2.0f * S), FVector2D(FillTop, BaseY + 2.0f * S),
            FVector2D(FillBot, BaseY + BaseH - 2.0f * S), FVector2D(BBaseL, BaseY + BaseH - 2.0f * S),
            Srgb(20, 124, 248, 248), Srgb(62, 236, 246, 248), 20);
        Hud->DrawLine(BBaseL, BaseY + 3.0f * S, FillTop - 2.0f * S, BaseY + 3.0f * S, Srgb(220, 250, 255, 95), 1.2f);
    }

    // Live Outer Flank HP Fills (前哨站 / 哨兵)
    auto DrawFlankFill = [&](float BaseLeftPx, int32 Hp, int32 MaxHp, bool bIsRed, bool bIsSentry)
    {
        const float FX = TopOriginX + BaseLeftPx * S;
        const float FY = 43.0f * S;
        const float FW = 104.0f * S;
        const float FH = 21.0f * S;
        const float Sk = (bIsRed ? -1.0f : 1.0f) * 10.0f * S;
        const FVector2D TL(FX + FMath::Min(0.0f, Sk) + 1.5f * S, FY + 1.5f * S);
        const FVector2D TR(FX + FW + FMath::Min(0.0f, Sk) - 1.5f * S, FY + 1.5f * S);
        const FVector2D BR(FX + FW + FMath::Max(0.0f, Sk) - 1.5f * S, FY + FH - 1.5f * S);
        const FVector2D BL(FX + FMath::Max(0.0f, Sk) + 1.5f * S, FY + FH - 1.5f * S);
        const float P = FMath::Clamp(float(Hp) / float(FMath::Max(1, MaxHp)), 0.0f, 1.0f);
        if (P > 0.005f)
        {
            const FLinearColor C1 = bIsRed ? (bIsSentry ? Srgb(250, 138, 38, 248) : Srgb(236, 44, 40, 248))
                                           : (bIsSentry ? Srgb(40, 216, 252, 248) : Srgb(26, 138, 250, 248));
            const FLinearColor C2 = bIsRed ? Srgb(220, 32, 30, 248) : Srgb(18, 108, 236, 248);
            if (bIsRed) DrawGradientQuad(Canvas, FMath::Lerp(TR, TL, P), TR, BR, FMath::Lerp(BR, BL, P), C1, C2, 10);
            else DrawGradientQuad(Canvas, TL, FMath::Lerp(TL, TR, P), FMath::Lerp(BL, BR, P), BL, C2, C1, 10);
        }
        const FString HpStr = FString::Printf(TEXT("%d"), Hp);
        if (TexDigitsAtlas) DrawDinText(Hud, TexDigitsAtlas, HpStr, FX + FW * 0.5f, FY + FH * 0.5f, 16.5f * S, 0);
        else DrawCenteredText(Hud, HpStr, FLinearColor::White, FX + FW * 0.5f, FY + FH * 0.5f, SmallFont, 0.90f * S);
    };
    DrawFlankFill(223.0f, Competitor(FieldTeam::Red).Hp, SentryMaxHp, true, true);
    DrawFlankFill(101.0f, RedOutpostHpNow, OutpostMaxHp, true, false);
    DrawFlankFill(1593.0f, Competitor(FieldTeam::Blue).Hp, SentryMaxHp, false, true);
    DrawFlankFill(1715.0f, BlueOutpostHpNow, OutpostMaxHp, false, false);

    // Live 5-Robot Slanted Bottom HP Underline Fills (aligned pixel-exact to top_hud_chrome.png!)
    auto DrawRobotUnderline = [&](int32 Idx, int32 Hp, int32 MaxHp, bool bIsRed, bool bOwnCard)
    {
        const float CardW = 64.0f * S;
        const float CardH = 42.0f * S;
        const float CardGap = 34.0f * S;
        const float CardY = 94.0f * S;
        const float Sk = 14.0f * S;
        const float X = bIsRed
            ? (TopOriginX + 714.0f * S - float(Idx + 1) * CardW - float(Idx) * CardGap)
            : (TopOriginX + 1206.0f * S + float(Idx) * (CardW + CardGap));
        const FVector2D TL = bIsRed ? FVector2D(X, CardY) : FVector2D(X + Sk, CardY);
        const FVector2D TR = bIsRed ? FVector2D(X + CardW, CardY) : FVector2D(X + CardW + Sk, CardY);
        const FVector2D BR = bIsRed ? FVector2D(X + CardW + Sk, CardY + CardH) : FVector2D(X + CardW, CardY + CardH);
        const FVector2D BL = bIsRed ? FVector2D(X + Sk, CardY + CardH) : FVector2D(X, CardY + CardH);
        if (bOwnCard)
        {
            DrawPolyOutline(Hud, { TL, TR, BR, BL }, Srgb(252, 214, 92, 235), 2.0f * S);
        }
        const float Pct = FMath::Clamp(float(Hp) / float(FMath::Max(1, MaxHp)), 0.0f, 1.0f);
        if (Pct > 0.005f)
        {
            const float BarRatio = 6.0f / 42.0f;
            const FVector2D BTL = FMath::Lerp(TL, BL, 1.0f - BarRatio);
            const FVector2D BTR = FMath::Lerp(TR, BR, 1.0f - BarRatio);
            const FLinearColor C1 = bIsRed ? Srgb(238, 36, 36, 252) : Srgb(22, 130, 250, 252);
            const FLinearColor C2 = bIsRed ? Srgb(255, 118, 48, 252) : Srgb(66, 228, 255, 252);
            if (bIsRed) DrawGradientQuad(Canvas, FMath::Lerp(BTR, BTL, Pct), BTR, BR, FMath::Lerp(BR, BL, Pct), C1, C2, 8);
            else DrawGradientQuad(Canvas, BTL, FMath::Lerp(BTL, BTR, Pct), FMath::Lerp(BL, BR, Pct), BL, C1, C2, 8);
        }
    };
    const int32 OwnCardIdx2D = (PrimaryRobotNumber == 3) ? 2 : ((PrimaryRobotNumber == 4) ? 3 : 4);
    DrawRobotUnderline(0, Red1Hp, 400, true, false);
    DrawRobotUnderline(1, Red2Hp, 250, true, false);
    DrawRobotUnderline(2, Red3Hp, 200, true, bFriendlyRed && OwnCardIdx2D == 2);
    DrawRobotUnderline(3, Red4Hp, 200, true, bFriendlyRed && OwnCardIdx2D == 3);
    DrawRobotUnderline(4, Competitor(FieldTeam::Red).Hp, SentryMaxHp, true, bFriendlyRed && OwnCardIdx2D == 4);
    DrawRobotUnderline(0, Blue1Hp, 400, false, false);
    DrawRobotUnderline(1, Blue2Hp, 250, false, false);
    DrawRobotUnderline(2, Blue3Hp, 200, false, !bFriendlyRed && OwnCardIdx2D == 2);
    DrawRobotUnderline(3, Blue4Hp, 200, false, !bFriendlyRed && OwnCardIdx2D == 3);
    DrawRobotUnderline(4, Competitor(FieldTeam::Blue).Hp, SentryMaxHp, false, !bFriendlyRed && OwnCardIdx2D == 4);

    // Active Energy Rune Glow Ring when Rune is activated
    if (RuneRules.Get(true).State == FRMUCRuneRules::Phase::Activated)
    {
        DrawArcLine(Hud, FVector2D(TopOriginX + 36.0f * S, 114.0f * S), 22.0f * S, 0, 360,
            bBigEnergyMode ? Srgb(255, 212, 68, 252) : Srgb(78, 246, 255, 252), 3.0f * S, 24);
    }
    if (RuneRules.Get(false).State == FRMUCRuneRules::Phase::Activated)
    {
        DrawArcLine(Hud, FVector2D(TopOriginX + 1884.0f * S, 114.0f * S), 22.0f * S, 0, 360,
            bBigEnergyMode ? Srgb(255, 212, 68, 252) : Srgb(78, 246, 255, 252), 3.0f * S, 24);
    }

    // Crisp DIN Bold Top Numbers (Clock, Scores, Base HP, Gold)
    const int32 Mins = HudClockSeconds() / 60;
    const int32 Secs = HudClockSeconds() % 60;
    const FString ClockStr = FString::Printf(TEXT("%d:%02d"), Mins, Secs);
    const int32 RedGold = TeamGold[0];
    const int32 BlueGold = TeamGold[1];
    if (TexDigitsAtlas)
    {
        DrawDinText(Hud, TexDigitsAtlas, ClockStr, CX, 43.0f * S, 38.0f * S, 0);
        DrawDinText(Hud, TexDigitsAtlas, FString::Printf(TEXT("%d"), RedScore), CX - 108.0f * S, 42.0f * S, 29.0f * S, 0);
        DrawDinText(Hud, TexDigitsAtlas, FString::Printf(TEXT("%d"), BlueScore), CX + 108.0f * S, 42.0f * S, 29.0f * S, 0);
        DrawDinText(Hud, TexDigitsAtlas, FString::Printf(TEXT("%d"), RedBaseHpNow), RBaseL + 10.0f * S, BaseY + BaseH * 0.5f, 21.0f * S, -1);
        DrawDinText(Hud, TexDigitsAtlas, FString::Printf(TEXT("%d"), BlueBaseHpNow), BBaseR - 10.0f * S, BaseY + BaseH * 0.5f, 21.0f * S, 1);
        DrawDinText(Hud, TexDigitsAtlas, FString::Printf(TEXT("%d"), RedGold), CX - 56.0f * S, 105.0f * S, 19.0f * S, 0);
        DrawDinText(Hud, TexDigitsAtlas, FString::Printf(TEXT("%d"), BlueGold), CX + 56.0f * S, 105.0f * S, 19.0f * S, 0);
    }
    else
    {
        DrawCenteredText(Hud, ClockStr, FLinearColor::White, CX, 42.0f * S, LargeFont, 1.75f * S);
    }
    DrawShadowText(Hud, FieldRules.BaseProtected(FieldTeam::Red) ? TEXT("PROTECTED") :
            FieldVisuals.IsBaseLargeArmorExposed(true) ? TEXT("LARGE ARMOR") : TEXT("SMALL ARMOR"),
        Srgb(220, 236, 248, 225), RBaseL + 6.0f * S, BaseY + BaseH + 4.0f * S, SmallFont, 0.76f * S);
    DrawRightText(Hud, FieldRules.BaseProtected(FieldTeam::Blue) ? TEXT("PROTECTED") :
            FieldVisuals.IsBaseLargeArmorExposed(false) ? TEXT("LARGE ARMOR") : TEXT("SMALL ARMOR"),
        Srgb(220, 236, 248, 225), BBaseR - 6.0f * S, BaseY + BaseH + 4.0f * S, SmallFont, 0.76f * S);

    // =========================================================================
    // 2. CENTER LONE TRAIL 3D ORBITAL RINGS, SAND-DOT HEAT GLASS & MILKY STACK
    //    (All other 2D HUD modules remain 100% untouched per user instruction)
    // =========================================================================
    const float DtHud = FMath::Clamp(GetWorld() ? GetWorld()->GetDeltaSeconds() : 0.016f, 0.001f, 0.05f);
    ReticleTimeSec += DtHud;
    const float T = static_cast<float>(ReticleTimeSec);

    // Recoil pulse when a new shot is fired
    if (Own().TotalShotsFired > PrevShotsForReticle)
    {
        ReticleRecoil = FMath::Min(1.0, ReticleRecoil + 0.55);
        PrevShotsForReticle = Own().TotalShotsFired;
    }
    ReticleRecoil = FMath::Max(0.0, ReticleRecoil - DtHud * 4.5);

    // Auto-Aim Lock detection: right-mouse button OR Q key OR enemy sentry near aim center
    bool bAutoAimActive = false;
    if (APlayerController* PC = GetWorld() ? GetWorld()->GetFirstPlayerController() : nullptr)
    {
        if (PC->IsInputKeyDown(EKeys::RightMouseButton) || PC->IsInputKeyDown(EKeys::Q))
        {
            bAutoAimActive = true;
        }
    }
    if (!bAutoAimActive && EnemyRig && Rig && IsValid(EnemyRig) && IsValid(Rig))
    {
        const FVector ToEnemy = (EnemyRig->GetActorLocation() - Rig->GetActorLocation()).GetSafeNormal();
        const FVector AimDir = Rig->GetActorForwardVector();
        if (FVector::DotProduct(ToEnemy, AimDir) > 0.988f)
        {
            bAutoAimActive = true;
        }
    }
    ReticleAutoAimBlend += ((bAutoAimActive ? 1.0 : 0.0) - ReticleAutoAimBlend) * FMath::Min(1.0, DtHud * 9.0);
    const float Lock = static_cast<float>(ReticleAutoAimBlend);
    const float Rec = static_cast<float>(ReticleRecoil);

    // Subtle gimbal-coupled parallax for the 3D orbital rings
    double GimYawR = 0.0, GimPitchR = 0.0;
    if (Rig) Rig->GetGimbalAngles(GimYawR, GimPitchR);
    const float ParX = FMath::Clamp(float(FMath::Sin(GimYawR)) * 0.22f, -0.22f, 0.22f);
    const float ParY = FMath::Clamp(float(GimPitchR) * 0.25f, -0.18f, 0.18f);

    const float BigArcR = 268.0f * S;
    const float SightR = 68.0f * S;

    // Helper: 3D rotation & perspective projection for Lone Trail tilted orbital rings
    auto ProjOrbital = [&](float Radius, float AngRad, float Rx, float Ry, float Rz) -> FVector2D
    {
        const float X0 = FMath::Cos(AngRad) * Radius;
        const float Y0 = FMath::Sin(AngRad) * Radius;
        const float Cz = FMath::Cos(Rz), Sz = FMath::Sin(Rz);
        const float X1 = X0 * Cz - Y0 * Sz;
        const float Y1 = X0 * Sz + Y0 * Cz;
        const float Cy = FMath::Cos(Ry), Sy = FMath::Sin(Ry);
        const float X2 = X1 * Cy;
        const float Z2 = -X1 * Sy;
        const float Cx = FMath::Cos(Rx), Sx = FMath::Sin(Rx);
        const float Y3 = Y1 * Cx - Z2 * Sx;
        const float Z3 = Y1 * Sx + Z2 * Cx;
        const float Fov = 620.0f * S;
        const float Sc = Fov / FMath::Max(120.0f * S, Fov + Z3);
        return FVector2D(CX + X2 * Sc, CY + Y3 * Sc);
    };

    auto DrawOrbitalRing3D = [&](float Radius, float Rx, float Ry, float Rz,
        const FLinearColor& Col, float Thick, int32 Segs, bool bDashed, int32 Ticks)
    {
        for (int32 I = 0; I < Segs; ++I)
        {
            if (bDashed && (I % 2 == 1)) continue;
            const float A0 = (float(I) / float(Segs)) * 2.0f * PI;
            const float A1 = (float(I + 1) / float(Segs)) * 2.0f * PI;
            const FVector2D P0 = ProjOrbital(Radius, A0, Rx, Ry, Rz);
            const FVector2D P1 = ProjOrbital(Radius, A1, Rx, Ry, Rz);
            Hud->DrawLine(P0.X, P0.Y, P1.X, P1.Y, Col, Thick);
        }
        for (int32 K = 0; K < Ticks; ++K)
        {
            const float A = (float(K) / float(Ticks)) * 2.0f * PI;
            const float Len = (K % 4 == 0) ? 7.0f * S : 3.5f * S;
            const FVector2D P0 = ProjOrbital(Radius - 3.0f * S, A, Rx, Ry, Rz);
            const FVector2D P1 = ProjOrbital(Radius + Len, A, Rx, Ry, Rz);
            Hud->DrawLine(P0.X, P0.Y, P1.X, P1.Y, Col, Thick);
        }
    };

    // 2A. 3-Layer Tilted Counter-Rotating Lone Trail Orbital Rings (exact match to uploaded reference!)
    const float TiltFade = 1.0f - Lock * 0.80f;
    const float OuterOrbR = (232.0f * (1.0f - Lock * 0.14f) + Rec * 16.0f) * S;
    const float MidOrbR   = (166.0f * (1.0f - Lock * 0.12f) + Rec * 10.0f) * S;
    const float InnerOrbR = (96.0f  * (1.0f - Lock * 0.10f) + Rec * 5.0f)  * S;

    const FLinearColor RingOuterCol = Lock > 0.45f ? Srgb(236, 206, 164, 150) : Srgb(242, 240, 234, 92);
    const FLinearColor RingMidCol   = Lock > 0.45f ? Srgb(218, 184, 138, 195) : Srgb(176, 190, 188, 128);
    const FLinearColor RingInCol    = Srgb(242, 240, 234, 165);

    DrawOrbitalRing3D(OuterOrbR, 0.34f * TiltFade + ParY * 0.18f, -0.26f * TiltFade + ParX * 0.22f,  T * 0.22f, RingOuterCol, 1.15f, 72, true,  24);
    DrawOrbitalRing3D(MidOrbR,  -0.42f * TiltFade - ParY * 0.12f,  0.36f * TiltFade - ParX * 0.16f, -T * 0.38f, RingMidCol,   1.30f, 64, true,  12);
    DrawOrbitalRing3D(InnerOrbR, 0.16f * TiltFade,                -0.18f * TiltFade,                 T * 0.65f, RingInCol,    1.10f, 48, true,  0);

    // Auto-Aim Lock Champagne-Gold Diamond snapping smoothly around crosshair
    if (Lock > 0.04f)
    {
        const float D = (34.0f - Lock * 9.0f) * S;
        const float RotD = (1.0f - Lock) * 0.55f;
        const float Cd = FMath::Cos(RotD), Sd = FMath::Sin(RotD);
        const FVector2D Pts[4] = {
            FVector2D(CX + (0 * Cd - (-D) * Sd), CY + (0 * Sd + (-D) * Cd)),
            FVector2D(CX + (D * Cd -   0  * Sd), CY + (D * Sd +   0  * Cd)),
            FVector2D(CX + (0 * Cd -   D  * Sd), CY + (0 * Sd +   D  * Cd)),
            FVector2D(CX + ((-D) * Cd - 0 * Sd), CY + ((-D) * Sd + 0 * Cd))
        };
        const FLinearColor LockCol = Srgb(236, 206, 164, static_cast<uint8>(Lock * 235.0f));
        for (int32 I = 0; I < 4; ++I)
        {
            Hud->DrawLine(Pts[I].X, Pts[I].Y, Pts[(I + 1) % 4].X, Pts[(I + 1) % 4].Y, LockCol, 1.6f * S);
        }
    }

    // Clean Precision Crosshair + Ballistic Elevation Drop Ticks
    const float Gap = (9.0f + Rec * 8.0f - Lock * 3.0f) * S;
    const float Arm = 18.0f * S;
    const FLinearColor CrossCol = Lock > 0.45f ? Srgb(236, 206, 164, 245) : Srgb(242, 240, 234, 242);
    Hud->DrawLine(CX - Gap - Arm, CY, CX - Gap, CY, CrossCol, 1.6f * S);
    Hud->DrawLine(CX + Gap, CY, CX + Gap + Arm, CY, CrossCol, 1.6f * S);
    Hud->DrawLine(CX, CY - Gap - Arm * 0.8f, CX, CY - Gap, CrossCol, 1.6f * S);
    Hud->DrawLine(CX, CY + Gap, CX, CY + Gap + Arm * 1.25f, CrossCol, 1.6f * S);
    for (int32 D = 1; D <= 3; ++D)
    {
        const float Ty = CY + Gap + 8.5f * D * S;
        const float Tw = (9.5f - D * 2.1f) * S;
        Hud->DrawLine(CX - Tw, Ty, CX + Tw, Ty, CrossCol, 1.3f * S);
    }
    DrawCircleFilled(Canvas, FVector2D(CX, CY), 2.4f * S, Rec > 0.1f ? Srgb(218, 92, 62, 250) : CrossCol, 10);

    // 2B. LEFT HEAT ARC: Tight 10%-Peek Receding Translucent Glass Layers + Fine Sand-Grain Top-Down Dots!
    const float HeatPct = FMath::Clamp(float(Own().BarrelHeat / BarrelHeatLimit), 0.0f, 1.0f);
    const float HeatW = 20.0f * S;            // Translucent glass arc band thickness
    const float HeatPeekStep = HeatW * 0.10f; // ONLY 10% exposed per layer -> ~90% overlap, almost flush!
    const int32 ActiveLayers = 1 + FMath::Clamp(FMath::FloorToInt(HeatPct * 3.2f), 0, 3);

    // Draw receding glass layers BACK-TO-FRONT (k = ActiveLayers-1 down to 0, receding AWAY from camera!)
    for (int32 K = ActiveLayers - 1; K >= 0; --K)
    {
        // Receding depth away from camera: slightly smaller radius (10% peek inward) + softer translucent alpha
        const float DepthShrink = 1.0f - float(K) * 0.008f;
        const float LayerROut = (BigArcR - float(K) * HeatPeekStep) * DepthShrink;
        const float LayerRIn  = LayerROut - HeatW * DepthShrink;
        const float AngInset  = float(K) * 1.2f;
        const uint8 GlassA = static_cast<uint8>(FMath::Max(20, 62 - K * 14));
        const uint8 RimA   = static_cast<uint8>(FMath::Max(32, 118 - K * 24));
        DrawArcBand(Canvas, FVector2D(CX, CY), LayerRIn, LayerROut, 144.0f + AngInset, 216.0f - AngInset,
            Srgb(195, 206, 204, GlassA), Srgb(142, 158, 156, GlassA), 28);
        // Thin translucent outer specular rim
        DrawArcBand(Canvas, FVector2D(CX, CY), LayerROut - 1.2f * S, LayerROut, 144.0f + AngInset, 216.0f - AngInset,
            Srgb(242, 240, 234, RimA), Srgb(218, 184, 138, RimA), 28);
    }

    // Fine Sand-Grain Micro-Dots accumulating TOP-TO-BOTTOM (144° -> 216°) inside the translucent glass arc!
    if (HeatPct > 0.005f)
    {
        const int32 TotalGrains = 168;
        const int32 FilledGrains = FMath::Clamp(FMath::RoundToInt(TotalGrains * HeatPct), 1, TotalGrains);
        for (int32 G = 0; G < FilledGrains; ++G)
        {
            // Deterministic micro-sand jitter (multi-column organic grain packing)
            const uint32 Hash = static_cast<uint32>(G * 2654435761u);
            const float JitterR = ((Hash & 0xFFu) / 255.0f - 0.5f) * (HeatW - 5.0f * S);
            const float JitterA = (((Hash >> 8) & 0xFFu) / 255.0f - 0.5f) * 0.9f;
            const float U = float(G) / float(TotalGrains - 1); // 0 = top (144°), 1 = bottom (216°)
            // Subtle settling sparkle on the newest accumulating grains near the front
            const float FrontDist = float(FilledGrains - 1 - G) / 10.0f;
            const float FallOffset = (FrontDist < 1.0f && Rec > 0.02f) ? (1.0f - FrontDist) * 2.2f * Rec : 0.0f;
            const float AngDeg = 145.5f + U * 69.0f + JitterA - FallOffset;
            const float AngRad = FMath::DegreesToRadians(AngDeg);
            const float GrainR = (BigArcR - HeatW * 0.5f) + JitterR;
            const FVector2D Pos(CX + FMath::Cos(AngRad) * GrainR, CY + FMath::Sin(AngRad) * GrainR);

            // Preserve top-to-bottom Lone Trail color gradient: Vermilion -> Warm Amber -> Champagne Gold
            FLinearColor GCol;
            if (U < 0.5f)
            {
                GCol = FLinearColor::LerpUsingHSV(Srgb(214, 78, 56, 235), Srgb(226, 134, 74, 228), U * 2.0f);
            }
            else
            {
                GCol = FLinearColor::LerpUsingHSV(Srgb(226, 134, 74, 228), Srgb(224, 192, 138, 220), (U - 0.5f) * 2.0f);
            }
            const float GrainRad = (1.25f + ((Hash >> 16) & 0x7u) * 0.09f) * S;
            DrawCircleFilled(Canvas, Pos, GrainRad, GCol, 6);
        }
    }

    // 2C. RIGHT SUPERCAP / BUFFER ENERGY ARC (clean mint-sage curved arc matching reference!)
    const float BufPct = FMath::Clamp(float(Own().ChassisBufferEnergyJ / 60.0), 0.0f, 1.0f);
    DrawArcBand(Canvas, FVector2D(CX, CY), BigArcR - 6.0f * S, BigArcR, -36.0f, 36.0f,
        Srgb(242, 240, 234, 34), Srgb(242, 240, 234, 34), 24);
    if (BufPct > 0.01f)
    {
        const FLinearColor BColA = BufPct < 0.30f ? Srgb(214, 88, 62, 240) : Srgb(98, 196, 158, 235);
        const FLinearColor BColB = BufPct < 0.30f ? Srgb(226, 154, 82, 240) : Srgb(112, 214, 184, 242);
        DrawArcBand(Canvas, FVector2D(CX, CY), BigArcR - 6.0f * S, BigArcR,
            36.0f - 72.0f * BufPct, 36.0f, BColB, BColA, 22);
    }

    // 2D. RIGHT-SIDE MILKY-WHITE FROSTED GLASS STACK (Lower transparency than heat bar,
    //     almost flush ~90% overlap with ONLY 10% peek per layer toward upper-right, receding AWAY from camera!)
    const float CardW = 196.0f * S;
    const float CardH = 114.0f * S;
    const float CardX = CX + BigArcR + 28.0f * S;
    const float CardY = CY - CardH * 0.5f;
    const float PeekX = CardW * 0.10f; // Exactly 10% horizontal exposure per receding layer
    const float PeekY = CardH * 0.10f; // Exactly 10% vertical exposure toward upper-right

    // Subtle leader line connecting Right Arc to Front Milky-White Glass Plate
    Hud->DrawLine(CX + BigArcR + 2.0f * S, CY - 14.0f * S, CardX, CY - 14.0f * S, Srgb(218, 184, 138, 190), 1.4f * S);

    // Draw 3 receding Milky-White Frosted Glass layers BACK-TO-FRONT (k = 2, 1, 0 -> receding away from camera!)
    for (int32 K = 2; K >= 0; --K)
    {
        const float ScaleD = 1.0f - float(K) * 0.018f; // Perspective shrink away from camera
        const float LW = CardW * ScaleD;
        const float LH = CardH * ScaleD;
        const float LX = CardX + float(K) * PeekX;
        const float LY = CardY - float(K) * PeekY;
        // Lower transparency (higher alpha) than the translucent heat arc!
        const uint8 MilkA = (K == 0) ? 216 : ((K == 1) ? 168 : 122);
        const uint8 EdgeA = (K == 0) ? 235 : ((K == 1) ? 165 : 110);
        const FLinearColor MilkFill = (K == 0) ? Srgb(242, 240, 235, MilkA)
            : ((K == 1) ? Srgb(228, 228, 224, MilkA) : Srgb(212, 214, 212, MilkA));
        const float Cr = 4.0f * S; // Small crisp corner bevel
        // Main frosted milky-white plate
        DrawQuad(Canvas, FVector2D(LX + Cr, LY), FVector2D(LX + LW - Cr, LY),
            FVector2D(LX + LW, LY + LH), FVector2D(LX, LY + LH), MilkFill);
        DrawQuad(Canvas, FVector2D(LX, LY + Cr), FVector2D(LX + LW, LY + Cr),
            FVector2D(LX + LW, LY + LH), FVector2D(LX, LY + LH), MilkFill);
        // Subtle specular top/left rim
        Hud->DrawLine(LX + Cr, LY, LX + LW - Cr, LY, Srgb(255, 255, 252, EdgeA), 1.2f * S);
        Hud->DrawLine(LX, LY + Cr, LX, LY + LH, Srgb(255, 255, 252, static_cast<uint8>(EdgeA * 0.7f)), 1.0f * S);
        Hud->DrawLine(LX, LY + LH, LX + LW, LY + LH, Srgb(140, 150, 148, static_cast<uint8>(EdgeA * 0.6f)), 1.0f * S);
        Hud->DrawLine(LX + LW, LY + Cr, LX + LW, LY + LH, Srgb(140, 150, 148, static_cast<uint8>(EdgeA * 0.6f)), 1.0f * S);
    }

    // Strict Typography on Front Milky-White Frosted Plate:
    // - Tiny Monospace for telemetry headers/codes
    // - Wide-tracked tabular DIN digits for big numbers (Ammo / Velocity)
    const FLinearColor InkDark = Srgb(24, 28, 30, 245);
    const FLinearColor InkSub  = Srgb(86, 98, 96, 235);
    const FLinearColor InkGold = Srgb(148, 108, 56, 245);
    const FLinearColor InkMint = Srgb(38, 128, 98, 245);
    Hud->DrawText(TEXT("BALLISTICS // 17MM"), InkGold, CardX + 14.0f * S, CardY + 10.0f * S, SmallFont, 0.72f * S);
    if (TexDigitsAtlas)
    {
        DrawDinText(Hud, TexDigitsAtlas, FString::FromInt(Own().ProjectileAllowance17mm), CardX + 14.0f * S, CardY + 46.0f * S, 28.0f * S, -1, InkDark);
        DrawDinText(Hud, TexDigitsAtlas, FString::Printf(TEXT("%.1f"), LaunchSpeedCmS * 0.01), CardX + 62.0f * S, CardY + 80.0f * S, 17.0f * S, -1, InkDark);
    }
    Hud->DrawText(TEXT("RDS"), InkSub, CardX + 96.0f * S, CardY + 42.0f * S, SmallFont, 0.72f * S);
    Hud->DrawLine(CardX + 14.0f * S, CardY + 64.0f * S, CardX + CardW - 14.0f * S, CardY + 64.0f * S, Srgb(92, 104, 102, 110), 1.0f);
    Hud->DrawText(TEXT("VEL"), InkSub, CardX + 14.0f * S, CardY + 74.0f * S, SmallFont, 0.72f * S);
    Hud->DrawText(TEXT("m/s"), InkSub, CardX + 114.0f * S, CardY + 74.0f * S, SmallFont, 0.72f * S);
    Hud->DrawText(Lock > 0.45f ? TEXT("LOCK // TARGET ENGAGED") : TEXT("MODE // FREE AIM"),
        Lock > 0.45f ? InkMint : InkSub, CardX + 14.0f * S, CardY + 94.0f * S, SmallFont, 0.68f * S);

    // 4-Direction Curved Armor-Hit Warning Arcs hugging the sight ring
    if (Own().OwnHitHudFlash > 0.0)
    {
        const uint8 Alpha = static_cast<uint8>(FMath::Clamp(Own().OwnHitHudFlash * 420.0, 50.0, 245.0));
        const FLinearColor HitWarn = Srgb(218, 62, 52, Alpha);
        const float StartDeg = (Own().LastArmorId == 0) ? -125.0f : (Own().LastArmorId == 1) ? 145.0f : (Own().LastArmorId == 2) ? 55.0f : -35.0f;
        DrawArcBand(Canvas, FVector2D(CX, CY), SightR + 6.0f * S, SightR + 16.0f * S, StartDeg, StartDeg + 70.0f, HitWarn, HitWarn, 18);
    }

    // Crisp Hit-Confirm X + Damage Popup
    if (Own().HitConfirmHudFlash > 0.0)
    {
        const FLinearColor HitCol = Srgb(218, 72, 54, 250);
        Hud->DrawLine(CX - 14 * S, CY - 14 * S, CX - 5 * S, CY - 5 * S, HitCol, 2.4f);
        Hud->DrawLine(CX + 14 * S, CY - 14 * S, CX + 5 * S, CY - 5 * S, HitCol, 2.4f);
        Hud->DrawLine(CX - 14 * S, CY + 14 * S, CX - 5 * S, CY + 5 * S, HitCol, 2.4f);
        Hud->DrawLine(CX + 14 * S, CY + 14 * S, CX + 5 * S, CY + 5 * S, HitCol, 2.4f);
        if (TexDigitsAtlas)
            DrawDinText(Hud, TexDigitsAtlas, FString::Printf(TEXT("-%d"), Own().LastHitDamageShown), CX + 22.0f * S, CY - 16.0f * S, 24.0f * S, -1, Srgb(236, 206, 164, 255));
    }

    // =========================================================================
    // 3. BOTTOM-LEFT 1:1 OFFICIAL AVATAR, SLANTED HP/POWER & CHINESE MODULE STRIP
    // =========================================================================
    UTexture2D* BottomLeftTex = bFriendlyRed ? TexBottomLeftRed : TexBottomLeftBlue;
    if (BottomLeftTex)
    {
        Hud->DrawTexture(BottomLeftTex, 0.0f, H - 240.0f * S, 760.0f * S, 240.0f * S,
            0.0f, 0.0f, 1.0f, 1.0f, FLinearColor::White, BLEND_Translucent);
    }

    const float AvX = 86.0f * S;
    const float AvY = H - 108.0f * S;
    const float HpStart = 146.0f * S;
    const float HpEnd = 462.0f * S;
    const float HpW = HpEnd - HpStart;
    const float HpY = H - 120.0f * S;
    const float HpH = 33.0f * S;
    const float HpSkew = 19.0f * S;
    const float HpPct = FMath::Clamp(float(GetOwnHp()) / float(GetOwnMaxHp()), 0.0f, 1.0f);
    const float TrailPct = FMath::Clamp(float(DisplayedOwnHp) / float(GetOwnMaxHp()), 0.0f, 1.0f);

    if (TrailPct > HpPct)
    {
        DrawQuad(Canvas,
            FVector2D(HpStart, HpY + 2.0f * S), FVector2D(HpStart + (HpW + HpSkew) * TrailPct, HpY + 2.0f * S),
            FVector2D(HpStart + HpW * TrailPct, HpY + HpH - 2.0f * S), FVector2D(HpStart, HpY + HpH - 2.0f * S),
            Srgb(255, 226, 165, 215));
    }
    if (HpPct > 0.005f)
    {
        const FLinearColor HLeft = bFriendlyRed ? Srgb(220, 32, 32, 248) : Srgb(20, 114, 244, 248);
        const FLinearColor HRight = bFriendlyRed ? Srgb(255, 86, 62, 248) : Srgb(62, 224, 255, 248);
        DrawGradientQuad(Canvas,
            FVector2D(HpStart, HpY + 2.0f * S), FVector2D(HpStart + (HpW + HpSkew - 2.0f * S) * HpPct, HpY + 2.0f * S),
            FVector2D(HpStart + (HpW - 2.0f * S) * HpPct, HpY + HpH - 2.0f * S), FVector2D(HpStart, HpY + HpH - 2.0f * S),
            HLeft, HRight, 18);
        Hud->DrawLine(HpStart + 4.0f * S, HpY + 3.0f * S, HpStart + (HpW + HpSkew - 4.0f * S) * HpPct, HpY + 3.0f * S, Srgb(255, 255, 255, 95), 1.2f);
    }
    if (TexDigitsAtlas)
    {
        DrawDinText(Hud, TexDigitsAtlas, FString::Printf(TEXT("%d / %d"), GetOwnHp(), GetOwnMaxHp()),
            HpStart + 22.0f * S, HpY + HpH * 0.5f, 23.0f * S, -1);
    }

    // Slim Glowing Cyan Chassis Power / Buffer Strip
    const float PwrStart = 146.0f * S;
    const float PwrW = 232.0f * S;
    const float PwrY = H - 78.0f * S;
    const float PwrH = 9.0f * S;
    const float PwrSkew = 7.0f * S;
    if (BufPct > 0.01f)
    {
        DrawGradientQuad(Canvas,
            FVector2D(PwrStart, PwrY + 1.0f * S), FVector2D(PwrStart + (PwrW + PwrSkew) * BufPct, PwrY + 1.0f * S),
            FVector2D(PwrStart + PwrW * BufPct, PwrY + PwrH - 1.0f * S), FVector2D(PwrStart, PwrY + PwrH - 1.0f * S),
            Srgb(122, 248, 234, 248), Srgb(218, 255, 252, 252), 12);
    }
    if (TexDigitsAtlas)
    {
        DrawDinText(Hud, TexDigitsAtlas, FString::Printf(TEXT("%.1f W"), Own().ChassisPowerW),
            PwrStart + PwrW + 14.0f * S, PwrY + PwrH * 0.5f, 16.0f * S, -1);
    }

    // Live Rotating Top-Down 4-Wheel Sentry Diagram inside Circular Avatar Aperture!
    const FLinearColor TeamAccent = bFriendlyRed ? Srgb(242, 46, 40, 248) : Srgb(28, 150, 255, 248);
    double GimbalYawRad = 0.0, GimbalPitchRad = 0.0;
    if (Rig) Rig->GetGimbalAngles(GimbalYawRad, GimbalPitchRad);
    const float ChassisRelAng = float(-GimbalYawRad);
    const float Ca = FMath::Cos(ChassisRelAng), Sa = FMath::Sin(ChassisRelAng);
    auto RotChassis = [&](float LX, float LY) -> FVector2D
    {
        return FVector2D(AvX + (LX * Ca - LY * Sa) * S, AvY + (LX * Sa + LY * Ca) * S);
    };
    const float Wx[4] = { -19, 13, -19, 13 };
    const float Wy[4] = { -22, -22, 10, 10 };
    for (int32 K = 0; K < 4; ++K)
    {
        DrawQuad(Canvas, RotChassis(Wx[K], Wy[K]), RotChassis(Wx[K] + 6, Wy[K]),
            RotChassis(Wx[K] + 6, Wy[K] + 12), RotChassis(Wx[K], Wy[K] + 12), Srgb(14, 16, 22, 245));
    }
    DrawQuad(Canvas, RotChassis(-15, -20), RotChassis(15, -20), RotChassis(15, 20), RotChassis(-15, 20), Srgb(78, 90, 108, 235));
    Hud->DrawLine(RotChassis(-8, -21).X, RotChassis(-8, -21).Y, RotChassis(8, -21).X, RotChassis(8, -21).Y, TeamAccent, 3.0f * S);
    Hud->DrawLine(RotChassis(-8, 21).X, RotChassis(-8, 21).Y, RotChassis(8, 21).X, RotChassis(8, 21).Y, TeamAccent, 3.0f * S);
    Hud->DrawLine(RotChassis(-16, -8).X, RotChassis(-16, -8).Y, RotChassis(-16, 8).X, RotChassis(-16, 8).Y, TeamAccent, 3.0f * S);
    Hud->DrawLine(RotChassis(16, -8).X, RotChassis(16, -8).Y, RotChassis(16, 8).X, RotChassis(16, 8).Y, TeamAccent, 3.0f * S);
    Hud->DrawLine(RotChassis(-8, -23).X, RotChassis(-8, -23).Y, RotChassis(0, -30).X, RotChassis(0, -30).Y, Srgb(255, 232, 120, 245), 2.2f * S);
    Hud->DrawLine(RotChassis(8, -23).X, RotChassis(8, -23).Y, RotChassis(0, -30).X, RotChassis(0, -30).Y, Srgb(255, 232, 120, 245), 2.2f * S);
    DrawQuad(Canvas, FVector2D(AvX - 3.0f * S, AvY - 37.0f * S), FVector2D(AvX + 3.0f * S, AvY - 37.0f * S),
        FVector2D(AvX + 3.0f * S, AvY + 4.0f * S), FVector2D(AvX - 3.0f * S, AvY + 4.0f * S), Srgb(235, 244, 252, 245));
    DrawCircleFilled(Canvas, FVector2D(AvX, AvY), 9.5f * S, Srgb(202, 216, 232, 242), 16);
    DrawCircleFilled(Canvas, FVector2D(AvX, AvY), 5.0f * S, Srgb(32, 40, 50, 248), 14);

    // Live Diagonal "/" LED Ticks aligned pixel-exact before the Chinese labels in bottom_left_*.png!
    const float ModY = H - 30.0f * S;
    const bool bAlive = IsOwnAlive();
    const bool bAnyRfid = Own().bRfidSupplyExchange || Own().bRfidCentralHighland || Own().bRfidFortress || Own().bRfidBase || Own().bRfidOutpost;
    const float ModTickX[7] = { 42.0f, 120.0f, 198.0f, 262.0f, 326.0f, 390.0f, 454.0f };
    const int32 ModState[7] = {
        bAlive ? 2 : 0,
        2,
        2,
        bAnyRfid ? 2 : 1,
        (bAlive && Own().ChassisBufferEnergyJ > 5.0) ? 2 : 0,
        bAlive ? 2 : 0,
        (bAlive && Own().BarrelHeat < BarrelHeatLimit) ? 2 : 0
    };
    for (int32 I = 0; I < 7; ++I)
    {
        const float MX = ModTickX[I] * S;
        const FLinearColor TickCol = (ModState[I] == 2) ? Srgb(112, 246, 148, 250)
            : ((ModState[I] == 1) ? Srgb(245, 198, 78, 238) : Srgb(240, 56, 50, 248));
        DrawQuad(Canvas,
            FVector2D(MX + 5 * S, ModY - 7 * S), FVector2D(MX + 9 * S, ModY - 7 * S),
            FVector2D(MX + 4 * S, ModY + 7 * S), FVector2D(MX, ModY + 7 * S), TickCol);
    }

    // =========================================================================
    // 4. BOTTOM-RIGHT OFFICIAL ARCHITECTURAL RMUC2027 TACTICAL MINIMAP
    // =========================================================================
    const float MiniW = 380.0f * S;
    const float MiniH = 220.0f * S;
    const float MiniX = W - MiniW - 24.0f * S;
    const float MiniY = H - MiniH - 22.0f * S;
    DrawTacticalMinimap(Hud, Canvas, MiniX, MiniY, MiniW, MiniH);

    const FClientRuneStatus RuneClient = ClientRuneStatus(RuneRules, GameProgress, MatchElapsedSeconds,
        bFriendlyRed, IsOwnAlive(), FieldVisuals.IsRuneReady());
    const float RuneY = MiniY - 95.0f * S;
    const FLinearColor RuneAccent = RuneClient.bAvailable ? Srgb(112, 255, 178, 252) : Srgb(255, 236, 160, 255);
    Hud->DrawRect(Srgb(15, 23, 36, 235), MiniX, RuneY, MiniW, 44.0f * S);
    Hud->DrawRect(RuneAccent, MiniX, RuneY, 2.0f * S, 44.0f * S);
    DrawShadowText(Hud, TEXT("[T] REQUEST ENERGY RUNE  /  S7"), RuneAccent,
        MiniX + 10.0f * S, RuneY + 4.0f * S, SmallFont, 1.0f * S);
    DrawShadowText(Hud, RuneClient.Text, Srgb(240, 246, 252, 255),
        MiniX + 10.0f * S, RuneY + 23.0f * S, SmallFont, .88f * S);

    // =========================================================================
    // 5. BOTTOM-CENTER GLOWING TRAPEZOID PLATE, BUFF PILLS & LEFT EVENT FEED
    // =========================================================================
    if (TexBottomCenter)
    {
        Hud->DrawTexture(TexBottomCenter, CX - 240.0f * S, H - 68.0f * S, 480.0f * S, 68.0f * S,
            0.0f, 0.0f, 1.0f, 1.0f, FLinearColor::White, BLEND_Translucent);
    }

    FString Badges;
    if (Own().bRfidSupplyExchange) Badges += TEXT("[SUPPLY: F3 AMMO] ");
    if (Own().BuffRecovery > 0) Badges += FString::Printf(TEXT("[RECOVERY %d%%/s] "), Own().BuffRecovery);
    if (Own().bRfidCentralHighland) Badges += TEXT("[CENTRAL HIGHLAND] ");
    const unsigned OwnIndex = FRMUCFieldRules::Index(FriendlyTeam());
    const auto EnemyTeam = FRMUCFieldRules::Other(FriendlyTeam());
    const unsigned EnemyIndex = FRMUCFieldRules::Index(EnemyTeam);
    // Use per-slot PointEffects/Contacts so autonomous sentry buffs never leak into human seats on 2D HUD.
    const auto& OwnPoints = OwnSlot() ? OwnSlot()->PointEffects : FieldPointEffects[OwnIndex];
    const auto& OwnContacts = OwnSlot() ? OwnSlot()->PhysicalContacts : FieldPhysicalContacts[OwnIndex];
    if (OwnPoints.bFortress) Badges += FString::Printf(TEXT("[FORTRESS  %d RESERVE] "),
        Own().OwnLogistics.FortressReserve(OwnPoints));
    else if (OwnPoints.bEnemyFortress)
    {
        const auto& Enemy = FieldRules.Get(EnemyTeam);
        Badges += Enemy.bBaseArmorOpen ? TEXT("[ENEMY ARMOR OPEN] ")
            : FString::Printf(TEXT("[ENEMY FORTRESS  %.1f/%.0fs  +100%% VULNERABILITY] "),
                Enemy.ArmorActivationSeconds, FRMUCFieldRules::EnemyFortressActivationSeconds);
    }
    else if (OwnContacts[OwnIndex].Fortress.value_or(false) || OwnContacts[EnemyIndex].Fortress.value_or(false))
    {
        Badges += TEXT("[FORTRESS LOCKED] ");
    }
    if (Own().EnergyBuffTimer > 0.0) Badges += FString::Printf(TEXT("[RUNE DEF+%d%% ATK+%d%% %.0fs] "), Own().BuffDefence, Own().BuffAttack, Own().EnergyBuffTimer);
    if (!Badges.IsEmpty())
    {
        const float PillW = 420.0f * S;
        const float PillY = H - 102.0f * S;
        DrawQuad(Canvas,
            FVector2D(CX - PillW * 0.5f + 10 * S, PillY), FVector2D(CX + PillW * 0.5f - 10 * S, PillY),
            FVector2D(CX + PillW * 0.5f, PillY + 24 * S), FVector2D(CX - PillW * 0.5f, PillY + 24 * S),
            Srgb(16, 48, 38, 212));
        DrawCenteredText(Hud, Badges, Srgb(112, 255, 178, 252), CX, PillY + 12.0f * S, SmallFont, 0.88f * S);
    }

    // Left-mid translucent event log lines
    for (int32 I = 0; I < RecentEvents.Num(); ++I)
    {
        const uint8 A = static_cast<uint8>(FMath::Max(110, 240 - I * 45));
        DrawShadowText(Hud, RecentEvents[I], Srgb(240, 246, 252, A), 30.0f * S, H - (265.0f + I * 24.0f) * S, SmallFont, 0.88f * S);
    }

    // Center-top transient event alert banner
    if (BannerEventTimer > 0.0 && !BannerEventText.IsEmpty())
    {
        const float BanW = 460.0f * S;
        const float BanY = 148.0f * S;
        DrawQuad(Canvas,
            FVector2D(CX - BanW * 0.5f + 14 * S, BanY), FVector2D(CX + BanW * 0.5f - 14 * S, BanY),
            FVector2D(CX + BanW * 0.5f, BanY + 30 * S), FVector2D(CX - BanW * 0.5f, BanY + 30 * S),
            Srgb(20, 26, 36, 218));
        Hud->DrawLine(CX - BanW * 0.5f + 14 * S, BanY, CX + BanW * 0.5f - 14 * S, BanY, Srgb(112, 236, 255, 240), 2.0f);
        DrawCenteredText(Hud, BannerEventText, Srgb(255, 236, 160, 255), CX, BanY + 15.0f * S, MedFont, 0.96f * S);
    }
}

TSharedRef<FJsonObject> ARMUCGameReferee::State() const
{
    return StateFor(Rig);
}

TSharedRef<FJsonObject> ARMUCGameReferee::StateFor(const AVehicleRig* Robot) const
{
    const FMatchRobotSlot* Slot = FindSlot(Robot);
    if (!Slot) Slot = OwnSlot();
    const FieldTeam Team = Slot ? Slot->Team : TeamFor(Robot).value_or(FriendlyTeam());
    const auto& View = Slot ? Slot->State : Competitor(Team);
    const bool bViewRed = Team == FieldTeam::Red;
    const int32 ViewRobotId = Slot ? Slot->ProtocolRobotId() : (bViewRed ? 7 : 107);
    const int32 ViewMaxHp = Slot ? Slot->MaxHp() : SentryMaxHp;
    const double ViewHeatLimit = Slot ? Slot->HeatLimit() : BarrelHeatLimit;
    const double ViewCooling = Slot ? Slot->BaseCoolingPerSec() : View.SimStance.Modifiers().BarrelCoolingPerSec;
    const double ViewPowerLimit = Slot ? Slot->PowerLimitW() :
        FRMUCRespawnRules::PowerLimit(View.SimStance.Modifiers().ChassisPowerLimitW, View.BuybackPowerTimer);
    const int32 ViewGold = TeamGold[FRMUCFieldRules::Index(Team)];
    auto Root = MakeShared<FJsonObject>();
    Root->SetBoolField(TEXT("available"), true);
    Root->SetBoolField(TEXT("friendly_red"), bViewRed);

    auto GS = MakeShared<FJsonObject>();
    GS->SetNumberField(TEXT("game_progress"), static_cast<int32>(GameProgress));
    GS->SetNumberField(TEXT("stage_remain_time"), FMath::RoundToInt(StageRemainSeconds));
    Root->SetObjectField(TEXT("game_status"), GS);

    auto HP = MakeShared<FJsonObject>();
    HP->SetNumberField(TEXT("red_1_robot_hp"), Red1Hp);
    HP->SetNumberField(TEXT("red_2_robot_hp"), Red2Hp);
    HP->SetNumberField(TEXT("red_3_robot_hp"), Red3Hp);
    HP->SetNumberField(TEXT("red_4_robot_hp"), Red4Hp);
    HP->SetNumberField(TEXT("red_7_robot_hp"), Competitor(FieldTeam::Red).Hp);
    HP->SetNumberField(TEXT("red_outpost_hp"), FieldRules.Get(FieldTeam::Red).OutpostHp);
    HP->SetNumberField(TEXT("red_base_hp"), FieldRules.Get(FieldTeam::Red).BaseHp);
    HP->SetNumberField(TEXT("blue_1_robot_hp"), Blue1Hp);
    HP->SetNumberField(TEXT("blue_2_robot_hp"), Blue2Hp);
    HP->SetNumberField(TEXT("blue_3_robot_hp"), Blue3Hp);
    HP->SetNumberField(TEXT("blue_4_robot_hp"), Blue4Hp);
    HP->SetNumberField(TEXT("blue_7_robot_hp"), Competitor(FieldTeam::Blue).Hp);
    HP->SetNumberField(TEXT("blue_outpost_hp"), FieldRules.Get(FieldTeam::Blue).OutpostHp);
    HP->SetNumberField(TEXT("blue_base_hp"), FieldRules.Get(FieldTeam::Blue).BaseHp);
    Root->SetObjectField(TEXT("all_robot_hp"), HP);

    auto RS = MakeShared<FJsonObject>();
    RS->SetNumberField(TEXT("robot_id"), ViewRobotId);
    RS->SetNumberField(TEXT("robot_level"), Slot ? Slot->Level() : 1);
    RS->SetNumberField(TEXT("experience"), View.ExperienceTenths / 10.0);
    RS->SetNumberField(TEXT("current_hp"), View.Hp);
    RS->SetNumberField(TEXT("maximum_hp"), ViewMaxHp);
    RS->SetNumberField(TEXT("shooter_barrel_cooling_value"), FMath::RoundToInt(ViewCooling));
    RS->SetNumberField(TEXT("shooter_barrel_heat_limit"), FMath::RoundToInt(ViewHeatLimit));
    RS->SetNumberField(TEXT("shooter_17mm_1_barrel_heat"), FMath::RoundToInt(View.BarrelHeat));
    if (View.LastDeductionReason == ERMUCHpDeductionReason::Dart)
        RS->SetStringField(TEXT("hp_deduction_source"), TEXT("dart"));
    else
    {
        RS->SetNumberField(TEXT("armor_id"), View.LastArmorId);
        RS->SetNumberField(TEXT("hp_deduction_reason"), static_cast<int32>(View.LastDeductionReason));
    }
    RS->SetNumberField(TEXT("projectile_allowance_17mm"), View.ProjectileAllowance17mm);
    RS->SetNumberField(TEXT("remaining_gold_coin"), ViewGold);
    const bool bDartDeduction = View.LastDeductionReason == ERMUCHpDeductionReason::Dart;
    RS->SetBoolField(TEXT("is_hp_deduced"), View.bHpDeducedThisStep && !bDartDeduction);
    RS->SetBoolField(TEXT("is_dart_hp_deduced"), View.bHpDeducedThisStep && bDartDeduction);
    if (Robot)
    {
        const FVector Pos = UeCmToRosMeters(Robot->GetActorLocation());
        RS->SetNumberField(TEXT("pos_x"), Pos.X);
        RS->SetNumberField(TEXT("pos_y"), Pos.Y);
        RS->SetNumberField(TEXT("pos_z"), Pos.Z);
        RS->SetNumberField(TEXT("yaw_rad"), -FMath::DegreesToRadians(Robot->GetActorRotation().Yaw));
    }
    Root->SetObjectField(TEXT("robot_status"), RS);

    auto EV = MakeShared<FJsonObject>();
    EV->SetNumberField(TEXT("non_overlapping_supply_zone"), View.EvNonOverlapSupply);
    EV->SetNumberField(TEXT("overlapping_supply_zone"), View.EvOverlapSupply);
    EV->SetNumberField(TEXT("supply_zone"), View.EvSupplyZone);
    EV->SetNumberField(TEXT("small_energy"), View.EvSmallEnergy);
    EV->SetNumberField(TEXT("big_energy"), View.EvBigEnergy);
    EV->SetNumberField(TEXT("central_highland"), View.EvCentralHighland);
    EV->SetNumberField(TEXT("trapezoidal_highland"), View.EvTrapezoidalHighland);
    EV->SetNumberField(TEXT("center_gain_zone"), View.EvCenterGainZone);
    Root->SetObjectField(TEXT("event_data"), EV);

    auto BF = MakeShared<FJsonObject>();
    BF->SetNumberField(TEXT("recovery_buff"), View.BuffRecovery);
    BF->SetNumberField(TEXT("cooling_buff"), View.BuffCooling);
    BF->SetNumberField(TEXT("cooling_buff_multiplier"), View.BuffCoolingMultiplier);
    BF->SetNumberField(TEXT("defence_buff"), View.BuffDefence);
    BF->SetNumberField(TEXT("vulnerability_buff"), View.BuffVulnerability);
    BF->SetNumberField(TEXT("radar_mark_progress"), View.RadarMarkProgress);
    BF->SetNumberField(TEXT("radar_vulnerability_buff"), View.RadarVulnerabilityPercent);
    BF->SetNumberField(TEXT("attack_buff"), View.BuffAttack);
    BF->SetNumberField(TEXT("remaining_energy"), View.BuffRemainingEnergy);
    Root->SetObjectField(TEXT("buff"), BF);

    auto RF = MakeShared<FJsonObject>();
    RF->SetBoolField(TEXT("base_gain_point"), View.bRfidBase);
    RF->SetBoolField(TEXT("friendly_central_highland_upper_gain_point"), View.bRfidCentralHighland);
    RF->SetBoolField(TEXT("friendly_fortress_gain_point"), View.bRfidFortress);
    RF->SetBoolField(TEXT("friendly_outpost_gain_point"), View.bRfidOutpost);
    RF->SetBoolField(TEXT("friendly_supply_zone_non_exchange"), View.bRfidSupplyNonExchange);
    RF->SetBoolField(TEXT("friendly_supply_zone_exchange"), View.bRfidSupplyExchange);
    RF->SetBoolField(TEXT("center_gain_point"), View.bRfidCenterGain);
    Root->SetObjectField(TEXT("rfid_status"), RF);

    Root->SetNumberField(TEXT("chassis_power_w"), View.ChassisPowerW);
    Root->SetNumberField(TEXT("chassis_power_limit_w"), ViewPowerLimit);
    Root->SetNumberField(TEXT("chassis_buffer_energy_j"), View.ChassisBufferEnergyJ);
    Root->SetObjectField(TEXT("field_devices"), FieldDeviceState(Slot));
    Root->SetBoolField(TEXT("chassis_powered"), IsChassisPoweredFor(Robot));
    {
        static const TCHAR* Stances[] = {TEXT("MOVE"), TEXT("ATTACK"), TEXT("DEFENSE")};
        Root->SetStringField(TEXT("sentry_stance"), Stances[static_cast<int32>(View.SimStance.Current)]);
        Root->SetNumberField(TEXT("stance_cooldown_seconds"), View.SimStance.CooldownRemainingSec);
    }
    Root->SetBoolField(TEXT("fpv_video_cut"), IsFpvVideoCutFor(Robot));
    Root->SetBoolField(TEXT("shooter_locked"), View.ShooterLocked());
    Root->SetBoolField(TEXT("weak"), View.IsWeak());
    Root->SetBoolField(TEXT("weak_until_gain_card"), View.bNaturalRespawnWeak);
    Root->SetNumberField(TEXT("weak_seconds"), View.WeakTimer);
    Root->SetNumberField(TEXT("invulnerable_seconds"), View.InvulnerableTimer);
    Root->SetNumberField(TEXT("respawn_elapsed_seconds"), View.RespawnTimer);
    Root->SetNumberField(TEXT("respawn_required_seconds"), View.OwnRespawnDuration);
    Root->SetNumberField(TEXT("buyback_count"), View.OwnBuybackCount);
    Root->SetNumberField(TEXT("buyback_gold_cost"), FRMUCRespawnRules::PaidCost(MatchElapsedSeconds, Slot ? Slot->Level() : 1));
    Root->SetNumberField(TEXT("dart_blackout_remaining_s"), (bViewRed ? BlueDart : RedDart).OpponentBlackoutRemaining());
    Root->SetNumberField(TEXT("buyback_power_seconds"), View.BuybackPowerTimer);
    Root->SetNumberField(TEXT("shots_fired"), View.TotalShotsFired);
    Root->SetNumberField(TEXT("hits_landed"), View.TotalHitsLanded);
    return Root;
}

// =============================================================================
// RHINE LAB TRANSPARENT SCI-FI 3D HUD BRIDGE -> GPU SBackgroundBlur + 3D SLATE RIG
// Toggle live at runtime with F11 (Default ON) | Test Console: F10
// =============================================================================
void ARMUCGameReferee::DrawRhineLab3DHud(AHUD* Hud, UCanvas* Canvas, double GyroRadS, bool bManualAimLocked) const
{
    UWorld* World = GetWorld();
    if (!World) return;
    if (!Rhine3DHud.IsValid())
    {
        Rhine3DHud = MakeUnique<FRhine3DHudController>();
    }
    Rhine3DHud->SetEnabled(World, true);

    FRhine3DHudState St;
    St.bFriendlyRed = bFriendlyRed;
    St.StageRemainSeconds = static_cast<float>(HudClockSeconds());
    St.MatchPhaseText = (GameProgress == ERMUCGameProgress::Running) ? TEXT("比赛中")
        : ((GameProgress == ERMUCGameProgress::CountDown) ? TEXT("倒计时")
        : ((GameProgress == ERMUCGameProgress::GameOver) ? TEXT("比赛结束") : TEXT("待机准备")));
    const RmUi::FClientRuneStatus RuneClient = RmUi::ClientRuneStatus(RuneRules, GameProgress, MatchElapsedSeconds,
        bFriendlyRed, IsOwnAlive(), FieldVisuals.IsRuneReady());
    St.RuneClientText = RuneClient.Text;
    St.bRuneClientAvailable = RuneClient.bAvailable;

    const FRMUCDartStation& OwnDart = bFriendlyRed ? RedDart : BlueDart;
    const FRMUCDartStation& OpponentDart = bFriendlyRed ? BlueDart : RedDart;
    const auto DartGateText = [](ERMUCDartState Gate)
    {
        switch (Gate)
        {
        case ERMUCDartState::Closed: return TEXT("关闭");
        case ERMUCDartState::SelfCheck: return TEXT("自检");
        case ERMUCDartState::Opening: return TEXT("开启中");
        case ERMUCDartState::Open: return TEXT("已打开");
        case ERMUCDartState::Closing: return TEXT("关闭中");
        case ERMUCDartState::Cooldown: return TEXT("冷却中");
        case ERMUCDartState::Offline: return TEXT("离线");
        }
        return TEXT("未知");
    };
    const auto DartTargetText = [](ERMUCDartTarget Target)
    {
        switch (Target)
        {
        case ERMUCDartTarget::Outpost: return TEXT("前哨站");
        case ERMUCDartTarget::FixedBase: return TEXT("基地固定目标");
        case ERMUCDartTarget::RandomFixedBase: return TEXT("基地随机固定目标");
        case ERMUCDartTarget::RandomMovingBase: return TEXT("基地随机移动目标");
        case ERMUCDartTarget::LateMovingBase: return TEXT("基地末端移动目标");
        }
        return TEXT("未知");
    };
    St.DartClientText = FString::Printf(TEXT("闸门 %s   目标 %s   余弹 %d   开门 %d 次"),
        DartGateText(OwnDart.State()), DartTargetText(OwnDart.Target()), OwnDart.DartsRemaining(), OwnDart.AvailableChances());
    const auto SuppressionSeconds = [](const FRMUCDartStation& Source, ERMUCDartTarget Site)
    {
        return FMath::CeilToInt(Source.GainPointSuppressionRemaining(Site));
    };
    St.DartSuppressionText = FString::Printf(TEXT("增益点压制  己方 基地%d秒·前哨%d秒  敌方 基地%d秒·前哨%d秒"),
        SuppressionSeconds(OpponentDart, ERMUCDartTarget::FixedBase),
        SuppressionSeconds(OpponentDart, ERMUCDartTarget::Outpost),
        SuppressionSeconds(OwnDart, ERMUCDartTarget::FixedBase),
        SuppressionSeconds(OwnDart, ERMUCDartTarget::Outpost));

    St.RedBaseHp          = FieldRules.Get(FieldTeam::Red).BaseHp;
    St.BlueBaseHp         = FieldRules.Get(FieldTeam::Blue).BaseHp;
    St.BaseMaxHp          = BaseMaxHp;
    St.bRedBaseProtected  = FieldRules.BaseProtected(FieldTeam::Red);
    St.bBlueBaseProtected = FieldRules.BaseProtected(FieldTeam::Blue);
    St.bRedBaseLargeArmorExposed = FieldVisuals.IsBaseLargeArmorExposed(true);
    St.bBlueBaseLargeArmorExposed = FieldVisuals.IsBaseLargeArmorExposed(false);

    auto FillOutpost = [this](FieldTeam Site, ERMUCFieldZoneSide ZoneSide, FRhine3DOutpostState& Out)
    {
        const auto& SideState = FieldRules.Get(Site);
        Out.Hp             = SideState.OutpostHp;
        Out.MaxHp          = OutpostMaxHp;
        Out.bOwnerRed      = (SideState.OutpostOwner == FieldTeam::Red);
        Out.bControllerRed = (SideState.OutpostControl.Controller == FieldTeam::Red);
        Out.bFullControl   = SideState.OutpostControl.bFull;
        Out.TransitionPct  = FMath::Clamp(
            static_cast<float>(SideState.OutpostControl.TransitionSeconds / FRMUCFieldRules::ControlTransitionSeconds),
            0.0f, 1.0f);
        Out.PhaseLabel     = FString(OutpostControlPhase(Site)).ToUpper();
        const auto FillContour = [&](ERMUCFieldZoneKind Kind, TArray<FVector2f>& Points)
        {
            if (const FRMUCFieldZone* Zone = FieldZones.Find(Kind, ZoneSide))
            {
                Points.Reserve(Zone->OuterM.Num());
                for (const FVector2D& Pt : Zone->OuterM)
                    Points.Add(FVector2f(static_cast<float>(-Pt.X), static_cast<float>(-Pt.Y)));
            }
        };
        FillContour(ERMUCFieldZoneKind::Outpost, Out.ZonePolyArena);
        FillContour(ERMUCFieldZoneKind::CentralHighland, Out.HighlandPolyArena);
        if (!Out.ZonePolyArena.IsEmpty())
        {
            // Center the tower ring right on the real CAD outpost tower inside the C-notch (+/-3.06, +/-3.89 ROS)
            const float Sign = (ZoneSide == ERMUCFieldZoneSide::Red) ? 1.0f : -1.0f;
            Out.ArenaX = -3.06f * Sign;
            Out.ArenaY = -3.89f * Sign;
            Out.bHasMapPos = true;
        }
    };
    FillOutpost(FieldTeam::Red, ERMUCFieldZoneSide::Red, St.RedOutpost);
    FillOutpost(FieldTeam::Blue, ERMUCFieldZoneSide::Blue, St.BlueOutpost);
    St.MinimapTexture = TexMinimap;

    // RMUC 2027 V1.0.0 Ground Roster: 4 active units (重装H1=400, 步兵I3/I4=200, 哨兵S7=400)
    const TCHAR* Codes[4] = { TEXT("重装H1"), TEXT("步兵I3"), TEXT("步兵I4"), TEXT("哨兵S7") };
    const int32 RHps[4]  = { Red1Hp, Red3Hp, Red4Hp, Competitor(FieldTeam::Red).Hp };
    const int32 BHps[4]  = { Blue1Hp, Blue3Hp, Blue4Hp, Competitor(FieldTeam::Blue).Hp };
    int32 MaxHps[2][4] = {{400, 200, 200, SentryMaxHp}, {400, 200, 200, SentryMaxHp}};
    for (const FMatchRobotSlot& Slot : MatchRobots)
        if (Slot.IsInfantry()) MaxHps[FRMUCFieldRules::Index(Slot.Team)][Slot.RobotNumber - 2] = Slot.MaxHp();
    const int32 OwnCardIdx = (PrimaryRobotNumber == 3) ? 1 : ((PrimaryRobotNumber == 4) ? 2 : 3);
    St.RedUnits.Reserve(4);
    St.BlueUnits.Reserve(4);
    for (int32 I = 0; I < 4; ++I)
    {
        FRhine3DRobotUnitState RU; RU.Code = Codes[I]; RU.Hp = RHps[I]; RU.MaxHp = MaxHps[0][I]; RU.bIsOwnUnit = (I == OwnCardIdx && bFriendlyRed);
        St.RedUnits.Add(RU);
        FRhine3DRobotUnitState BU; BU.Code = Codes[I]; BU.Hp = BHps[I]; BU.MaxHp = MaxHps[1][I]; BU.bIsOwnUnit = (I == OwnCardIdx && !bFriendlyRed);
        St.BlueUnits.Add(BU);
    }

    St.OwnHp = GetOwnHp();
    St.OwnMaxHp = GetOwnMaxHp();
    St.OwnRobotNumber = PrimaryRobotNumber;
    St.OwnLevel = OwnSlot() ? OwnSlot()->Level() : 1;
    St.OwnTeamLevelCap = GetTeamLevelCap(bFriendlyRed);
    St.OwnExperienceTenths = Own().ExperienceTenths;
    St.RedGold = TeamGold[0];
    St.BlueGold = TeamGold[1];
    St.RedTechCoreLevel = TechCoreRules.Get(0).MaxCompletedLevel;
    St.BlueTechCoreLevel = TechCoreRules.Get(1).MaxCompletedLevel;
    St.RedTechCoreCoinsPer10s = TechCoreRules.Get(0).CoinsPer10s;
    St.BlueTechCoreCoinsPer10s = TechCoreRules.Get(1).CoinsPer10s;
    St.RedTeamLevelCap = TechCoreRules.TeamLevelCap(0);
    St.BlueTeamLevelCap = TechCoreRules.TeamLevelCap(1);
    St.RedPermanentDefencePct = TechCoreRules.PermanentDefencePercent(0);
    St.BluePermanentDefencePct = TechCoreRules.PermanentDefencePercent(1);
    St.bOwnAlive = IsOwnAlive();
    St.Ammo17mm = Own().ProjectileAllowance17mm;
    St.MuzzleSpeedMs = static_cast<float>(LaunchSpeedCmS * 0.01);
    St.BarrelHeatPct = FMath::Clamp(static_cast<float>(Own().BarrelHeat / FMath::Max(1.0, GetOwnHeatLimit())), 0.0f, 1.0f);
    St.SupercapPct   = FMath::Clamp(static_cast<float>(Own().ChassisBufferEnergyJ / 60.0), 0.0f, 1.0f);

    double GimYaw = 0.0, GimPitch = 0.0;
    if (Rig) Rig->GetGimbalAngles(GimYaw, GimPitch);
    St.GimbalYawRad   = static_cast<float>(GimYaw);
    St.GimbalPitchRad = static_cast<float>(GimPitch);
    St.GyroRadS       = static_cast<float>(GyroRadS);

    // Only reflect genuine local human vehicle manual-aim vision lock; never leak autonomous sentry
    // pre-aim/lock or ground-truth EnemyRig dot-product checks into human seats.
    const bool bShowLocalAutoAim = IsLocalHumanVehicleSeat() && bManualAimLocked;
    St.bAutoAimLocked = bShowLocalAutoAim;
    St.LockTargetDistM = 0.0f;
    St.LockTargetLabel = bShowLocalAutoAim ? TEXT("ARMOR-LOCK") : FString();

    St.TotalShotsFired = Own().TotalShotsFired;
    St.OwnHitFlash     = static_cast<float>(Own().OwnHitHudFlash);
    St.LastArmorId     = Own().LastArmorId;
    St.HitConfirmFlash = static_cast<float>(Own().HitConfirmHudFlash);
    St.LastHitDamage   = Own().LastHitDamageShown;

    uint8 Mask = 0;
    if (IsChassisPowered()) Mask |= (1 << 0);
    if (!IsFpvVideoCut()) Mask |= (1 << 1);
    Mask |= (1 << 2) | (1 << 4);
    if (!IsShooterLocked()) Mask |= (1 << 3);
    if (St.bOwnAlive) Mask |= (1 << 5);
    if (IsChassisPowered() && Own().ChassisBufferEnergyJ > 5.0) Mask |= (1 << 6);
    St.ModuleStatusMask = Mask;

    St.bFpvVideoCut           = IsFpvVideoCut();
    St.bOverheatMatchLocked   = Own().bOverheatMatchLocked;
    St.OverspeedLockSeconds   = static_cast<float>(Own().OverspeedLockTimer);
    St.bOverspeedMatchLocked  = Own().bOverspeedMatchLocked;
    St.ChassisPowerCutSeconds = static_cast<float>(Own().ChassisPowerCutTimer);
    St.RespawnProgress        = (!St.bOwnAlive && Own().OwnRespawnDuration > 0.1)
        ? FMath::Clamp(static_cast<float>(Own().RespawnTimer / Own().OwnRespawnDuration), 0.0f, 1.0f) : 0.0f;
    St.RespawnRemainSeconds   = !St.bOwnAlive ? FMath::Max(0.0f, static_cast<float>(Own().OwnRespawnDuration - Own().RespawnTimer)) : 0.0f;
    St.BuybackGoldCost        = GetInstantRespawnCost();
    St.RemainingGold          = TeamGold[FRMUCFieldRules::Index(FriendlyTeam())];
    St.WeakRemainSeconds      = static_cast<float>(Own().WeakTimer);
    St.bWeakUntilGainCard      = Own().bNaturalRespawnWeak;
    St.InvulnerableRemainSeconds = static_cast<float>(Own().InvulnerableTimer);

    const auto OwnTeam = FriendlyTeam();
    const auto EnemyTeam = FRMUCFieldRules::Other(OwnTeam);
    const unsigned OwnIndex = FRMUCFieldRules::Index(OwnTeam);
    const unsigned EnemyIndex = FRMUCFieldRules::Index(EnemyTeam);
    const bool bShowLocalVehicleBuffs = !bCommanderSeatActive && !bDartOnlyTestMode &&
        (!bPhysicalMatch || IsLocalHumanVehicleSeat());

    // Populate Rhine Lab custom Commander / Dart-Only Console fields
    St.bCommanderMode = (bCommanderSeatActive || bDartOnlyTestMode);
    St.bDartOnlyMode = bDartOnlyTestMode;

    if (!bShowLocalVehicleBuffs)
    {
        // Strictly prevent autonomous sentry hit/buff/zone UI from leaking into Commander or non-piloted seats.
        St.OwnHitFlash = 0.0f;
        St.HitConfirmFlash = 0.0f;
        St.bBuffHeal = false;
        St.bBuffArmor = false;
        St.bBuffCooling = false;
        St.bBuffPower = false;
        St.ZoneStatusText.Reset();
        St.TraversalBuffText.Reset();
    }
    else
    {
    const auto& OwnPoints = OwnSlot() ? OwnSlot()->PointEffects : FieldPointEffects[OwnIndex];
    const auto& OwnContacts = OwnSlot() ? OwnSlot()->PhysicalContacts : FieldPhysicalContacts[OwnIndex];
    St.bBuffHeal    = (Own().BuffRecovery > 0);
    St.bBuffArmor   = (Own().BuffDefence > 0);
    St.bBuffCooling = (Own().BuffCoolingMultiplier > 1.05) || (OwnPoints.FortressCoolingBonus > 0);
    St.bBuffPower   = (Own().EnergyBuffTimer > 0.0);
    St.BuffRecoveryPct = Own().BuffRecovery;
    St.BuffDefencePct  = Own().BuffDefence;
    St.BuffCoolingMult = static_cast<float>(Own().BuffCoolingMultiplier);
    St.FortressCoolingBonus = OwnPoints.FortressCoolingBonus;
    St.RemoteHealCost = FRMUCSupplyRules::RemoteHealCost(MatchElapsedSeconds);
    St.bRemoteHealAvailable = St.bOwnAlive &&
        Own().OwnLogistics.CheckRemoteHeal(true, TeamGold[OwnIndex], MatchElapsedSeconds) == FRMUCSupplyRules::EPurchase::Accepted;
    St.bRemoteHealPending = Own().OwnLogistics.HasPendingRemoteHeal();
    St.RemoteHealRemainS = static_cast<float>(Own().OwnLogistics.PendingRemoteHealRemaining(MatchElapsedSeconds));

    if (const FMatchRobotSlot* Self = OwnSlot(); Self && St.bOwnAlive && Self->HighlandTraversal.HasEffect(MatchElapsedSeconds))
    {
        const bool bStacked = Self->HighlandTraversal.HasStackedDefence(MatchElapsedSeconds);
        const double DefRem = Self->HighlandTraversal.DefenceRemaining(MatchElapsedSeconds);
        const double CoolRem = Self->HighlandTraversal.CoolingRemaining(MatchElapsedSeconds);
        St.bTraversalStacked = bStacked;
        St.bTraversalCooling = CoolRem > 0.01;
        if (bStacked && CoolRem > 0.01)
        {
            St.TraversalBuffText = FString::Printf(TEXT("双地形跨越叠加 // 防御 -50%% %.1fs · 1.5x冷却 %.0fs"), DefRem, CoolRem);
        }
        else if (bStacked)
        {
            St.TraversalBuffText = FString::Printf(TEXT("双地形跨越叠加 // 防御 -50%% · 剩余 %.1fs"), DefRem);
        }
        else if (CoolRem > 0.01)
        {
            St.TraversalBuffText = FString::Printf(TEXT("穿越隧道增益 // 1.5x 热量冷却 · 剩余 %.0fs"), CoolRem);
        }
        else if (DefRem > 0.01)
        {
            const TCHAR* KindLabel = Self->HighlandTraversal.RemainingOf(ERMUCTerrainBuffKind::LeapTunnel, MatchElapsedSeconds) > 0.01
                ? TEXT("跨越隧道")
                : (Self->HighlandTraversal.RemainingOf(ERMUCTerrainBuffKind::Road, MatchElapsedSeconds) > 0.01
                    ? TEXT("公路跨越") : TEXT("高地跨越"));
            St.TraversalBuffText = FString::Printf(TEXT("%s增益 // 防御 -25%% · 剩余 %.1fs"), KindLabel, DefRem);
        }
    }

    if (OwnPoints.bFortress)
    {
        St.ZoneStatusText = FString::Printf(TEXT("堡垒增益激活  //  防御 -50%%  冷却 +%d  储备弹量 %d"),
            OwnPoints.FortressCoolingBonus, Own().OwnLogistics.FortressReserve(OwnPoints));
        St.bZoneStatusLocked = false;
    }
    else if (OwnPoints.bEnemyFortress)
    {
        const auto& Enemy = FieldRules.Get(EnemyTeam);
        St.ZoneStatusText = Enemy.bBaseArmorOpen
            ? TEXT("敌方堡垒  //  对方基地护甲已展开")
            : FString::Printf(TEXT("敌方堡垒  //  易伤 +100%%  开甲 %.1f / %.0f 秒"),
                Enemy.ArmorActivationSeconds, FRMUCFieldRules::EnemyFortressActivationSeconds);
    }
    else if (OwnContacts[OwnIndex].Fortress.value_or(false))
    {
        St.ZoneStatusText = TEXT("己方堡垒待机  //  己方前哨阵地失去控制后解锁");
        St.bZoneStatusLocked = true;
    }
    else if (OwnContacts[EnemyIndex].Fortress.value_or(false))
    {
        const double TimeToUnlock = FRMUCFieldRules::EnemyFortressUnlockSeconds - MatchElapsedSeconds;
        St.ZoneStatusText = TimeToUnlock > 0.0
            ? FString::Printf(TEXT("敌方堡垒待机  //  %d 秒后可争夺，需控制敌方前哨阵地"), FMath::CeilToInt(TimeToUnlock))
            : TEXT("敌方堡垒待机  //  需控制敌方前哨阵地");
        St.bZoneStatusLocked = true;
    }
    else if (OwnPoints.bBase)
    {
        St.ZoneStatusText = TEXT("基地增益区  //  防御 -50%");
        St.bZoneStatusLocked = false;
    }
    else if (OwnPoints.bVantage)
    {
        St.ZoneStatusText = TEXT("制高点增益区  //  防御 -50%");
        St.bZoneStatusLocked = false;
    }
    else if (OwnPoints.bCentralHighland)
    {
        St.ZoneStatusText = TEXT("中央高地增益区  //  防御 -25%  前哨控制联动");
        St.bZoneStatusLocked = false;
    }
    else if (OwnPoints.bSupply)
    {
        St.ZoneStatusText = TEXT("补给区  //  持续回血 + 按 F 领弹/买弹(10发)");
        St.bZoneStatusLocked = false;
    }
    else if (OwnPoints.bOutpost)
    {
        St.ZoneStatusText = OwnPoints.bFullOutpost
            ? TEXT("前哨站阵地  //  已完全控制")
            : TEXT("前哨站增益点  //  参与阵地争夺");
        St.bZoneStatusLocked = false;
    }
    } // end bShowLocalVehicleBuffs

    St.BannerEventText  = BannerEventText;
    St.BannerEventTimer = static_cast<float>(BannerEventTimer);
    St.BroadcastFeed    = StructuredBroadcasts;
    const double BlackoutRem = GetOwnDartBlackoutRemaining();
    St.bDartBlackoutActive = BlackoutRem > 0.0;
    St.DartBlackoutRemainS = static_cast<float>(BlackoutRem);
    if (St.bCommanderMode)
    {
        const auto& OwnDartSt = bFriendlyRed ? RedDart : BlueDart;
        const auto& OwnFlight = DartFlights[bFriendlyRed ? 0 : 1];
        St.CommanderCameraLabel = CommanderCameraLabel;
        const TCHAR* GateCn = OwnDartSt.State() == ERMUCDartState::Open ? TEXT("已开启")
            : (OwnDartSt.State() == ERMUCDartState::Opening ? TEXT("开启中")
            : (OwnDartSt.State() == ERMUCDartState::Closing ? TEXT("关闭中")
            : (OwnDartSt.State() == ERMUCDartState::Cooldown ? TEXT("冷却中") : TEXT("已关闭"))));
        St.CommanderGateText = FString::Printf(TEXT("%s (%.0f%%)"), GateCn, OwnDartSt.GateOpenFraction() * 100.0);
        const TCHAR* TargetCn = OwnDartSt.Target() == ERMUCDartTarget::Outpost ? TEXT("前哨站 (1000)")
            : (OwnDartSt.Target() == ERMUCDartTarget::FixedBase ? TEXT("基地固定目标 (200)")
            : (OwnDartSt.Target() == ERMUCDartTarget::RandomFixedBase ? TEXT("基地随机固定目标 (300)")
            : (OwnDartSt.Target() == ERMUCDartTarget::RandomMovingBase ? TEXT("基地随机移动目标 (800)") : TEXT("基地末端移动目标 (1250)"))));
        St.CommanderTargetText = TargetCn;
        St.CommanderLaserFilterText = OwnFlight.LaserFilterLabel;
        St.CommanderLaserSlantM = static_cast<float>(OwnFlight.LaserSlantDistM);
        St.CommanderDartPullPct = static_cast<float>(OwnFlight.TargetPullFraction);
        St.CommanderDartYawDeg = static_cast<float>(OwnFlight.CurrentYawOffsetDeg);
        St.CommanderDartSpeedMps = static_cast<float>(OwnFlight.PlannedLaunchSpeedMps);
        St.CommanderDartsRemaining = OwnDartSt.DartsRemaining();
        St.bCommanderGuidanceLocked = OwnFlight.PhysicsState.bGuidanceLocked;
        St.CommanderRudderDeg = static_cast<float>(OwnFlight.PhysicsState.RudderAngleDeg);
        St.CommanderLastShotText = OwnFlight.TotalShotsFired == 0
            ? TEXT("尚无发射记录")
            : FString::Printf(TEXT("%s | dY %+.1fcm dZ %+.1fcm | 命中 %d/%d"),
                OwnFlight.bLastShotHit ? TEXT("命中") : TEXT("脱靶"),
                OwnFlight.LastImpactErrorCm.Y, OwnFlight.LastImpactErrorCm.Z,
                OwnFlight.TotalShotsHit, OwnFlight.TotalShotsFired);
        St.CommanderFriendlyRows.Reset();
        int32 KeyNum = 1;
        static constexpr int32 RowOrder[3] = { 7, 3, 4 };
        for (int32 WantedNum : RowOrder)
        {
            for (const FMatchRobotSlot& Slot : MatchRobots)
            {
                if (Slot.Team != OwnTeam || Slot.RobotNumber != WantedNum) continue;
                const TCHAR* RoleCn = Slot.RobotNumber == 7 ? TEXT("S7 哨兵")
                    : (Slot.RobotNumber == 3 ? TEXT("I3 步兵") : TEXT("I4 步兵"));
                St.CommanderFriendlyRows.Add(FString::Printf(TEXT("[%d] %s  HP %3d/%3d  弹量 %3d"),
                    KeyNum++, RoleCn, Slot.State.Hp, Slot.MaxHp(), Slot.State.ProjectileAllowance17mm));
                break;
            }
        }
    }

    // RMUC 2027 §5.7.4 Game-ified Radar HUD Telemetry
    {
        const auto& OwnRad = RadarRules.Teams[bFriendlyRed ? 0 : 1];
        const auto& EnemyRad = RadarRules.Teams[bFriendlyRed ? 1 : 0];
        St.bCommanderRadarStandView = St.bCommanderMode && CommanderCameraLabel.Contains(TEXT("雷达高台"));
        St.FriendlyRadarDoubleVulnCharges = OwnRad.DoubleVulnCharges;
        St.FriendlyRadarDoubleVulnUsed = OwnRad.DoubleVulnUsed;
        St.FriendlyRadarDoubleVulnEarned = OwnRad.TotalDoubleVulnEarned;
        St.bFriendlyRadarDoubleVulnExhausted = RadarRules.IsDoubleVulnExhausted(bFriendlyRed);
        St.FriendlyRadarDoubleVulnAccumS = static_cast<float>(OwnRad.DoubleVulnAccumSec);
        St.FriendlyRadarDoubleVulnActiveS = static_cast<float>(OwnRad.ActiveDoubleVulnSec);
        St.FriendlyRadarJammerLevel = OwnRad.JammerLevel;
        St.FriendlyRadarJammerCooldownS = static_cast<float>(OwnRad.JammerCooldownSec);
        St.FriendlyRadarCounterCooldownS = static_cast<float>(OwnRad.CounterCooldownSec);
        St.EnemyRadarJammerLevel = EnemyRad.JammerLevel;
        St.EnemyRadarDoubleVulnActiveS = static_cast<float>(EnemyRad.ActiveDoubleVulnSec);
        St.bFriendlyRadarSuppressed = RadarRules.IsRadarSuppressed(bFriendlyRed);
        St.bEnemyRadarSuppressed = RadarRules.IsRadarSuppressed(!bFriendlyRed);
        St.OwnEnemyRadarMarkProgress = static_cast<float>(Own().RadarMarkProgress);
        St.OwnRadarVulnPct = Own().RadarVulnerabilityPercent;
        St.bDecryptActive = St.bCommanderMode && CommanderDecryptPuzzle.bActive;
        if (St.bDecryptActive)
        {
            const auto& Pz = CommanderDecryptPuzzle;
            St.DecryptStage = Pz.Stage;
            St.DecryptMode = static_cast<int32>(Pz.Mode);
            St.DecryptTimeRemainS = static_cast<float>(Pz.TimeRemainSec);
            St.DecryptTimeLimitS = static_cast<float>(Pz.TimeLimitSec);
            St.DecryptErrorFlashS = static_cast<float>(Pz.ErrorFlashSec);
            St.DecryptSeqLen = Pz.SeqLen;
            St.DecryptSeqIndex = Pz.SeqIndex;
            St.DecryptSeqArrows.SetNum(Pz.SeqLen);
            St.DecryptSeqInverted.SetNum(Pz.SeqLen);
            for (int32 K = 0; K < Pz.SeqLen; ++K)
            {
                St.DecryptSeqArrows[K] = Pz.SeqArrows[K];
                St.DecryptSeqInverted[K] = Pz.SeqInverted[K] ? 1 : 0;
            }
            St.DecryptPhaseNeeded = Pz.PhaseLayersNeeded;
            St.DecryptPhaseLocked = Pz.PhaseLayersLocked;
            St.DecryptPhaseCursor = static_cast<float>(Pz.PhaseCursor);
            St.DecryptPhaseWinCenter = static_cast<float>(Pz.PhaseWindowCenter);
            St.DecryptPhaseWinWidth = static_cast<float>(Pz.PhaseWindowWidth);
            St.DecryptFreqCount = Pz.FreqCount;
            St.DecryptFreqMaxLevel = Pz.FreqMaxLevel;
            St.DecryptFreqSelected = Pz.FreqSelected;
            St.bDecryptFreqRequiresConfirm = Pz.bFreqRequiresConfirm;
            St.bDecryptFreqAllAligned = Pz.AreAllFreqAligned();
            St.DecryptFreqCurrent.SetNum(Pz.FreqCount);
            St.DecryptFreqTarget.SetNum(Pz.FreqCount);
            St.DecryptFreqInverted.SetNum(Pz.FreqCount);
            for (int32 K = 0; K < Pz.FreqCount; ++K)
            {
                St.DecryptFreqCurrent[K] = Pz.FreqCurrent[K];
                St.DecryptFreqTarget[K] = Pz.FreqTarget[K];
                St.DecryptFreqInverted[K] = Pz.FreqInverted[K] ? 1 : 0;
            }
        }
        St.RadarEnemyRows.Reset();
        for (const FMatchRobotSlot& Slot : MatchRobots)
        {
            if (Slot.Team != EnemyTeam) continue;
            FRhine3DRadarTargetRow Row;
            const TCHAR* RoleCn = Slot.RobotNumber == 7 ? TEXT("S7 哨兵")
                : (Slot.RobotNumber == 3 ? TEXT("I3 步兵") : TEXT("I4 步兵"));
            Row.Code = RoleCn;
            Row.Progress = static_cast<float>(RadarRules.EnemyMarkProgress(bFriendlyRed, Slot.RobotNumber));
            Row.VulnPct = RadarRules.EffectiveVulnerabilityOnRobot(Slot.Team == FieldTeam::Red, Slot.RobotNumber);
            Row.bVisibleLos = RadarRules.IsEnemyVisibleLastScan(bFriendlyRed, Slot.RobotNumber);
            Row.bAlive = Slot.State.Hp > 0;
            St.RadarEnemyRows.Add(Row);
        }
    }

    auto WorldToArena = [](const FVector& LocCm, float& OutX, float& OutY)
    {
        const float RosX = static_cast<float>(LocCm.X * 0.01);
        const float RosY = static_cast<float>(-LocCm.Y * 0.01);
        OutX = FMath::Clamp(-RosX, -13.6f, 13.6f);
        OutY = FMath::Clamp(-RosY, -7.6f, 7.6f);
    };
    St.MapPins.Reserve(FMath::Max(4, MatchRobots.Num()));
    for (int32 Idx = 0; Idx < MatchRobots.Num(); ++Idx)
    {
        const FMatchRobotSlot& Slot = MatchRobots[Idx];
        const AVehicleRig* Vehicle = Slot.Vehicle.Get();
        if (!IsValid(Vehicle)) continue;
        const bool bIsEnemySlot = (Slot.Team != OwnTeam);
        const bool bEnemyMarked = bIsEnemySlot && RadarRules.IsEnemyMarkedOnMinimap(bFriendlyRed, Slot.RobotNumber);
        // Fog of war: Infantry & Sentry minimap hides unmarked enemy robots until friendly radar locks P >= 100.
        if (!St.bCommanderMode && bIsEnemySlot && !bEnemyMarked) continue;
        FRhine3DMapPin P;
        WorldToArena(Vehicle->GetActorLocation(), P.ArenaX, P.ArenaY);
        P.bIsRed = (Slot.Team == FieldTeam::Red);
        P.bIsSelf = (Idx == 0);
        P.Label = FString::FromInt(Slot.RobotNumber);
        P.bRadarMarked = bEnemyMarked;
        P.bRadarFriendlyTagged = !bIsEnemySlot && RadarRules.IsFriendlyTaggedOnMinimap(bFriendlyRed, Slot.RobotNumber);
        P.RadarMarkProgress = bIsEnemySlot
            ? static_cast<float>(RadarRules.EnemyMarkProgress(bFriendlyRed, Slot.RobotNumber)) : 0.0f;
        P.RadarVulnPct = bIsEnemySlot
            ? RadarRules.EffectiveVulnerabilityOnRobot(Slot.Team == FieldTeam::Red, Slot.RobotNumber) : 0;
        if (P.bIsSelf)
        {
            FVector GimbalFwd = Vehicle->GetActorForwardVector();
            if (USceneCaptureComponent2D* const* AimCam = Vehicle->GetCameras().Find(TEXT("aim_camera")); AimCam && *AimCam)
            {
                GimbalFwd = (*AimCam)->GetForwardVector();
            }
            else if (!Vehicle->GetCameras().IsEmpty())
            {
                if (USceneCaptureComponent2D* FirstCam = Vehicle->GetCameras().CreateConstIterator()->Value)
                {
                    GimbalFwd = FirstCam->GetForwardVector();
                }
            }
            P.HeadingRad = FMath::Atan2(static_cast<float>(GimbalFwd.Y), static_cast<float>(-GimbalFwd.X));
        }
        St.MapPins.Add(P);
    }

    // RMUC 2027 Autonomous Micro-Aerial Hangar Telemetry & Airborne Minimap Pins
    if (!bDartOnlyTestMode)
    {
        auto AerialStateCn = [](ERMUCAerialState S) -> const TCHAR*
        {
            switch (S)
            {
            case ERMUCAerialState::DockedReady:     return TEXT("待命");
            case ERMUCAerialState::Takeoff:         return TEXT("起飞");
            case ERMUCAerialState::OrbitPatrol:     return TEXT("巡飞");
            case ERMUCAerialState::DiveApproach:    return TEXT("切入");
            case ERMUCAerialState::DiveStrike:      return TEXT("俯冲");
            case ERMUCAerialState::PullUp:          return TEXT("拉起");
            case ERMUCAerialState::ReturningToBase: return TEXT("返航");
            case ERMUCAerialState::Recharging:      return TEXT("换电");
            case ERMUCAerialState::GroundedR48:     return TEXT("R48停");
            case ERMUCAerialState::GroundedR49:     return TEXT("R49停");
            default:                                return TEXT("待命");
            }
        };
        const int32 OwnT = bFriendlyRed ? 0 : 1;
        St.CommanderAerialRows.Reset();
        for (int32 I = 0; I < FRMUCAerialSystemRules::DronesPerTeam; ++I)
        {
            const FRMUCAerialDrone& D = AerialRules.Teams[OwnT].Drones[I];
            FRhine3DAerialDroneRow Row;
            Row.Code = FString::Printf(TEXT("A%d"), I + 1);
            Row.StateText = AerialStateCn(D.State);
            Row.BatteryPct = static_cast<float>(D.BatteryFraction());
            Row.bAirborne = D.IsAirborne();
            Row.bDiving = (D.State == ERMUCAerialState::DiveStrike || D.State == ERMUCAerialState::DiveApproach);
            Row.bGrounded = D.IsGrounded();
            Row.Hits = D.HitsLanded;
            St.CommanderAerialRows.Add(Row);
        }
        St.AerialMapPins.Reset();
        for (int32 T = 0; T < 2; ++T)
        {
            const bool bPinRed = (T == 0);
            if (!St.bCommanderMode && bPinRed != bFriendlyRed) continue;
            for (int32 I = 0; I < FRMUCAerialSystemRules::DronesPerTeam; ++I)
            {
                const FRMUCAerialDrone& D = AerialRules.Teams[T].Drones[I];
                if (!D.IsAirborne()) continue;
                FRhine3DAerialMapPin AP;
                WorldToArena(FVector(D.PosCm.X, D.PosCm.Y, D.PosCm.Z), AP.ArenaX, AP.ArenaY);
                AP.bIsRed = bPinRed;
                AP.bDiving = (D.State == ERMUCAerialState::DiveStrike || D.State == ERMUCAerialState::DiveApproach);
                AP.Label = FString::Printf(TEXT("A%d"), I + 1);
                St.AerialMapPins.Add(AP);
            }
        }
    }

    Rhine3DHud->UpdateFrame(World, St, World->GetDeltaSeconds());
}
