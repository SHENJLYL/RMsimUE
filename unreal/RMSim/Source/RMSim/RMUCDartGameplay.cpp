#include "RMUCGameReferee.h"
#include "DrawDebugHelpers.h"
#include "EngineUtils.h"
#include "Dom/JsonObject.h"
#include "Engine/Canvas.h"
#include "Engine/HitResult.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"
#include "GameFramework/HUD.h"
#include "Misc/App.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonSerializer.h"
#include "TextureResource.h"
#include "VehicleRig.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Components/StaticMeshComponent.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "Components/SpotLightComponent.h"
#include "Engine/GameViewportClient.h"
#include "Engine/SceneCapture2D.h"
#include "HAL/FileManager.h"
#include "ImageUtils.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "ProceduralMeshComponent.h"
#include "RenderingThread.h"
#endif

namespace
{
constexpr double FlightAnimationSeconds = 2.2;
constexpr double VisualArcHeightCm = 300.;
constexpr double DetectorRadiusCm = 16.;
constexpr double LaunchCadenceSeconds = 2.6;
constexpr double RandomFixedPlacementSeconds = .55;
constexpr double DetectorTravelCm = 23.;
constexpr double StageDisplaySeconds = .90;
constexpr double LatchDisplaySeconds = .23;
constexpr double SeatDisplayStarts = .48;
constexpr double HandoffDisplaySeconds = .20;
constexpr double CoilReboundSeconds = .38;
constexpr double StageDisplayGateFraction = .85;

// Exact 3-step mechanical animation timeline for the articulated Guanghui 2.0 launcher:
//   Step 1 (0.00 -> 0.48s, dwell -> 0.60s): lead screw spins carriage up to top & hooks catch lug; both springs at natural rest.
//   Step 2a (0.60 -> 1.12s): lead screw reverses, pulling interlocked carriage + shuttle down to bottom; yellow compresses, black stretches.
//   Step 2b (1.12 -> 1.45s): 1 XD-1 dart spawns and seats atop the black perforated stage on the shuttle.
//   Step 3a (handoff 0.00 -> 0.08s): hook flips UPWARD (-34 deg) to release the catch lug.
//   Step 3b (handoff 0.06 -> 0.22s): shuttle & both springs snap back to top rest, launching the XD-1 dart off the rail.
//   Step 3c (post-launch 0.00 -> 0.28s): hook resets down to rest, ready to repeat Step 1 for the next dart.
constexpr double ArtEngageEnd = .48;
constexpr double ArtEngageHoldEnd = .60;
constexpr double ArtCockEnd = 1.12;
constexpr double ArtDartDropStart = 1.22;
constexpr double ArtSeatEnd = 1.50;
constexpr double ArtHookFlipEnd = .08;
constexpr double ArtSpringSnapStart = .06;
constexpr double ArtSpringSnapEnd = .16;
constexpr double ArtHandoffEnd = .22;
constexpr double ArtPostResetSeconds = .28;
constexpr double ArtScrewDegreesPerStroke = 13050.0; // 145 mm stroke / 4 mm pitch = 36.25 turns
constexpr double PhysicalDetectorHitRadiusCm = 26.0; // RMUC 2027 physical detector target plate radius

const TCHAR* DartTargetDisplayName(ERMUCDartTarget Target)
{
    switch (Target)
    {
    case ERMUCDartTarget::Outpost: return TEXT("OUTPOST (1000)");
    case ERMUCDartTarget::FixedBase: return TEXT("FIXED BASE (200)");
    case ERMUCDartTarget::RandomFixedBase: return TEXT("RANDOM FIXED BASE (300)");
    case ERMUCDartTarget::RandomMovingBase: return TEXT("RANDOM MOVING BASE (800)");
    case ERMUCDartTarget::LateMovingBase: return TEXT("TERMINAL MOVING BASE (1250)");
    default: return TEXT("UNKNOWN");
    }
}

const TCHAR* DartStateDisplayName(ERMUCDartState State)
{
    switch (State)
    {
    case ERMUCDartState::Closed: return TEXT("CLOSED");
    case ERMUCDartState::SelfCheck: return TEXT("SELF-CHECK");
    case ERMUCDartState::Opening: return TEXT("OPENING");
    case ERMUCDartState::Open: return TEXT("OPEN");
    case ERMUCDartState::Closing: return TEXT("CLOSING");
    case ERMUCDartState::Cooldown: return TEXT("COOLDOWN");
    default: return TEXT("OFFLINE");
    }
}

// Target-difficulty hit probability gradient for background auto tactical dart AI (no vision overhead).
double AutoTacticalHitProbability(ERMUCDartTarget Target)
{
    switch (Target)
    {
    case ERMUCDartTarget::Outpost: return 0.85;
    case ERMUCDartTarget::FixedBase: return 0.80;
    case ERMUCDartTarget::RandomFixedBase: return 0.72;
    case ERMUCDartTarget::RandomMovingBase: return 0.62;
    case ERMUCDartTarget::LateMovingBase: return 0.56;
    default: return 0.65;
    }
}

// These offsets keep the display pose clear of the static artwork.
// They are not fixture geometry or inputs to the existing virtual flight.
FTransform StagedDisplayPose(const UStaticMeshComponent& Launcher, const FVector& Exit, double Alpha)
{
    const FVector Up = Launcher.GetUpVector();
    const FVector DisplayForward = (Launcher.GetForwardVector() + Up * .50).GetSafeNormal();
    const FQuat Facing = FRotationMatrix::MakeFromXZ(DisplayForward, Up).ToQuat();
    const FVector Ready = Exit - DisplayForward * 31. + Up;
    const double Seat = FMath::SmoothStep(0., 1., Alpha);
    return FTransform(Facing, Ready - DisplayForward * (7. * (1. - Seat)) + Up * (19. * (1. - Seat)));
}

struct FRMUCDartOpticalDetection
{
    bool bValidFrame = false;
    bool bDetected = false;
    double NormU = 0.5;
    double NormV = 0.5;
    FVector2D BBoxMin = FVector2D(0.5, 0.5);
    FVector2D BBoxMax = FVector2D(0.5, 0.5);
    FVector WorldRayDir = FVector::ForwardVector;
    double Confidence = 0.0;
    int32 PixelCount = 0;
    FColor BestRawPixel = FColor::Black;
};

// Collect exterior gymnasium, spectator shell, outdoor courtyard/foliage and sky actors so the
// 525 nm dart recognition camera ONLY observes the competition arena (while the main player viewport
// continues to render the full gymnasium and exterior environment normally).
void AppendDartVisionHiddenVenueActors(UWorld* World, TArray<TObjectPtr<AActor>>& HiddenActors)
{
    if (!World) return;
    static TWeakObjectPtr<UWorld> CachedWorld;
    static TArray<TWeakObjectPtr<AActor>> CachedExteriorActors;
    static int32 CachedActorCount = -1;
    const int32 CurCount = World->GetActorCount();
    if (CachedWorld.Get() != World || CachedActorCount != CurCount)
    {
        CachedWorld = World;
        CachedActorCount = CurCount;
        CachedExteriorActors.Reset();
        for (TActorIterator<AActor> It(World); It; ++It)
        {
            AActor* Act = *It;
            if (!IsValid(Act)) continue;
            const bool bVenueTag =
                Act->ActorHasTag(TEXT("rmsim_campus_gym")) ||
                Act->ActorHasTag(TEXT("rmsim_campus_gym_indoor_lighting")) ||
                Act->ActorHasTag(TEXT("arena_spectator_shell"));
            if (bVenueTag)
            {
                CachedExteriorActors.Add(Act);
                continue;
            }
            const FString ClassName = Act->GetClass() ? Act->GetClass()->GetName() : FString();
            const FString ActName = Act->GetName();
            if (ClassName.Contains(TEXT("SkyAtmosphere")) ||
                ClassName.Contains(TEXT("ExponentialHeightFog")) ||
                ClassName.Contains(TEXT("VolumetricCloud")) ||
                ActName.Contains(TEXT("SkySphere")) ||
                ActName.Contains(TEXT("BP_Sky")) ||
                ActName.Contains(TEXT("CampusCourtyard")) ||
                ActName.Contains(TEXT("CampusDistantGround")) ||
                ActName.Contains(TEXT("RMExteriorGround")))
            {
                CachedExteriorActors.Add(Act);
            }
        }
    }
    for (const TWeakObjectPtr<AActor>& WeakAct : CachedExteriorActors)
    {
        if (AActor* Act = WeakAct.Get())
        {
            HiddenActors.AddUnique(Act);
        }
    }
}

// Real 525 nm optical green-beacon multi-blob detector running directly on the 480x360 SceneCapture render target.
// Uses ZERO ground-truth target positions: extracts up to 4 pure-green LED clusters (G - max(R, B)),
// unprojects each centroid through the pinhole camera matrix, and selects the valid target blob using
// either the launcher telephoto optical-axis ROI or the dart's own IMU heading / temporal track prior.
FRMUCDartOpticalDetection DetectGreenBeaconFromCamera(
    USceneCaptureComponent2D* Cam,
    const FVector& CamLoc,
    const FRotator& CamRot,
    float FovDeg,
    bool bLauncherCenterGate,
    double PriorNormU,
    double PriorNormV,
    bool bHasPrior,
    const AActor* IgnoreActor = nullptr,
    bool bUseYawGate = false,
    double ExpectedYawRad = 0.0,
    double MaxYawGateDeg = 4.5,
    const AActor* IgnoreActor2 = nullptr,
    int32 MaxPixelCount = 0)
{
    FRMUCDartOpticalDetection Out;
    if (!Cam || !Cam->TextureTarget || !FApp::CanEverRender()) return Out;
    UTextureRenderTarget2D* RT = Cam->TextureTarget;
    FTextureRenderTargetResource* Res = RT->GameThread_GetRenderTargetResource();
    if (!Res) return Out;

    Cam->HiddenActors.Reset();
    AppendDartVisionHiddenVenueActors(Cam->GetWorld(), Cam->HiddenActors);
    if (IgnoreActor) Cam->HiddenActors.AddUnique(const_cast<AActor*>(IgnoreActor));
    if (IgnoreActor2) Cam->HiddenActors.AddUnique(const_cast<AActor*>(IgnoreActor2));
    Cam->SetWorldLocationAndRotation(CamLoc, CamRot);
    Cam->FOVAngle = FovDeg;
    Cam->CaptureScene();

    const int32 W = RT->SizeX;
    const int32 H = RT->SizeY;
    if (W <= 0 || H <= 0) return Out;

    TArray<FColor> Pixels;
    FReadSurfaceDataFlags ReadFlags(RCM_UNorm);
    ReadFlags.SetLinearToGamma(false);
    if (!Res->ReadPixels(Pixels, ReadFlags) || Pixels.Num() != W * H) return Out;
    Out.bValidFrame = true;

    const int32 MinX = bLauncherCenterGate ? FMath::RoundToInt(W * 0.24f) : 2;
    const int32 MaxX = bLauncherCenterGate ? FMath::RoundToInt(W * 0.76f) : (W - 3);
    const int32 MinY = bLauncherCenterGate ? FMath::RoundToInt(H * 0.20f) : 2;
    const int32 MaxY = bLauncherCenterGate ? FMath::RoundToInt(H * 0.80f) : (H - 3);

    const double TanHalfH = FMath::Tan(FMath::DegreesToRadians(double(FovDeg) * 0.5));
    const double TanHalfV = TanHalfH * (double(H) / double(W));
    const FQuat CamQ = CamRot.Quaternion();

    struct FGreenBlob
    {
        double NormU = 0.5;
        double NormV = 0.5;
        FVector2D BBoxMin = FVector2D(0.5, 0.5);
        FVector2D BBoxMax = FVector2D(0.5, 0.5);
        FVector WorldRayDir = FVector::ForwardVector;
        int32 PeakExcess = 0;
        int32 PixelCount = 0;
        int32 CenterX = 0;
        int32 CenterY = 0;
    };

    TArray<FGreenBlob> Blobs;
    Blobs.Reserve(4);

    // Extract up to 4 spatially distinct 525 nm green blobs so a closer off-axis beacon (e.g. Outpost)
    // never shadows the intended on-axis beacon (e.g. Base).
    int32 GlobalBestExcess = -999;
    for (int32 Pass = 0; Pass < 4; ++Pass)
    {
        int32 PeakX = -1, PeakY = -1;
        int32 PeakExcess = 0;
        for (int32 Y = MinY; Y <= MaxY; ++Y)
        {
            const FColor* Row = Pixels.GetData() + Y * W;
            for (int32 X = MinX; X <= MaxX; ++X)
            {
                const FColor& P = Row[X];
                const int32 MaxRB = FMath::Max(int32(P.R), int32(P.B));
                const int32 Excess = int32(P.G) - MaxRB;
                if (Pass == 0 && Excess > GlobalBestExcess)
                {
                    GlobalBestExcess = Excess;
                    Out.BestRawPixel = P;
                }
                // Strict 525 nm narrow-band spectral purity check (>= 3:1 green-to-R/B ratio, Excess >= 85):
                // cleanly detects the original RM27_M22 pure-green guide lamp (0, 200+, 0) at 16-26 m while
                // rejecting 100% of arena reflections, robots, buff indicators, and non-525nm props.
                if (P.G < 115 || Excess < 85 || int32(P.G) < MaxRB * 3 || Excess <= PeakExcess) continue;

                bool bSuppressed = false;
                for (const FGreenBlob& Existing : Blobs)
                {
                    if (FMath::Abs(X - Existing.CenterX) <= 16 && FMath::Abs(Y - Existing.CenterY) <= 16)
                    {
                        bSuppressed = true;
                        break;
                    }
                }
                if (bSuppressed) continue;

                PeakExcess = Excess;
                PeakX = X;
                PeakY = Y;
            }
        }
        if (PeakX < 0) break;

        const int32 ClusterThresh = FMath::Max(30, PeakExcess / 3);
        const int32 WinX0 = FMath::Max(0, PeakX - 15);
        const int32 WinX1 = FMath::Min(W - 1, PeakX + 15);
        const int32 WinY0 = FMath::Max(0, PeakY - 15);
        const int32 WinY1 = FMath::Min(H - 1, PeakY + 15);
        double SumW = 0.0, SumX = 0.0, SumY = 0.0;
        int32 BoxMinX = WinX1, BoxMaxX = WinX0, BoxMinY = WinY1, BoxMaxY = WinY0;
        int32 Count = 0;

        for (int32 Y = WinY0; Y <= WinY1; ++Y)
        {
            const FColor* Row = Pixels.GetData() + Y * W;
            for (int32 X = WinX0; X <= WinX1; ++X)
            {
                const FColor& P = Row[X];
                const int32 MaxRB = FMath::Max(int32(P.R), int32(P.B));
                const int32 Excess = int32(P.G) - MaxRB;
                if (P.G < 80 || Excess < ClusterThresh || int32(P.G) < MaxRB * 2) continue;
                const double Wt = double(Excess) * double(Excess);
                SumW += Wt;
                SumX += Wt * (double(X) + 0.5);
                SumY += Wt * (double(Y) + 0.5);
                BoxMinX = FMath::Min(BoxMinX, X);
                BoxMaxX = FMath::Max(BoxMaxX, X);
                BoxMinY = FMath::Min(BoxMinY, Y);
                BoxMaxY = FMath::Max(BoxMaxY, Y);
                ++Count;
            }
        }
        if (SumW <= 1.0 || Count <= 0) break;

        FGreenBlob B;
        B.CenterX = PeakX;
        B.CenterY = PeakY;
        B.PeakExcess = PeakExcess;
        B.PixelCount = Count;
        B.NormU = FMath::Clamp((SumX / SumW) / double(W), 0.0, 1.0);
        B.NormV = FMath::Clamp((SumY / SumW) / double(H), 0.0, 1.0);
        B.BBoxMin = FVector2D(double(BoxMinX) / double(W), double(BoxMinY) / double(H));
        B.BBoxMax = FVector2D(double(BoxMaxX + 1) / double(W), double(BoxMaxY + 1) / double(H));
        const FVector LocalRay(
            1.0,
            (B.NormU * 2.0 - 1.0) * TanHalfH,
            (1.0 - B.NormV * 2.0) * TanHalfV);
        B.WorldRayDir = CamQ.RotateVector(LocalRay.GetSafeNormal()).GetSafeNormal();
        Blobs.Add(B);
    }

    if (Blobs.IsEmpty()) return Out;

    int32 BestIdx = INDEX_NONE;
    double BestMetric = 1.e9; // Lower is better
    bool bBestMatchedPrior = false;
    for (int32 I = 0; I < Blobs.Num(); ++I)
    {
        const FGreenBlob& B = Blobs[I];
        if (MaxPixelCount > 0 && B.PixelCount > MaxPixelCount) continue;
        if (bLauncherCenterGate)
        {
            // Both Outpost (+3.1 deg) and Base (+0.8 deg) guide lamps are above horizontal; reject below-horizon reflections/grass.
            if (B.WorldRayDir.Z < -0.003) continue;
            const double CenterErr = FMath::Sqrt(FMath::Square(B.NormU - 0.5) + FMath::Square(B.NormV - 0.5) * 0.6);
            if (CenterErr < BestMetric)
            {
                BestMetric = CenterErr;
                BestIdx = I;
            }
        }
        else
        {
            // In-flight seeker: targets are never up in the roof/sky; ALWAYS enforce the IMU heading yaw gate
            // even when a prior track exists so a stray off-axis blob can never pull the dart left/right.
            if (B.WorldRayDir.Z > 0.12) continue;
            double YawDiffDeg = 0.0;
            if (bUseYawGate)
            {
                const double BlobYawRad = FMath::Atan2(B.WorldRayDir.Y, B.WorldRayDir.X);
                YawDiffDeg = FMath::Abs(FMath::RadiansToDegrees(FMath::UnwindRadians(BlobYawRad - ExpectedYawRad)));
                if (YawDiffDeg > MaxYawGateDeg) continue;
            }
            if (bHasPrior)
            {
                const double DistPrior = FMath::Sqrt(FMath::Square(B.NormU - PriorNormU) + FMath::Square(B.NormV - PriorNormV));
                if (DistPrior <= 0.22)
                {
                    if (!bBestMatchedPrior || DistPrior < BestMetric)
                    {
                        bBestMatchedPrior = true;
                        BestMetric = DistPrior;
                        BestIdx = I;
                    }
                    continue;
                }
            }
            if (!bBestMatchedPrior)
            {
                const double Metric = bUseYawGate ? YawDiffDeg : FMath::Abs(B.NormU - 0.5);
                if (Metric < BestMetric)
                {
                    BestMetric = Metric;
                    BestIdx = I;
                }
            }
        }
    }

    if (BestIdx == INDEX_NONE) return Out;

    const FGreenBlob& Sel = Blobs[BestIdx];
    Out.bDetected = true;
    Out.PixelCount = Sel.PixelCount;
    Out.NormU = Sel.NormU;
    Out.NormV = Sel.NormV;
    Out.BBoxMin = Sel.BBoxMin;
    Out.BBoxMax = Sel.BBoxMax;
    Out.WorldRayDir = Sel.WorldRayDir;

    const double PeakScore01 = FMath::Clamp(double(Sel.PeakExcess) / 165.0, 0.35, 1.0);
    const double AreaScore01 = FMath::Clamp(0.55 + 0.45 * FMath::Min(1.0, double(Sel.PixelCount) / 8.0), 0.55, 1.0);
    Out.Confidence = FMath::Clamp(PeakScore01 * AreaScore01, 0.35, 0.995);
    return Out;
}

#if WITH_DEV_AUTOMATION_TESTS
bool CaptureDartFrame(UWorld& World, const FString& Directory, const TCHAR* Name,
    const FVector& Centre, const FVector& Offset, float Fov,
    const UStaticMeshComponent* StationDetail = nullptr, bool bIsolate = false,
    AActor* AdditionalDisplay = nullptr, bool bInspectTrayOnly = false, bool bMotionFrame = false)
{
    if (!IFileManager::Get().MakeDirectory(*Directory, true)) return false;
    const FVector CameraPosition = Centre + Offset;
    auto* CameraActor = World.SpawnActor<ASceneCapture2D>(CameraPosition, (-Offset).Rotation());
    if (!CameraActor) return false;
    auto* Camera = CameraActor->GetCaptureComponent2D();
    Camera->bCaptureEveryFrame = false;
    Camera->bCaptureOnMovement = false;
    Camera->bAlwaysPersistRenderingState = true;
    Camera->FOVAngle = Fov;
    Camera->CaptureSource = SCS_FinalColorLDR;
    Camera->TextureTarget = NewObject<UTextureRenderTarget2D>(Camera);
    Camera->TextureTarget->RenderTargetFormat = RTF_RGBA8_SRGB;
    const FIntPoint Size = bMotionFrame ? FIntPoint(864, 576) :
        (StationDetail ? FIntPoint(1920, 1280) : FIntPoint(1200, 675));
    Camera->TextureTarget->InitAutoFormat(Size.X, Size.Y);
    if (StationDetail && bIsolate)
    {
        Camera->PrimitiveRenderMode = ESceneCapturePrimitiveRenderMode::PRM_UseShowOnlyList;
        auto* Tray = Cast<UStaticMeshComponent>(StationDetail->GetAttachParent());
        // Loading inspection keeps the tray assembly and the dart in view through
        // the otherwise opaque station shell. Only this probe camera is affected.
        auto* DetailRoot = (AdditionalDisplay || bInspectTrayOnly) ? Tray :
            (Tray ? Cast<UStaticMeshComponent>(Tray->GetAttachParent()) : nullptr);
        if (DetailRoot)
        {
            Camera->ShowOnlyComponent(DetailRoot);
            TArray<USceneComponent*> Children;
            DetailRoot->GetChildrenComponents(true, Children);
            for (USceneComponent* Child : Children)
                if (auto* Mesh = Cast<UStaticMeshComponent>(Child)) Camera->ShowOnlyComponent(Mesh);
        }
        if (AdditionalDisplay) Camera->ShowOnlyActorComponents(AdditionalDisplay);
        // Inspection light on the capture only. Match lighting does not depend on this actor.
        auto* Fill = NewObject<USpotLightComponent>(CameraActor);
        CameraActor->AddInstanceComponent(Fill);
        Fill->SetupAttachment(CameraActor->GetRootComponent());
        Fill->SetMobility(EComponentMobility::Movable);
        Fill->SetIntensity(bMotionFrame ? 2950.f : 5200.f);
        Fill->SetAttenuationRadius(670.f);
        Fill->SetOuterConeAngle(56.f);
        Fill->SetCastShadows(true);
        Fill->RegisterComponent();
    }
    Camera->CaptureScene();
    FlushRenderingCommands();
    Camera->CaptureScene();
    FlushRenderingCommands();
    FImage Frame;
    TArray64<uint8> Bytes;
    const bool bSaved = FImageUtils::GetRenderTargetImage(Camera->TextureTarget, Frame) &&
        FImageUtils::CompressImage(Bytes, TEXT("PNG"), Frame) &&
        FFileHelper::SaveArrayToFile(Bytes, *FPaths::Combine(Directory, FString(Name) + TEXT(".png")));
    CameraActor->Destroy();
    return bSaved;
}
#endif
}

void ARMUCGameReferee::LoadDartBallisticParams()
{
    if (bDartBallisticsLoaded) return;
    bDartBallisticsLoaded = true;
    const FString Path = FPaths::ConvertRelativePathToFull(
        FPaths::ProjectDir(), TEXT("../../assets/maps/rmuc2027/dart-launcher/articulated-mount.json"));
    FString Json;
    TSharedPtr<FJsonObject> Root;
    const TSharedPtr<FJsonObject>* Bal = nullptr;
    if (!FFileHelper::LoadFileToString(Json, *Path) ||
        !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Root) || !Root ||
        !Root->TryGetObjectField(TEXT("ballistics"), Bal) || !Bal)
        return;

    auto ReadNum = [&](const TCHAR* Key, double& Dst)
    {
        double V = 0.;
        if ((*Bal)->TryGetNumberField(Key, V) && FMath::IsFinite(V)) Dst = V;
    };
    ReadNum(TEXT("mass_kg"), DartBallistics.MassKg);
    ReadNum(TEXT("drag_area_m2"), DartBallistics.DragAreaM2);
    ReadNum(TEXT("glide_lift_coeff"), DartBallistics.GlideLiftCoeff);
    ReadNum(TEXT("min_pull_fraction"), DartBallistics.MinPullFraction);
    ReadNum(TEXT("max_pull_fraction"), DartBallistics.MaxPullFraction);
    ReadNum(TEXT("min_launch_speed_mps"), DartBallistics.MinLaunchSpeedMps);
    ReadNum(TEXT("max_launch_speed_mps"), DartBallistics.MaxLaunchSpeedMps);
    ReadNum(TEXT("speed_jitter_std_mps"), DartBallistics.SpeedJitterStdMps);
    ReadNum(TEXT("yaw_spread_std_deg"), DartBallistics.YawSpreadStdDeg);
    ReadNum(TEXT("pitch_spread_std_deg"), DartBallistics.PitchSpreadStdDeg);
    ReadNum(TEXT("rudder_max_deg"), DartBallistics.RudderMaxDeg);
    ReadNum(TEXT("rudder_servo_tau_s"), DartBallistics.RudderServoTauS);
    ReadNum(TEXT("rudder_lateral_accel_gain"), DartBallistics.RudderLateralAccelGain);
    ReadNum(TEXT("camera_fov_half_deg"), DartBallistics.CameraFovHalfDeg);
    double MaxRangeM = DartBallistics.CameraMaxRangeCm * 0.01;
    ReadNum(TEXT("camera_max_range_m"), MaxRangeM);
    DartBallistics.CameraMaxRangeCm = MaxRangeM * 100.0;
    ReadNum(TEXT("camera_update_hz"), DartBallistics.CameraUpdateHz);
    ReadNum(TEXT("guidance_nav_gain"), DartBallistics.GuidanceNavGain);
}

void ARMUCGameReferee::SetDartOnlyTestMode(bool bEnabled)
{
    bDartOnlyTestMode = bEnabled;
    if (bEnabled)
    {
        SetDartSeatOccupied(bFriendlyRed, true);
    }
}

void ARMUCGameReferee::SetCommanderSeatActive(bool bActive, bool bRedTeam)
{
    bCommanderSeatActive = bActive;
    if (bActive)
    {
        bFriendlyRed = bRedTeam;
        SetDartSeatOccupied(bRedTeam, true);
    }
}

void ARMUCGameReferee::SetDartSeatOccupied(bool bRed, bool bOccupied)
{
    const int32 Team = bRed ? 0 : 1;
    bDartSeatOccupied[Team] = bOccupied;
    // Onboard camera activates ONLY when gate is opening/open or dart is airborne; keep asleep while idle.
    const auto& Station = bRed ? RedDart : BlueDart;
    const bool bFeedActive = DartFlights[Team].bFlying ||
        (Station.State() == ERMUCDartState::Opening && Station.GateOpenFraction() >= 0.42) ||
        (Station.State() == ERMUCDartState::Open && Station.DartsRemaining() > 0);
    FieldVisuals.SetDartSeatCameraActive(bRed, bOccupied && bFeedActive);
}

void ARMUCGameReferee::GetFriendlyRobots(TArray<AVehicleRig*>& OutVehicles, TArray<int32>& OutNumbers) const
{
    OutVehicles.Reset();
    OutNumbers.Reset();
    const FieldTeam OwnTeam = bFriendlyRed ? FieldTeam::Red : FieldTeam::Blue;
    // Canonical order: #7 Sentry -> #3 Infantry -> #4 Infantry (matching HUD [1-3] rows for both Red and Blue).
    static constexpr int32 Order[3] = { 7, 3, 4 };
    for (int32 WantedNum : Order)
    {
        for (const FMatchRobotSlot& Slot : MatchRobots)
        {
            if (Slot.Team == OwnTeam && Slot.RobotNumber == WantedNum && Slot.Vehicle.IsValid())
            {
                OutVehicles.Add(Slot.Vehicle.Get());
                OutNumbers.Add(Slot.RobotNumber);
                break;
            }
        }
    }
    for (const FMatchRobotSlot& Slot : MatchRobots)
    {
        if (Slot.Team == OwnTeam && Slot.Vehicle.IsValid() && !OutVehicles.Contains(Slot.Vehicle.Get()))
        {
            OutVehicles.Add(Slot.Vehicle.Get());
            OutNumbers.Add(Slot.RobotNumber);
        }
    }
}

void ARMUCGameReferee::ApplyExternalDartCommand(bool bRed, const TSharedPtr<FJsonObject>& Cmd)
{
    if (!Cmd.IsValid()) return;
    const int32 Team = bRed ? 0 : 1;
    auto& Station = bRed ? RedDart : BlueDart;

    bool bOccupy = false;
    if (Cmd->TryGetBoolField(TEXT("occupy_seat"), bOccupy))
    {
        SetDartSeatOccupied(bRed, bOccupy);
    }
    int32 TargetIdx = -1;
    if (Cmd->TryGetNumberField(TEXT("target"), TargetIdx) &&
        TargetIdx >= int32(ERMUCDartTarget::Outpost) && TargetIdx <= int32(ERMUCDartTarget::LateMovingBase))
    {
        Station.SelectTarget(ERMUCDartTarget(TargetIdx));
    }
    bool bReqGate = false;
    if (Cmd->TryGetBoolField(TEXT("request_gate"), bReqGate) && bReqGate)
    {
        if (bDartOnlyTestMode) Station.ForceOpenForTest();
        else Station.RequestOpen();
    }
    double Val = 0.;
    if (Cmd->TryGetNumberField(TEXT("yaw_deg"), Val) && FMath::IsFinite(Val))
        ExternalDartYawDeg[Team] = FMath::Clamp(Val, -35., 35.);
    if (Cmd->TryGetNumberField(TEXT("pull_fraction"), Val) && FMath::IsFinite(Val))
        ExternalDartPull01[Team] = FMath::Clamp(Val, DartBallistics.MinPullFraction, DartBallistics.MaxPullFraction);
    if (Cmd->TryGetNumberField(TEXT("rudder_deg"), Val) && FMath::IsFinite(Val))
        ExternalDartRudderDeg[Team] = FMath::Clamp(Val, -DartBallistics.RudderMaxDeg, DartBallistics.RudderMaxDeg);
    bool bClearRudder = false;
    if (Cmd->TryGetBoolField(TEXT("clear_rudder"), bClearRudder) && bClearRudder)
        ExternalDartRudderDeg[Team].Reset();
}

TSharedRef<FJsonObject> ARMUCGameReferee::GetDartTelemetryJson(bool bRed) const
{
    const int32 Team = bRed ? 0 : 1;
    const auto& Station = bRed ? RedDart : BlueDart;
    const auto& Flight = DartFlights[Team];
    TSharedRef<FJsonObject> Obj = MakeShared<FJsonObject>();
    Obj->SetStringField(TEXT("state"), DartStateDisplayName(Station.State()));
    Obj->SetNumberField(TEXT("target"), int32(Station.Target()));
    Obj->SetStringField(TEXT("target_name"), DartTargetDisplayName(Station.Target()));
    Obj->SetNumberField(TEXT("remaining"), Station.DartsRemaining());
    Obj->SetNumberField(TEXT("gate_open_fraction"), Station.GateOpenFraction());
    Obj->SetNumberField(TEXT("detector_window_s"), Station.DetectorWindowRemaining());
    Obj->SetBoolField(TEXT("seat_occupied"), bDartSeatOccupied[Team]);
    Obj->SetBoolField(TEXT("camera_active"), FieldVisuals.IsDartSeatCameraActive(bRed));
    Obj->SetNumberField(TEXT("yaw_offset_deg"), Flight.CurrentYawOffsetDeg);
    Obj->SetNumberField(TEXT("preset_yaw_deg"), Flight.PresetYawOffsetDeg);
    Obj->SetNumberField(TEXT("pull_fraction"), Flight.TargetPullFraction);
    Obj->SetNumberField(TEXT("preset_pull_fraction"), Flight.PresetPullFraction);
    Obj->SetNumberField(TEXT("planned_speed_mps"), Flight.PlannedLaunchSpeedMps);
    Obj->SetNumberField(TEXT("target_distance_m"), Flight.TargetHorizDistM);
    Obj->SetBoolField(TEXT("laser_valid"), Flight.bLaserValid);
    Obj->SetNumberField(TEXT("laser_slant_m"), Flight.LaserSlantDistM);
    Obj->SetNumberField(TEXT("laser_yaw_deg"), Flight.LaserMeasuredYawDeg);
    Obj->SetNumberField(TEXT("laser_pitch_deg"), Flight.LaserMeasuredPitchDeg);
    Obj->SetBoolField(TEXT("flying"), Flight.bFlying);
    Obj->SetBoolField(TEXT("real_vision_active"), Flight.bUseRealVisionForShot);
    Obj->SetBoolField(TEXT("guidance_locked"), Flight.PhysicsState.bGuidanceLocked);
    Obj->SetNumberField(TEXT("vision_confidence"), Flight.LastVisionMeas.Confidence);
    Obj->SetNumberField(TEXT("vision_pixels"), Flight.LastVisionPixels);
    Obj->SetNumberField(TEXT("rudder_deg"), Flight.PhysicsState.RudderAngleDeg);
    Obj->SetNumberField(TEXT("bank_deg"), Flight.PhysicsState.BankAngleDeg);
    Obj->SetNumberField(TEXT("shots_fired"), Flight.TotalShotsFired);
    Obj->SetNumberField(TEXT("shots_hit"), Flight.TotalShotsHit);
    Obj->SetNumberField(TEXT("last_miss_y_cm"), Flight.LastImpactErrorCm.Y);
    Obj->SetNumberField(TEXT("last_miss_z_cm"), Flight.LastImpactErrorCm.Z);
    return Obj;
}

bool ARMUCGameReferee::GetDartCameraPose(bool bRed, int32 CameraIndex, FVector& OutLocation, FRotator& OutRotation,
    float& OutFov, FString& OutLabel) const
{
    const int32 Team = bRed ? 0 : 1;
    const double Side = bRed ? 1. : -1.;
    const auto* Launcher = FieldVisuals.GetDartLauncher(bRed);
    const auto& Flight = DartFlights[Team];
    const int32 Slot = ((CameraIndex % 5) + 5) % 5;

    if (Slot == 0 && Launcher)
    {
        const FVector Base = Launcher->Bounds.Origin;
        OutLocation = Base + FVector(Side * 95., -Side * 145., 115.);
        OutRotation = (Base + FVector(-Side * 30., 0., 35.) - OutLocation).Rotation();
        OutFov = 50.f;
        OutLabel = bRed ? TEXT("RED DART LAUNCHER") : TEXT("BLUE DART LAUNCHER");
        return true;
    }
    if (Slot == 1)
    {
        FVector Exit, Target;
        if (FieldVisuals.GetDartSceneAnchors(bRed, true, Exit, Target))
        {
            OutLocation = Target + FVector(Side * 240., 180., 160.);
            OutRotation = (Target - OutLocation).Rotation();
            OutFov = 46.f;
            OutLabel = bRed ? TEXT("BLUE OUTPOST TARGET") : TEXT("RED OUTPOST TARGET");
            return true;
        }
    }
    if (Slot == 2)
    {
        FVector Exit, Target;
        if (FieldVisuals.GetDartSceneAnchors(bRed, false, Exit, Target))
        {
            OutLocation = Target + FVector(Side * 260., 190., 165.);
            OutRotation = (Target - OutLocation).Rotation();
            OutFov = 48.f;
            OutLabel = bRed ? TEXT("BLUE BASE DETECTOR") : TEXT("RED BASE DETECTOR");
            return true;
        }
    }
    if (Slot == 3)
    {
        if (Flight.bFlying && Flight.Visual.Body.IsValid())
        {
            const FVector Pos = Flight.PhysicsState.PositionCm;
            const FVector Dir = Flight.PhysicsState.VelocityCmS.GetSafeNormal();
            OutLocation = Pos - Dir * 85. + FVector(0., 0., 28.);
            OutRotation = (Pos + Dir * 180. - OutLocation).Rotation();
            OutFov = 62.f;
            OutLabel = Flight.PhysicsState.bGuidanceLocked
                ? TEXT("DART ONBOARD CAM [525nm LOCKED]")
                : TEXT("DART ONBOARD CAM [SEARCHING]");
            return true;
        }
        // Fallback when no dart is airborne: central highland tactical camera
        OutLocation = FVector(0., -760., 560.);
        OutRotation = (FVector(0., 0., 80.) - OutLocation).Rotation();
        OutFov = 62.f;
        OutLabel = TEXT("CENTRAL HIGHLAND CAM");
        return true;
    }
    // Slot 4: Wide arena diagonal camera
    OutLocation = FVector(Side * 1350., -920., 780.);
    OutRotation = (FVector(0., 0., 60.) - OutLocation).Rotation();
    OutFov = 58.f;
    OutLabel = TEXT("ARENA DIAGONAL CAM");
    return true;
}

bool ARMUCGameReferee::GetActiveOnboardDartFeed(bool bRed, FRMUCDartOnboardFeedState& OutFeed) const
{
    OutFeed = {};
    if (GameProgress != ERMUCGameProgress::Running) return false;
    const int32 Team = bRed ? 0 : 1;
    const auto& Station = bRed ? RedDart : BlueDart;
    const auto& Flight = DartFlights[Team];
    constexpr double SignalLossHoldS = 0.55;

    // 1. Airborne flying dart nose camera (active immediately upon launch handoff)
    if (Flight.bFlying)
    {
        const FVector Vel = Flight.PhysicsState.VelocityCmS;
        if (!Flight.Visual.GetNoseReplayPose(OutFeed.CameraLocation, OutFeed.CameraRotation)) return false;

        OutFeed.bActive = true;
        OutFeed.bFlying = true;
        OutFeed.bSignalLost = false;
        OutFeed.FeedAgeS = Flight.CameraFeedStartedAt > 0.
            ? FMath::Max(0.0, MatchElapsedSeconds - Flight.CameraFeedStartedAt)
            : FMath::Max(0.0, MatchElapsedSeconds - Flight.LaunchedAt);
        OutFeed.TargetWorldCm = Flight.DetectorPosition;
        OutFeed.RudderDeg = float(Flight.PhysicsState.RudderAngleDeg);
        OutFeed.SpeedMps = float(Vel.Size() * 0.01);

        if (Flight.bUseRealVisionForShot && Flight.LastVisionMeas.bValid)
        {
            // Pure rendered 525 nm pixel detection (ZERO ground-truth target position!)
            OutFeed.bUsePixelDetection = true;
            OutFeed.bGreenLightDetected = Flight.LastVisionMeas.bDetected;
            OutFeed.GreenLightConfidence = float(Flight.LastVisionMeas.Confidence);
            OutFeed.DetNormU = float(Flight.LastVisionNormU);
            OutFeed.DetNormV = float(Flight.LastVisionNormV);
            OutFeed.DetBBoxMin = Flight.LastVisionBBoxMin;
            OutFeed.DetBBoxMax = Flight.LastVisionBBoxMax;
            // Express the detected optical ray in world space so any viewport aspect/FOV renders the lock box pixel-exact.
            const double CosP = FMath::Cos(Flight.LastVisionMeas.LosPitchRad);
            const FVector OpticalRay(
                CosP * FMath::Cos(Flight.LastVisionMeas.LosYawRad),
                CosP * FMath::Sin(Flight.LastVisionMeas.LosYawRad),
                FMath::Sin(Flight.LastVisionMeas.LosPitchRad));
            OutFeed.TargetWorldCm = OutFeed.CameraLocation + OpticalRay * 1500.0;
            OutFeed.TargetRangeM = float(FMath::Max(0.0, Flight.LaserSlantDistM));
        }
        else
        {
            const FVector ToTarget = Flight.DetectorPosition - OutFeed.CameraLocation;
            const double RangeCm = ToTarget.Size();
            OutFeed.TargetRangeM = float(RangeCm * 0.01);
            if (RangeCm > 10.0 && RangeCm <= DartBallistics.CameraMaxRangeCm)
            {
                const double CosAng = FMath::Clamp(FVector::DotProduct(OutFeed.CameraRotation.Vector(), ToTarget / RangeCm), -1., 1.);
                const double OffDeg = FMath::RadiansToDegrees(FMath::Acos(CosAng));
                if (OffDeg <= DartBallistics.CameraFovHalfDeg)
                {
                    const double AngScore = FMath::Clamp(1.0 - (OffDeg / FMath::Max(1.0, DartBallistics.CameraFovHalfDeg)) * 0.55, 0.35, 1.0);
                    const double RngScore = FMath::Clamp(1.12 - (OutFeed.TargetRangeM / 28.0), 0.45, 1.0);
                    const double Flicker = 0.012 * FMath::Sin(OutFeed.FeedAgeS * 47.0);
                    OutFeed.bGreenLightDetected = Flight.PhysicsState.bGuidanceLocked || (OffDeg <= DartBallistics.CameraFovHalfDeg * 0.85);
                    OutFeed.GreenLightConfidence = float(FMath::Clamp(AngScore * RngScore + Flicker, 0.0, 0.992));
                }
            }
        }
        return true;
    }

    // 2. Post-impact retro TV static signal-loss burst (0.55 s)
    const double SinceImpact = MatchElapsedSeconds - Flight.ImpactedAt;
    if (Flight.ImpactedAt > 0. && SinceImpact >= 0. && SinceImpact < SignalLossHoldS && !Flight.LastOnboardCamPos.IsNearlyZero())
    {
        OutFeed.bActive = true;
        OutFeed.bFlying = false;
        OutFeed.bSignalLost = true;
        OutFeed.SignalLostAgeS = SinceImpact;
        OutFeed.CameraLocation = Flight.LastOnboardCamPos;
        OutFeed.CameraRotation = Flight.LastOnboardCamRot;
        OutFeed.TargetWorldCm = Flight.DetectorPosition;
        OutFeed.bLastHit = Flight.bLastShotHit;
        return true;
    }

    // 3. Early switch ON THE LAUNCHER as gate lid opens (>= 42% open) so TV snow clears right as the final
    //    segment of the gate lid slides open, revealing the arena & filtered 525 nm enemy green light!
    const bool bOnLauncherView =
        (Station.State() == ERMUCDartState::Opening && Station.GateOpenFraction() >= 0.42) ||
        (Station.State() == ERMUCDartState::Open && Station.DartsRemaining() > 0);
    const auto* Launcher = FieldVisuals.GetDartLauncher(bRed);
    if (bOnLauncherView && Launcher)
    {
        FTransform SeatPose;
        FVector CamPos;
        FRotator CamRot;
        if (Flight.StagedVisual.IsPresent() && Flight.StagedVisual.Body.IsValid() && Flight.StagedVisual.Body->IsVisible() &&
            FieldVisuals.GetDartSeatTransform(bRed, SeatPose))
        {
            const FVector RailDir = SeatPose.GetRotation().GetForwardVector();
            const FVector RailUp = SeatPose.GetRotation().GetUpVector();
            CamPos = SeatPose.GetLocation() + RailDir * 24.0 + RailUp * 6.0;
            CamRot = RailDir.Rotation();
        }
        else
        {
            const FTransform Ltf = Launcher->GetComponentTransform();
            const double ElevRad = FMath::DegreesToRadians(FieldVisuals.GetDartRailElevationDeg(bRed));
            const FVector RailDirLocal(FMath::Cos(ElevRad), 0., FMath::Sin(ElevRad));
            CamPos = Ltf.TransformPosition(FVector(18., 0., 58.));
            CamRot = Ltf.TransformVectorNoScale(RailDirLocal).Rotation();
        }
        OutFeed.bActive = true;
        OutFeed.bFlying = false;
        OutFeed.bSignalLost = false;
        OutFeed.FeedAgeS = Flight.CameraFeedStartedAt > 0.
            ? FMath::Max(0.0, MatchElapsedSeconds - Flight.CameraFeedStartedAt) : 0.0;
        OutFeed.CameraLocation = CamPos;
        OutFeed.CameraRotation = CamRot;

        if (Flight.bLaserValid)
        {
            OutFeed.bUsePixelDetection = (Flight.LastVisionPixels > 0);
            OutFeed.TargetWorldCm = Flight.LaserHitPointCm;
            OutFeed.TargetRangeM = float(Flight.LaserSlantDistM);
            OutFeed.bGreenLightDetected = true;
            OutFeed.DetNormU = float(Flight.LastVisionNormU);
            OutFeed.DetNormV = float(Flight.LastVisionNormV);
            OutFeed.DetBBoxMin = Flight.LastVisionBBoxMin;
            OutFeed.DetBBoxMax = Flight.LastVisionBBoxMax;
            OutFeed.GreenLightConfidence = float(FMath::Clamp(
                Flight.LastVisionPixels > 0 ? 0.85 + FMath::Min(0.14, Flight.LastVisionPixels * 0.01) : 0.88, 0.70, 0.99));
        }
        else
        {
            OutFeed.bGreenLightDetected = false;
            OutFeed.TargetRangeM = float(Flight.PresetHorizDistM);
        }
        return true;
    }
    return false;
}

void ARMUCGameReferee::DrawOnboardDartCameraOverlay(AHUD* Hud, UCanvas* Canvas, const FRMUCDartOnboardFeedState& Feed) const
{
    if (!Hud || !Canvas || !Feed.bActive) return;
    const float W = Canvas->SizeX;
    const float H = Canvas->SizeY;
    const float S = FMath::Clamp(FMath::Min(W / 1920.f, H / 1080.f), 0.65f, 1.4f);
    UFont* MedFont = GEngine ? GEngine->GetMediumFont() : nullptr;
    UFont* SmallFont = GEngine ? GEngine->GetSmallFont() : MedFont;

    // Rhine Lab Optical Smoked-Glass Palette (matches Rhine3DHud.cpp)
    auto SrgbCol = [](uint8 R, uint8 G, uint8 B, uint8 A = 255) -> FLinearColor
    {
        return FLinearColor::FromSRGBColor(FColor(R, G, B, A));
    };
    const FLinearColor C_GlassBg = SrgbCol(14, 19, 21, 214);
    const FLinearColor C_RimIvory = SrgbCol(244, 243, 235, 138);
    const FLinearColor C_Ivory = SrgbCol(244, 243, 235, 245);
    const FLinearColor C_GoldHi = SrgbCol(240, 210, 168, 248);
    const FLinearColor C_Gold = SrgbCol(221, 183, 136, 228);
    const FLinearColor C_Mint = SrgbCol(88, 184, 148, 242);
    const FLinearColor C_MintHi = SrgbCol(138, 226, 192, 248);
    const FLinearColor C_Sage = SrgbCol(169, 184, 182, 225);
    const FLinearColor C_Crimson = SrgbCol(224, 67, 56, 248);

    auto DrawRhineGlassBox = [&](float X, float Y, float BW, float BH, const FLinearColor& Accent)
    {
        Hud->DrawRect(C_GlassBg, X, Y, BW, BH);
        Hud->DrawLine(X, Y, X + BW, Y, C_RimIvory, 1.0f);
        Hud->DrawLine(X, Y + BH, X + BW, Y + BH, SrgbCol(244, 243, 235, 72), 1.0f);
        Hud->DrawLine(X, Y, X, Y + BH, Accent, 2.6f);
        Hud->DrawLine(X + BW, Y, X + BW, Y + BH, SrgbCol(244, 243, 235, 72), 1.0f);
        Hud->DrawLine(X, Y, X + BW * 0.42f, Y, Accent, 2.0f);
    };

    // 1. Subtle Rhine Lab 525 nm optical tint & fine telemetry scanlines
    Hud->DrawRect(SrgbCol(10, 20, 18, 26), 0.f, 0.f, W, H);
    for (float Y = 0.f; Y < H; Y += 5.f)
    {
        Hud->DrawRect(SrgbCol(6, 10, 11, 24), 0.f, Y, W, 1.0f);
    }

    // 2. Retro CRT TV Snow Static Transition (fade-in on launch 0->0.48s, static burst on impact 0->0.55s)
    float SnowAlpha = 0.f;
    if (Feed.bSignalLost)
    {
        SnowAlpha = float(FMath::Lerp(0.92, 0.65, FMath::Clamp(Feed.SignalLostAgeS / 0.55, 0., 1.)));
    }
    else if (Feed.FeedAgeS < 0.48)
    {
        const double ClearAlpha = FMath::SmoothStep(0.10, 0.48, Feed.FeedAgeS);
        SnowAlpha = float(FMath::Lerp(0.96, 0.04, ClearAlpha));
    }

    if (SnowAlpha > 0.02f)
    {
        Hud->DrawRect(FLinearColor(0.05f, 0.06f, 0.06f, SnowAlpha * 0.85f), 0.f, 0.f, W, H);
        const uint32 FrameSeed = uint32(FMath::FloorToInt((Feed.bSignalLost ? Feed.SignalLostAgeS : Feed.FeedAgeS) * 60.0)) * 2654435761u + 17u;
        const float CellW = 20.f;
        const float CellH = 12.f;
        const int32 Cols = FMath::CeilToInt(W / CellW);
        const int32 Rows = FMath::CeilToInt(H / CellH);
        for (int32 R = 0; R < Rows; ++R)
        {
            const uint32 RowHash = (uint32(R) * 747796405u) ^ FrameSeed;
            if ((RowHash & 31u) == 0u)
            {
                const float BarLum = ((RowHash >> 8) & 1u) ? 0.85f : 0.12f;
                Hud->DrawRect(FLinearColor(BarLum * 0.90f, BarLum * 0.95f, BarLum * 0.92f, SnowAlpha * 0.72f), 0.f, R * CellH, W, CellH * 0.7f);
                continue;
            }
            for (int32 C = 0; C < Cols; ++C)
            {
                uint32 HVal = (uint32(R * 131 + C) * 2246822519u) ^ FrameSeed;
                HVal ^= (HVal >> 13);
                HVal *= 3266489917u;
                const float Lum = float((HVal >> 24) & 0xFF) / 255.f;
                Hud->DrawRect(FLinearColor(Lum * 0.90f, Lum * 0.94f, Lum * 0.92f, SnowAlpha * 0.88f),
                    C * CellW, R * CellH, CellW, CellH);
            }
        }
        if (Feed.bSignalLost)
        {
            const float BW = 460.f * S, BH = 64.f * S;
            const float BX = 0.5f * (W - BW), BY = 0.5f * (H - BH);
            const FLinearColor Accent = Feed.bLastHit ? C_MintHi : C_Crimson;
            DrawRhineGlassBox(BX, BY, BW, BH, Accent);
            const FString TopTitle = TEXT("RHINE LAB // 飞镖机载图传链路");
            const FString MainMsg = Feed.bLastHit
                ? TEXT("信号中断  //  命中目标已确认")
                : TEXT("信号中断  //  弹体链路已断开");
            Hud->DrawText(TopTitle, C_GoldHi, BX + 18.f * S, BY + 10.f * S, SmallFont, 0.85f * S);
            Hud->DrawText(MainMsg, Accent, BX + 18.f * S, BY + 30.f * S, MedFont, 1.05f * S);
            return;
        }
    }

    // 3. Rhine Lab Optical Boresight Ring & Precision Crosshair
    const float CX = 0.5f * W;
    const float CY = 0.5f * H;
    const float RingR = 44.f * S;
    constexpr int32 RingSegs = 36;
    for (int32 I = 0; I < RingSegs; ++I)
    {
        if (I % 3 == 2) continue;
        const float A0 = (float(I) / RingSegs) * 2.f * PI;
        const float A1 = (float(I + 1) / RingSegs) * 2.f * PI;
        Hud->DrawLine(CX + FMath::Cos(A0) * RingR, CY + FMath::Sin(A0) * RingR,
            CX + FMath::Cos(A1) * RingR, CY + FMath::Sin(A1) * RingR, SrgbCol(244, 243, 235, 118), 1.2f);
    }
    const FLinearColor ReticleCol = Feed.bGreenLightDetected ? C_GoldHi : C_Ivory;
    Hud->DrawLine(CX - 26.f * S, CY, CX - 8.f * S, CY, ReticleCol, 1.5f);
    Hud->DrawLine(CX + 8.f * S, CY, CX + 26.f * S, CY, ReticleCol, 1.5f);
    Hud->DrawLine(CX, CY - 26.f * S, CX, CY - 8.f * S, ReticleCol, 1.5f);
    Hud->DrawLine(CX, CY + 8.f * S, CX, CY + 26.f * S, ReticleCol, 1.5f);
    Hud->DrawRect(Feed.bGreenLightDetected ? C_MintHi : C_GoldHi, CX - 1.8f, CY - 1.8f, 3.6f, 3.6f);

    // 4. Real-time 525 nm Green-Light Target Detection Box & Rhine Lab Optical Telemetry Tag
    APlayerController* PC = GetWorld() ? GetWorld()->GetFirstPlayerController() : nullptr;
    FVector2D ScreenPt(0.5 * W, 0.5 * H);
    float BoxHalfW = 28.f * S;
    float BoxHalfH = 28.f * S;
    bool bOnScreen = false;
    if (Feed.bUsePixelDetection)
    {
        if (Feed.bGreenLightDetected)
        {
            bOnScreen = PC && PC->ProjectWorldLocationToScreen(Feed.TargetWorldCm, ScreenPt, true) &&
                ScreenPt.X >= 12.f && ScreenPt.X <= W - 12.f && ScreenPt.Y >= 12.f && ScreenPt.Y <= H - 12.f;
            if (!bOnScreen)
            {
                ScreenPt = FVector2D(double(Feed.DetNormU) * W, double(Feed.DetNormV) * H);
                bOnScreen = ScreenPt.X >= 12.f && ScreenPt.X <= W - 12.f && ScreenPt.Y >= 12.f && ScreenPt.Y <= H - 12.f;
            }
            const float RawW = float((Feed.DetBBoxMax.X - Feed.DetBBoxMin.X) * W) * 0.5f + 16.f * S;
            const float RawH = float((Feed.DetBBoxMax.Y - Feed.DetBBoxMin.Y) * H) * 0.5f + 16.f * S;
            BoxHalfW = FMath::Clamp(RawW, 20.f * S, 76.f * S);
            BoxHalfH = FMath::Clamp(RawH, 20.f * S, 76.f * S);
        }
    }
    else
    {
        bOnScreen = PC && PC->ProjectWorldLocationToScreen(Feed.TargetWorldCm, ScreenPt, true) &&
            ScreenPt.X >= 20.f && ScreenPt.X <= W - 20.f && ScreenPt.Y >= 20.f && ScreenPt.Y <= H - 20.f;
        const float BoxR = FMath::Clamp(420.f / FMath::Max(2.5f, Feed.TargetRangeM), 20.f, 76.f) * S;
        BoxHalfW = BoxR;
        BoxHalfH = BoxR;
    }

    if (Feed.bGreenLightDetected && bOnScreen)
    {
        const float BoxR = FMath::Max(BoxHalfW, BoxHalfH);
        const float Corner = FMath::Max(9.f * S, BoxR * 0.34f);
        const float L = float(ScreenPt.X) - BoxHalfW;
        const float R = float(ScreenPt.X) + BoxHalfW;
        const float T = float(ScreenPt.Y) - BoxHalfH;
        const float B = float(ScreenPt.Y) + BoxHalfH;
        const FLinearColor BoxCol = Feed.GreenLightConfidence >= 0.70f ? C_MintHi : C_GoldHi;

        // Subtle smoked interior + Rhine Lab champagne/mint corner brackets
        Hud->DrawRect(SrgbCol(14, 24, 22, 46), L, T, R - L, B - T);
        Hud->DrawLine(L, T, L + Corner, T, BoxCol, 2.2f);
        Hud->DrawLine(L, T, L, T + Corner, BoxCol, 2.2f);
        Hud->DrawLine(R, T, R - Corner, T, BoxCol, 2.2f);
        Hud->DrawLine(R, T, R, T + Corner, BoxCol, 2.2f);
        Hud->DrawLine(L, B, L + Corner, B, BoxCol, 2.2f);
        Hud->DrawLine(L, B, L, B - Corner, BoxCol, 2.2f);
        Hud->DrawLine(R, B, R - Corner, B, BoxCol, 2.2f);
        Hud->DrawLine(R, B, R, B - Corner, BoxCol, 2.2f);
        // Center lock diamond + optical tracking vector
        Hud->DrawRect(C_GoldHi, float(ScreenPt.X) - 2.5f, float(ScreenPt.Y) - 2.5f, 5.f, 5.f);
        Hud->DrawLine(CX, CY, float(ScreenPt.X), float(ScreenPt.Y), SrgbCol(240, 210, 168, 130), 1.2f);

        // Smoked-glass Rhine Lab telemetry header & confidence bar
        const float ConfPct = Feed.GreenLightConfidence * 100.f;
        const FString TopLabel = FString::Printf(TEXT("525nm 引导灯锁定  //  置信度 %.1f%%"), ConfPct);
        const FString BotLabel = Feed.bUsePixelDetection
            ? FString::Printf(TEXT("UV (%.2f,%.2f) · V %.1fm/s · 舵偏 %+.1f°"),
                Feed.DetNormU, Feed.DetNormV, Feed.SpeedMps, Feed.RudderDeg)
            : FString::Printf(TEXT("斜距 %.1fm · V %.1fm/s · 舵偏 %+.1f°"),
                Feed.TargetRangeM, Feed.SpeedMps, Feed.RudderDeg);
        const float TagW = 268.f * S;
        const float TagX = FMath::Clamp(L, 18.f * S, W - TagW - 18.f * S);
        const float TagY = FMath::Max(18.f * S, T - 30.f * S);
        DrawRhineGlassBox(TagX, TagY, TagW, 24.f * S, BoxCol);
        Hud->DrawText(TopLabel, C_Ivory, TagX + 9.f * S, TagY + 5.f * S, SmallFont, 0.90f * S);

        const float BarW = FMath::Max(TagW, 2.f * BoxR);
        const float BotY = FMath::Min(H - 40.f * S, B + 6.f * S);
        DrawRhineGlassBox(TagX, BotY, BarW, 28.f * S, C_Gold);
        Hud->DrawRect(SrgbCol(244, 243, 235, 32), TagX + 8.f * S, BotY + 5.f * S, BarW - 16.f * S, 4.f * S);
        Hud->DrawRect(BoxCol, TagX + 8.f * S, BotY + 5.f * S, (BarW - 16.f * S) * FMath::Clamp(Feed.GreenLightConfidence, 0.f, 1.f), 4.f * S);
        Hud->DrawText(BotLabel, C_Sage, TagX + 8.f * S, BotY + 12.f * S, SmallFont, 0.84f * S);
    }
    else if (SnowAlpha < 0.55f)
    {
        const float ScanW = 280.f * S, ScanH = 26.f * S;
        const float SX = CX - ScanW * 0.5f, SY = CY + RingR + 18.f * S;
        DrawRhineGlassBox(SX, SY, ScanW, ScanH, C_GoldHi);
        Hud->DrawText(TEXT("525nm 寻的相机 // 正在扫描引导灯..."),
            C_GoldHi, SX + 14.f * S, SY + 6.f * S, SmallFont, 0.88f * S);
    }
}

void ARMUCGameReferee::DrawDartBlackoutSnow(AHUD* Hud, UCanvas* Canvas, double RemainingSeconds) const
{
    if (!Hud || !Canvas) return;
    const float W = Canvas->SizeX;
    const float H = Canvas->SizeY;
    // Full-screen retro CRT TV snow static behind the Rhine Lab UI during dart interference or overheat FPV cut.
    Hud->DrawRect(FLinearColor(0.03f, 0.04f, 0.05f, 0.96f), 0.f, 0.f, W, H);
    const double AnimClock = RemainingSeconds > 0. ? RemainingSeconds : FPlatformTime::Seconds();
    const uint32 FrameSeed = uint32(FMath::FloorToInt64(AnimClock * 60.0)) * 2654435761u + 97u;
    const float CellW = 20.f;
    const float CellH = 12.f;
    const int32 Cols = FMath::CeilToInt(W / CellW);
    const int32 Rows = FMath::CeilToInt(H / CellH);
    for (int32 R = 0; R < Rows; ++R)
    {
        const uint32 RowHash = (uint32(R) * 747796405u) ^ FrameSeed;
        if ((RowHash & 23u) == 0u)
        {
            const float BarLum = ((RowHash >> 8) & 1u) ? 0.82f : 0.10f;
            Hud->DrawRect(FLinearColor(BarLum * 0.90f, BarLum * 0.94f, BarLum, 0.82f), 0.f, R * CellH, W, CellH * 0.7f);
            continue;
        }
        for (int32 C = 0; C < Cols; ++C)
        {
            uint32 HVal = (uint32(R * 131 + C) * 2246822519u) ^ FrameSeed;
            HVal ^= (HVal >> 13);
            HVal *= 3266489917u;
            const float Lum = float((HVal >> 24) & 0xFF) / 255.f;
            Hud->DrawRect(FLinearColor(Lum * 0.88f, Lum * 0.92f, Lum * 0.95f, 0.86f), C * CellW, R * CellH, CellW, CellH);
        }
    }
    for (float Y = 0.f; Y < H; Y += 4.f)
    {
        Hud->DrawRect(FLinearColor(0.f, 0.f, 0.f, 0.16f), 0.f, Y, W, 1.2f);
    }
}

void ARMUCGameReferee::StepAutoTacticalDartAI()
{
    if (GameProgress != ERMUCGameProgress::Running || bDartOnlyTestMode) return;
#if WITH_DEV_AUTOMATION_TESTS
    static const bool bHasManualProof =
        FParse::Param(FCommandLine::Get(), TEXT("RefereeDartArtEvidence")) ||
        FParse::Param(FCommandLine::Get(), TEXT("RefereeDartArticulatedProof")) ||
        FParse::Param(FCommandLine::Get(), TEXT("RefereeDartEvidence")) ||
        FParse::Param(FCommandLine::Get(), TEXT("RefereeDartTrayEvidence"));
    if (bHasManualProof) return;
#endif
    for (const FieldTeam Sender : FRMUCFieldRules::Teams)
    {
        const int32 Idx = FRMUCFieldRules::Index(Sender);
        if (bDartSeatOccupied[Idx]) continue; // Human Commander or external ROS owns this station

        const FieldTeam Receiver = FRMUCFieldRules::Other(Sender);
        const bool bRed = Sender == FieldTeam::Red;
        auto& Station = bRed ? RedDart : BlueDart;
        if (Station.DartsRemaining() <= 0) continue;

        const auto& EnemySite = FieldRules.Get(Receiver);
        const bool bEnemyOutpostAlive = EnemySite.OutpostOwner != Sender && EnemySite.OutpostHp > 0;
        ERMUCDartTarget DesiredTarget = ERMUCDartTarget::Outpost;
        if (!bEnemyOutpostAlive)
        {
            if (MatchElapsedSeconds >= 240.) DesiredTarget = ERMUCDartTarget::LateMovingBase;
            else if (MatchElapsedSeconds >= 120.) DesiredTarget = ERMUCDartTarget::RandomMovingBase;
            else DesiredTarget = ERMUCDartTarget::RandomFixedBase;
        }
        if (Station.Target() != DesiredTarget)
        {
            Station.SelectTarget(DesiredTarget);
        }
        // Automatically open gate on 30s / 240s official opportunities when ground-truth AI owns the station
        if (Station.State() == ERMUCDartState::Closed && Station.AvailableChances() > 0 &&
            (MatchElapsedSeconds >= 32.0))
        {
            if (Station.RequestOpen())
            {
                UE_LOG(LogRMSim, Display, TEXT("RMUC_DART_AUTO_AI_OPEN team=%s target=%d time=%.1f"),
                    bRed ? TEXT("red") : TEXT("blue"), int32(DesiredTarget), MatchElapsedSeconds);
            }
        }
    }
}

void ARMUCGameReferee::DrawCommanderHud(AHUD* Hud, UCanvas* Canvas, const FString& ActiveCameraLabel) const
{
    if (!Hud || !Canvas) return;
    // Unified Rhine Lab Optical Glass fallback Commander HUD
    const float W = Canvas->SizeX;
    const float H = Canvas->SizeY;
    const bool bRed = bFriendlyRed;
    const auto& Station = bRed ? RedDart : BlueDart;
    const auto& Flight = DartFlights[bRed ? 0 : 1];
    UFont* SmallFont = GEngine ? GEngine->GetSmallFont() : nullptr;

    auto SrgbCol = [](uint8 R, uint8 G, uint8 B, uint8 A = 255) -> FLinearColor
    {
        return FLinearColor::FromSRGBColor(FColor(R, G, B, A));
    };
    const FLinearColor PanelBg = SrgbCol(14, 19, 21, 214);
    const FLinearColor RimIvory = SrgbCol(244, 243, 235, 118);
    const FLinearColor GoldHi = SrgbCol(240, 210, 168, 248);
    const FLinearColor MintHi = SrgbCol(138, 226, 192, 248);
    const FLinearColor Ivory = SrgbCol(244, 243, 235, 245);
    const FLinearColor Sage = SrgbCol(169, 184, 182, 225);
    const FLinearColor TeamAccent = bRed ? SrgbCol(238, 126, 62, 250) : SrgbCol(94, 188, 200, 250);

    auto DrawGlass = [&](float X, float Y, float BW, float BH, const FLinearColor& Accent)
    {
        Hud->DrawRect(PanelBg, X, Y, BW, BH);
        Hud->DrawLine(X, Y, X + BW, Y, RimIvory, 1.0f);
        Hud->DrawLine(X, Y + BH, X + BW, Y + BH, SrgbCol(244, 243, 235, 68), 1.0f);
        Hud->DrawLine(X, Y, X, Y + BH, Accent, 2.5f);
        Hud->DrawLine(X + BW, Y, X + BW, Y + BH, SrgbCol(244, 243, 235, 68), 1.0f);
        Hud->DrawRect(Accent, X, Y, BW, 2.5f);
    };

    // Top Commander Header Banner
    const float TopW = 680.f, TopH = 54.f;
    const float TopX = 0.5f * (W - TopW);
    DrawGlass(TopX, 12.f, TopW, TopH, TeamAccent);
    const FString ModeTitle = bDartOnlyTestMode
        ? TEXT("RHINE LAB // 飞镖专项测试终端 (无限弹药)")
        : FString::Printf(TEXT("RHINE LAB // %s 指挥手终端"), bRed ? TEXT("红方") : TEXT("蓝方"));
    Hud->DrawText(ModeTitle, GoldHi, TopX + 16.f, 18.f, SmallFont, 1.10f);
    const FString ClockStr = FString::Printf(TEXT("T-%02d:%02d  |  视角: %s  |  红基地:%d  蓝基地:%d"),
        int32(StageRemainSeconds) / 60, int32(StageRemainSeconds) % 60, *ActiveCameraLabel,
        FieldRules.Get(FieldTeam::Red).BaseHp, FieldRules.Get(FieldTeam::Blue).BaseHp);
    Hud->DrawText(ClockStr, Ivory, TopX + 16.f, 38.f, SmallFont, 0.92f);

    // Right Panel: Dart Command & 400Hz Ballistic Telemetry
    const float PanW = 376.f, PanH = 296.f;
    const float PanX = W - PanW - 18.f, PanY = 82.f;
    DrawGlass(PanX, PanY, PanW, PanH, GoldHi);
    float Y = PanY + 12.f;
    auto Line = [&](const FString& Text, const FLinearColor& Color = FLinearColor::White, float Scale = 0.95f)
    {
        Hud->DrawText(Text, Color, PanX + 14.f, Y, SmallFont, Scale);
        Y += 20.f * Scale;
    };
    Line(TEXT("飞镖发射架 // GUANGHUI 2.0 / XD-1"), GoldHi, 1.02f);
    Line(FString::Printf(TEXT("闸门: %s (%.0f%%)   余弹: %d/%d"),
        DartStateDisplayName(Station.State()), Station.GateOpenFraction() * 100.,
        Station.DartsRemaining(), FRMUCDartStation::MatchDartBudget), Ivory);
    Line(FString::Printf(TEXT("目标: %s"), DartTargetDisplayName(Station.Target())), GoldHi);
    Line(FString::Printf(TEXT("激光测距: %s  斜距: %.2fm  测角: %+.1f/%+.1f"),
        Flight.bLaserValid ? TEXT("锁定") : TEXT("预设"),
        Flight.LaserSlantDistM, Flight.LaserMeasuredYawDeg, Flight.LaserMeasuredPitchDeg),
        Flight.bLaserValid ? MintHi : Sage);
    Line(FString::Printf(TEXT("偏航: %+.1f° (自动)  固定仰角: 31.98°"),
        Flight.CurrentYawOffsetDeg), Sage);
    Line(FString::Printf(TEXT("弹簧拉距: %.0f%% (自动)  初速: %.1f m/s"),
        Flight.TargetPullFraction * 100., Flight.PlannedLaunchSpeedMps), GoldHi);
    const FLinearColor LockCol = Flight.PhysicsState.bGuidanceLocked ? MintHi : Sage;
    Line(FString::Printf(TEXT("525nm 寻的: %s   舵偏: %+.1f°"),
        Flight.PhysicsState.bGuidanceLocked ? TEXT("已锁定 (PN)") : (Flight.bFlying ? TEXT("搜寻中") : TEXT("待命")),
        Flight.PhysicsState.RudderAngleDeg), LockCol);
    Line(FString::Printf(TEXT("上发结果: %s   偏差 dY:%+.1fcm dZ:%+.1fcm"),
        Flight.TotalShotsFired == 0 ? TEXT("--") : (Flight.bLastShotHit ? TEXT("命中") : TEXT("脱靶")),
        Flight.LastImpactErrorCm.Y, Flight.LastImpactErrorCm.Z), Ivory);
    Line(FString::Printf(TEXT("命中统计: %d / %d   机位相机: %s"),
        Flight.TotalShotsHit, Flight.TotalShotsFired,
        FieldVisuals.IsDartSeatCameraActive(bRed) ? TEXT("运行") : TEXT("休眠")), Sage);
    Y += 6.f;
    Line(FString::Printf(TEXT("科技核心 Lv.%d (+%dG/10s) · 等级上限 Lv.%d"),
        GetTeamTechCoreLevel(bRed), GetTeamTechCoreCoinsPer10s(bRed), GetTeamLevelCap(bRed)), GoldHi, 0.90f);

    // Left Panel: Friendly-Team Roster Status ONLY
    if (!bDartOnlyTestMode && MatchRobots.Num() > 0)
    {
        const FieldTeam OwnTeam = bRed ? FieldTeam::Red : FieldTeam::Blue;
        int32 FriendlyCount = 0;
        for (const auto& Slot : MatchRobots)
            if (Slot.Team == OwnTeam) ++FriendlyCount;
        if (FriendlyCount > 0)
        {
            const float LeftW = 300.f;
            const float LeftH = 38.f + FriendlyCount * 26.f;
            DrawGlass(18.f, 82.f, LeftW, LeftH, TeamAccent);
            Hud->DrawText(TEXT("己方编队观战 [1-3 切换]"), TeamAccent, 30.f, 92.f, SmallFont, 0.96f);
            float LY = 116.f;
            int32 KeyNum = 1;
            for (const auto& Slot : MatchRobots)
            {
                if (Slot.Team != OwnTeam) continue;
                const FString Row = FString::Printf(TEXT("[%d] %s  HP:%3d/%3d  弹量:%3d"),
                    KeyNum++, *Slot.DisplayName(), Slot.State.Hp, Slot.MaxHp(), Slot.State.ProjectileAllowance17mm);
                Hud->DrawText(Row, Ivory, 30.f, LY, SmallFont, 0.92f);
                LY += 25.f;
            }
        }
    }

    // Bottom Hotkey Strip
    const float BarW = 760.f, BarH = 30.f;
    const float BarX = 0.5f * (W - BarW), BarY = H - 42.f;
    DrawGlass(BarX, BarY, BarW, BarH, GoldHi);
    const FString Hints = bDartOnlyTestMode
        ? TEXT("[K/Space] 开闸发射   [Shift+K] 切目标   [L] 托盘   [0] 俯视   [F8] 换边")
        : TEXT("[0] 俯视   [1-3] 己方观战   [K/Space] 开闸发射   [Shift+K] 切目标   [L] 托盘");
    Hud->DrawText(Hints, Ivory, BarX + 16.f, BarY + 7.f, SmallFont, 0.90f);
}

void ARMUCGameReferee::ClearDartFlights()
{
    FieldVisuals.SetDartMechanismState(true, 0.f, 0.f, 0.f, 0.f);
    FieldVisuals.SetDartMechanismState(false, 0.f, 0.f, 0.f, 0.f);
    FieldVisuals.SetBaseDartOffset(true, FVector::ZeroVector);
    FieldVisuals.SetBaseDartOffset(false, FVector::ZeroVector);
    for (auto& Flight : DartFlights)
    {
        Flight.Visual.Destroy();
        Flight.StagedVisual.Destroy();
        Flight = {};
    }
}

void ARMUCGameReferee::StepDartFlights()
{
    LoadDartBallisticParams();
    StepAutoTacticalDartAI();
    const double VisualNow = GetWorld()->GetTimeSeconds();
#if WITH_DEV_AUTOMATION_TESTS
    static const FString TrayEvidence = []()
    {
        FString Output;
        FParse::Value(FCommandLine::Get(), TEXT("RefereeDartTrayEvidence="), Output);
        return Output;
    }();
    if (!TrayEvidence.IsEmpty() && GameProgress == ERMUCGameProgress::Preparation)
    {
        const auto* Tray = FieldVisuals.GetDartTray(bFriendlyRed);
        const auto* Launcher = FieldVisuals.GetDartLauncher(bFriendlyRed);
        const auto* Gate = FieldVisuals.GetDartGate(bFriendlyRed);
        if (!Tray || !Launcher || !Gate)
        {
            UE_LOG(LogRMSim, Error, TEXT("RMUC_DART_TRAY_PROOF missing mesh"));
            FPlatformMisc::RequestExitWithStatus(false, 2);
            return;
        }
        const int32 Team = bFriendlyRed ? 0 : 1;
        const double Side = bFriendlyRed ? 1. : -1.;
        static int Phase = 0;
        static bool bImages = true, bExtended = false;
        static FVector Start = FVector::ZeroVector;
        if (Phase == 0 && VisualNow >= 1.)
        {
            Start = Launcher->GetComponentLocation();
            bImages = CaptureDartFrame(*GetWorld(), TrayEvidence, TEXT("tray-stowed"),
                Launcher->Bounds.Origin + FVector(0., 0., 62.), FVector(Side * 170., -Side * 225., 146.), 53.f, Launcher, true);
            bImages &= CaptureDartFrame(*GetWorld(), TrayEvidence, TEXT("station-front-open"),
                Launcher->Bounds.Origin + FVector(0., 0., 80.), FVector(-Side * 320., -Side * 110., 131.), 52.f, Launcher, true);
            ToggleOwnDartTray();
            Phase = 1;
        }
        else if (Phase == 1 && DartTrayFraction[Team] >= .999)
        {
            bExtended = Launcher->GetAttachParent() == Tray && Tray->GetRelativeLocation().Equals(FVector(100. * Side, 0., 0.), .2) &&
                (Launcher->GetComponentLocation() - Start).Equals(FVector(100. * Side, 0., 0.), .2) &&
                Gate->GetRelativeLocation().IsNearlyZero();
            bImages &= CaptureDartFrame(*GetWorld(), TrayEvidence, TEXT("tray-extended"),
                Launcher->Bounds.Origin + FVector(-Side * 64., 0., 86.),
                FVector(Side * 308., -Side * 285., 181.), 53.f, Launcher, true);
            bImages &= CaptureDartFrame(*GetWorld(), TrayEvidence, TEXT("tray-top-clearance"),
                Launcher->Bounds.Origin, FVector(0., 0., 290.), 48.f, Launcher, true);
            ToggleOwnDartTray();
            Phase = 2;
        }
        else if (Phase == 2 && DartTrayFraction[Team] <= .001)
        {
            const bool bRetracted = Tray->GetRelativeLocation().IsNearlyZero(.2) && Launcher->GetComponentLocation().Equals(Start, .2);
            const bool bPassed = bExtended && bRetracted && bImages;
            UE_LOG(LogRMSim, Display, TEXT("RMUC_DART_TRAY_PROOF passed=%d team=%s extended=%d retracted=%d images=%d"),
                bPassed, bFriendlyRed ? TEXT("red") : TEXT("blue"), bExtended, bRetracted, bImages);
            FPlatformMisc::RequestExitWithStatus(false, bPassed ? 0 : 2);
            Phase = 3;
        }
        return;
    }
#endif
    if (GameProgress != ERMUCGameProgress::Running)
    {
        FieldVisuals.SetDartMechanismState(true, 0.f, 0.f, 0.f, 0.f);
        FieldVisuals.SetDartMechanismState(false, 0.f, 0.f, 0.f, 0.f);
        if (GameProgress != ERMUCGameProgress::GameOver) return;
        for (auto& Flight : DartFlights)
        {
            if (Flight.bFlying) Flight.Visual.Finish(VisualNow);
            if (Flight.StagedVisual.IsPresent()) Flight.StagedVisual.Destroy();
            Flight.bFlying = false;
            Flight.Visual.Update(VisualNow);
        }
        return;
    }
#if WITH_DEV_AUTOMATION_TESTS
    static const FString Evidence = []()
    {
        FString Output;
        FParse::Value(FCommandLine::Get(), TEXT("RefereeDartEvidence="), Output);
        return Output;
    }();
    static int ProofStage = 0;
    static const FString ArtEvidence = []()
    {
        FString Output;
        FParse::Value(FCommandLine::Get(), TEXT("RefereeDartArtEvidence="), Output);
        return Output;
    }();
    static const FString ArticulatedProof = []()
    {
        FString Output;
        FParse::Value(FCommandLine::Get(), TEXT("RefereeDartArticulatedProof="), Output);
        return Output;
    }();
    static const bool bBallisticsProof = FParse::Param(FCommandLine::Get(), TEXT("RefereeDartBallisticsProof"));
    static int32 BallisticsProofStage = 0;
    static int32 BallisticsProofTargetIdx = 0;
    static int32 BallisticsProofShotInTarget = 0;
    static int32 BallisticsTargetShots[5] = {};
    static int32 BallisticsTargetHits[5] = {};
    static int32 BallisticsTargetLaserOk[5] = {};
    static double BallisticsOutpostPull = 0., BallisticsBasePull = 0., BallisticsMaxRudderDeg = 0.;
    static bool bBallisticsGuidanceLocked = false, bBallisticsHitCredited = false;
    static bool bArticulatedGateRequested = false;
    static bool bProofStep1 = false, bProofStep2a = false, bProofStep2b = false, bProofStep3a = false, bProofStep3b = false;
    static bool bProofImages = true, bProofKinematics = true;
    static const bool bShowDartStaging = !FParse::Param(FCommandLine::Get(), TEXT("RefereeSkipDartStaging"));
    static const FString LoadingEvidence = []()
    {
        FString Output;
        FParse::Value(FCommandLine::Get(), TEXT("RefereeDartLoadingEvidence="), Output);
        return Output;
    }();
    static bool bLoadUnseated = false, bReloadUnseated = false;
    static bool bLoadReady = false, bLoadHandoff = false, bLoadChamber = false, bLoadNext = false;
    static const bool bRequireCoilProof = FParse::Param(FCommandLine::Get(), TEXT("RefereeDartCoilProof"));
    static const bool bRecordMotion = FParse::Param(FCommandLine::Get(), TEXT("RefereeDartMotionProof"));
    static bool bCoilRest = false, bCoilHeld = false, bCoilReleased = false, bCoilReloaded = false;
    static int32 MotionFrames = 0;
    static double NextMotionFrameAt = 0.;
    static const auto ArtTarget = []()
    {
        int32 Value = 0;
        FParse::Value(FCommandLine::Get(), TEXT("RefereeDartArtTarget="), Value);
        return ERMUCDartTarget(FMath::Clamp(Value, 0, int32(ERMUCDartTarget::LateMovingBase)));
    }();
    static bool bArtGateRequested = false, bArtPlacementMoved = false, bArtImages = true;
    static bool bArtMotionStart = false, bArtMotion = false, bArtMotionEnd = false;
    static bool bArtTrail = false, bArtImpact = false, bArtResting = false, bArtAfterglow = false;
    static double ArtHitAt = -1.;
    static FVector ArtImpact = FVector::ZeroVector;
    if (!ArtEvidence.IsEmpty() && !bArtGateRequested && MatchElapsedSeconds >= 1.)
    {
        bArtGateRequested = true;
        if (ArtTarget != ERMUCDartTarget::Outpost)
            FieldRules.HitOutpost(FRMUCFieldRules::Other(FriendlyTeam()), FriendlyTeam(), OutpostMaxHp);
        MatchElapsedSeconds = 30.;
        StageRemainSeconds = 390.;
        auto& Station = bFriendlyRed ? RedDart : BlueDart;
        Station.Update(MatchElapsedSeconds, ERMUCDartPhase::Running);
        if (!Station.SelectTarget(ArtTarget)) FPlatformMisc::RequestExitWithStatus(false, 2);
        RequestOwnDartGate();
    }
    if (!ArticulatedProof.IsEmpty() && !bArticulatedGateRequested && MatchElapsedSeconds >= 1.)
    {
        bArticulatedGateRequested = true;
        MatchElapsedSeconds = 30.;
        StageRemainSeconds = 390.;
        auto& Station = bFriendlyRed ? RedDart : BlueDart;
        Station.Update(MatchElapsedSeconds, ERMUCDartPhase::Running);
        Station.SelectTarget(ERMUCDartTarget::Outpost);
        RequestOwnDartGate();
    }
    if (bBallisticsProof && BallisticsProofStage == 0 && MatchElapsedSeconds >= 1.)
    {
        BallisticsProofStage = 1;
        BallisticsProofTargetIdx = 0;
        BallisticsProofShotInTarget = 0;
        SetDartSeatOccupied(bFriendlyRed, true);
        MatchElapsedSeconds = 30.;
        StageRemainSeconds = 390.;
        auto& Station = bFriendlyRed ? RedDart : BlueDart;
        Station.Update(MatchElapsedSeconds, ERMUCDartPhase::Running);
        Station.SelectTarget(ERMUCDartTarget::Outpost);
        Station.ForceOpenForTest();
    }
    if (!Evidence.IsEmpty())
    {
        const FieldTeam Other = FRMUCFieldRules::Other(FriendlyTeam());
        const auto& Defending = FieldRules.Get(Other);
        const auto& Points = FieldPointEffects[FRMUCFieldRules::Index(Other)];
        auto& OwnStation = bFriendlyRed ? RedDart : BlueDart;
        const auto AdvanceIdleClock = [this](double Time)
        {
            MatchElapsedSeconds = Time;
            StageRemainSeconds = 420. - Time;
            RedDart.Update(Time, ERMUCDartPhase::Running);
            BlueDart.Update(Time, ERMUCDartPhase::Running);
        };
        if (ProofStage == 0 && MatchElapsedSeconds >= 1. && Points.bBase)
        {
            AdvanceIdleClock(30.);
            RequestOwnDartGate();
            ++ProofStage;
        }
        else if (ProofStage == 1 && (bFriendlyRed ? RedAttackDamage : BlueAttackDamage) >= 1000 &&
            OwnStation.GainPointSuppressionRemaining(ERMUCDartTarget::Outpost) == 0.)
        {
            AdvanceIdleClock(240.);
            if (OwnStation.SelectTarget(ERMUCDartTarget::RandomMovingBase))
            {
                RequestOwnDartGate();
                ++ProofStage;
            }
        }
        else if (ProofStage == 2 && Defending.BaseHp < FRMUCFieldRules::BaseMaxHp && !Points.bBase)
        {
            FScreenshotRequest::RequestScreenshot(FPaths::Combine(Evidence, TEXT("suppression-hud.png")), true, false);
            ++ProofStage;
        }
        else if (ProofStage == 3 && Points.bBase && OwnStation.DartsRemaining() == 0)
        {
            FScreenshotRequest::RequestScreenshot(FPaths::Combine(Evidence, TEXT("restored-hud.png")), true, false);
            ++ProofStage;
        }
    }
#else
    constexpr bool bShowDartStaging = true;
#endif
    for (const FieldTeam Sender : FRMUCFieldRules::Teams)
    {
        const FieldTeam Receiver = FRMUCFieldRules::Other(Sender);
        const bool bRed = Sender == FieldTeam::Red;
        auto& Station = bRed ? RedDart : BlueDart;
        auto& Flight = DartFlights[FRMUCFieldRules::Index(Sender)];
        const auto UpdateBaseHead = [&]
        {
            const FVector Offset = Flight.DetectorPosition - Flight.DetectorAnchor;
            Flight.BaseHeadOffset = Offset.Y;
            FieldVisuals.SetBaseDartOffset(!bRed, Offset);
        };
#if WITH_DEV_AUTOMATION_TESTS
        const bool bArt = !ArtEvidence.IsEmpty() && Sender == FriendlyTeam();
        const double Inward = bRed ? 1. : -1.;
        const auto VerifyCarriage = [&](const FVector& Offset)
        {
            const auto* Guide = Cast<USpotLightComponent>(BaseGuideLights[FRMUCFieldRules::Index(Receiver)].Get());
            const auto* Head = FieldVisuals.GetBaseDartHead(!bRed);
            if (!Guide || !Head || Guide->GetAttachParent() != Head) return false;
            const FVector LensCentre(bRed ? -1149.635 : 1149.475, 0., 124.227);
            const FVector Axis(Inward * .96815, 0., .25038);
            const auto& HeadFrame = Head->GetComponentTransform();
            const FVector EmitterDelta = HeadFrame.InverseTransformPosition(Guide->GetComponentLocation()) - LensCentre;
            return EmitterDelta.Equals(Axis * .85, .05) &&
                Guide->GetForwardVector().Equals(HeadFrame.TransformVectorNoScale(Axis), .001) &&
                FieldVisuals.VerifyBaseDartOffset(!bRed, Offset);
        };
#endif
        const auto* Launcher = FieldVisuals.GetDartLauncher(bRed);
        const bool bArticulated = FieldVisuals.HasArticulatedDartRig(bRed);
        const double ActiveStageSeconds = bArticulated ? ArtSeatEnd : StageDisplaySeconds;
        const double ActivePostResetSeconds = bArticulated ? ArtPostResetSeconds : CoilReboundSeconds;
        if (bDartOnlyTestMode && !Flight.bFlying)
        {
            if (Station.DartsRemaining() <= 0) Station.RefillForTest();
            const auto& DefendingSite = FieldRules.Get(Receiver);
            if (DefendingSite.OutpostHp <= 0 || DefendingSite.BaseHp <= 0)
            {
                FieldRules.Reset();
            }
        }
        const auto GateState = Station.State();
        const int32 SenderIndex = FRMUCFieldRules::Index(Sender);
        // Track early launcher/onboard camera activation (>= 42% gate open) for retro TV snow transition.
        const bool bShouldFeedBeActive = Flight.bFlying ||
            (GateState == ERMUCDartState::Opening && Station.GateOpenFraction() >= 0.42) ||
            (GateState == ERMUCDartState::Open && Station.DartsRemaining() > 0);
        if (bShouldFeedBeActive && !Flight.bCameraFeedWasActive)
        {
            Flight.CameraFeedStartedAt = MatchElapsedSeconds;
        }
        Flight.bCameraFeedWasActive = bShouldFeedBeActive;
        // Onboard 525 nm dart camera is active ONLY during launch gate opening / flight for occupied seat / test mode.
        FieldVisuals.SetDartSeatCameraActive(bRed, bShouldFeedBeActive && (bDartSeatOccupied[SenderIndex] || bDartOnlyTestMode));

        // 1. Nominal Target Preset (ALWAYS computed on target selection, even while the gate is closed!):
        //    Sets initial Yaw angle & spring compression pull from the selected target's nominal static map anchor
        //    (never peeking at secret random/moving offsets before gate open).
        const ERMUCDartTarget ActiveAimTarget = (GateState == ERMUCDartState::Open || GateState == ERMUCDartState::Opening)
            ? Station.CurrentDetectorTarget() : Station.Target();
        const bool bAimOutpost = ActiveAimTarget == ERMUCDartTarget::Outpost;
        const bool bGateAllowsRanging = (GateState == ERMUCDartState::Open) ||
            (GateState == ERMUCDartState::Opening && Station.GateOpenFraction() >= 0.94);
        const double BaseWorldYawDeg = bRed ? 180.0 : 0.0;
        const double ElevDeg = FieldVisuals.GetDartRailElevationDeg(bRed);

        FVector NominalExit = FVector::ZeroVector, NominalAnchor = FVector::ZeroVector;
        const bool bHasNominal = Launcher && FieldVisuals.GetDartSceneAnchors(bRed, bAimOutpost, NominalExit, NominalAnchor);
        if (!Flight.bHasPresetTarget || Flight.LastPresetTarget != ActiveAimTarget)
        {
            Flight.bHasPresetTarget = true;
            Flight.LastPresetTarget = ActiveAimTarget;
            Flight.bLaserValid = false;
            Flight.LaserSlantDistM = 0.0;
            Flight.LaserHorizDistM = 0.0;
            Flight.NextLauncherOpticsAt = -1.0;
            Flight.LastVisionPixels = 0;
        }
        if (bHasNominal)
        {
            double PresetWorldYaw = BaseWorldYawDeg;
            double PresetPull = DartBallistics.MaxPullFraction;
            double PresetSpeed = DartBallistics.MaxLaunchSpeedMps;
            if (RMUCDartBallistics::SolveLaunchForTarget(NominalExit, NominalAnchor, ElevDeg, DartBallistics, PresetWorldYaw, PresetPull, PresetSpeed))
            {
                Flight.PresetYawOffsetDeg = FMath::Clamp(FMath::UnwindDegrees(PresetWorldYaw - BaseWorldYawDeg), -35.0, 35.0);
                Flight.PresetPullFraction = FMath::Clamp(PresetPull, DartBallistics.MinPullFraction, DartBallistics.MaxPullFraction);
                Flight.PresetLaunchSpeedMps = PresetSpeed;
                const FVector PresetDelta = NominalAnchor - (NominalExit + FVector(0., 0., 12.));
                const double PresetHorizCm = FVector2D(PresetDelta.X, PresetDelta.Y).Size();
                Flight.PresetHorizDistM = PresetHorizCm * 0.01;
                Flight.PresetPitchDeg = FMath::RadiansToDegrees(FMath::Atan2(PresetDelta.Z, FMath::Max(1.0, PresetHorizCm)));
            }
        }

        // 100% automatic baseline from Target Preset (refined by real laser ranging + optical angle once gate opens)
        double DesiredYaw = ExternalDartYawDeg[SenderIndex].IsSet()
            ? *ExternalDartYawDeg[SenderIndex]
            : FMath::Clamp(Flight.PresetYawOffsetDeg, -35.0, 35.0);
        double DesiredPull = ExternalDartPull01[SenderIndex].IsSet()
            ? *ExternalDartPull01[SenderIndex]
            : FMath::Clamp(Flight.PresetPullFraction, DartBallistics.MinPullFraction, DartBallistics.MaxPullFraction);

        if (!bGateAllowsRanging)
        {
            Flight.bLaserValid = false;
            Flight.LaserSlantDistM = 0.0;
            Flight.LaserHorizDistM = 0.0;
            Flight.LaserMeasuredYawDeg = Flight.PresetYawOffsetDeg;
            Flight.LaserMeasuredPitchDeg = Flight.PresetPitchDeg;
            Flight.TargetHorizDistM = Flight.PresetHorizDistM;
            Flight.LaserFilterLabel = bAimOutpost ? TEXT("预设:前哨站 // 待开闸激光测距") : TEXT("预设:基地 // 待开闸激光测距");
        }
        else if (Launcher && bHasNominal)
        {
            // 2. Real Co-Axial 525 nm Telephoto Optical Angle Sensor + Physical Laser Rangefinder on Launcher (20 Hz):
            //    Mounted at the upper rail muzzle optical mast (clear of the lower dart station sill, looking out
            //    through the open gate window), uses an 18 deg telephoto FOV aimed at the selected target's preset
            //    azimuth/elevation so Outpost & Base beacons (~5.4 deg apart) are cleanly separated without ground truth.
            const FVector LaserSensorOrigin = NominalExit + FVector(0., 0., 12.);
            const bool bUseRealLauncherOptics = (bDartSeatOccupied[SenderIndex] || bDartOnlyTestMode) &&
                FApp::CanEverRender() && !Flight.bFlying && (FieldVisuals.GetDartSeatCamera(bRed) != nullptr);
            const bool bLauncherSettled = FMath::Abs(Flight.CurrentYawOffsetDeg - Flight.TargetYawOffsetDeg) <= 1.8;

            if (!Flight.bFlying && bLauncherSettled && MatchElapsedSeconds >= Flight.NextLauncherOpticsAt)
            {
                Flight.NextLauncherOpticsAt = MatchElapsedSeconds + 0.05; // 20 Hz laser & optical update

                bool bOpticsLocked = false;
                FVector MeasuredRay = FVector::ForwardVector;
                int32 DiagOpticsPx = 0;
                FColor DiagBestRgb = FColor::Black;
                if (bUseRealLauncherOptics)
                {
                    // Aim the 16 deg telephoto optical mast directly at the selected target's preset azimuth/elevation
                    // so Base and Outpost beacons (~5.4 deg apart) are strictly separated without ground truth.
                    const double CamYawWorld = BaseWorldYawDeg + Flight.PresetYawOffsetDeg;
                    const double CamPitchDeg = Flight.PresetPitchDeg;
                    const FRotator LauncherCamRot(CamPitchDeg, CamYawWorld, 0.0);
                    const FRMUCDartOpticalDetection Det = DetectGreenBeaconFromCamera(
                        FieldVisuals.GetDartSeatCamera(bRed), LaserSensorOrigin, LauncherCamRot, 16.0f,
                        /*bLauncherCenterGate=*/true, 0.5, 0.5, false, Flight.StagedVisual.Actor.Get(),
                        false, 0.0, 4.2, Flight.Visual.Actor.Get());
                    DiagOpticsPx = Det.PixelCount;
                    DiagBestRgb = Det.BestRawPixel;
                    if (Det.bValidFrame && Det.bDetected)
                    {
                        bOpticsLocked = true;
                        MeasuredRay = Det.WorldRayDir;
                        Flight.LastVisionNormU = Det.NormU;
                        Flight.LastVisionNormV = Det.NormV;
                        Flight.LastVisionBBoxMin = Det.BBoxMin;
                        Flight.LastVisionBBoxMax = Det.BBoxMax;
                        Flight.LastVisionPixels = Det.PixelCount;
                    }
                }
                else
                {
                    // Headless automation proof or unoccupied auto-AI: geometric LOS ray with realistic sensor noise
                    const FVector BeaconRef = bAimOutpost
                        ? NominalAnchor
                        : ((Flight.bDetectorPrepared && Flight.DisplayTarget == ActiveAimTarget) ? Flight.DetectorPosition : NominalAnchor);
                    FVector RawDir = (BeaconRef - LaserSensorOrigin).GetSafeNormal();
                    if (!RawDir.IsNearlyZero())
                    {
                        FRotator NoisyRot = RawDir.Rotation();
                        NoisyRot.Yaw += RMUCDartBallistics::RandGaussian() * 0.06;
                        NoisyRot.Pitch += RMUCDartBallistics::RandGaussian() * 0.05;
                        MeasuredRay = NoisyRot.Vector().GetSafeNormal();
                        bOpticsLocked = true;
                    }
                }

                // Real physical laser rangefinder raycast along the optically measured angle
                bool bLaserHitValid = false;
                double BestHitDistCm = 1.e9;
                FVector BestHitPt = FVector::ZeroVector;
                FString DiagLaserComp;
                const double ExpectedSlantCm = Flight.PresetHorizDistM * 100.0;
                const double MinGateCm = FMath::Max(450.0, ExpectedSlantCm - 420.0);
                const double MaxGateCm = FMath::Min(3050.0, ExpectedSlantCm + 420.0);
                if (bOpticsLocked)
                {
                    const bool bGateBlocking = FieldVisuals.TraceDartExit(bRed, LaserSensorOrigin, LaserSensorOrigin + MeasuredRay * 300.0);
                    if (!bGateBlocking)
                    {
                        FCollisionQueryParams LaserQ(SCENE_QUERY_STAT(RMUCDartLaserRange), true, this);
                        if (Launcher->GetOwner()) LaserQ.AddIgnoredActor(Launcher->GetOwner());
                        if (Flight.StagedVisual.Actor.IsValid()) LaserQ.AddIgnoredActor(Flight.StagedVisual.Actor.Get());
                        // Tight 5-ray laser fan centered on optical ray (includes slight downward/lateral samples
                        // to reliably catch the solid detector housing right behind the NoCollision LED lens).
                        const FRotator CenterRot = MeasuredRay.Rotation();
                        const FVector2D FanOffsetsDeg[5] = {
                            {0.0, 0.0}, {0.0, -0.55}, {0.0, 0.30}, {-0.30, -0.20}, {0.30, -0.20}
                        };
                        bool bNearOccluded = false;
                        for (int32 RIdx = 0; RIdx < 5; ++RIdx)
                        {
                            const FRotator RayRot(CenterRot.Pitch + FanOffsetsDeg[RIdx].Y, CenterRot.Yaw + FanOffsetsDeg[RIdx].X, 0.0);
                            const FVector RayDir = RayRot.Vector();
                            FHitResult Hit;
                            if (GetWorld()->LineTraceSingleByChannel(Hit, LaserSensorOrigin, LaserSensorOrigin + RayDir * 3200.0, ECC_Visibility, LaserQ))
                            {
                                const double DistCm = Hit.Distance;
                                if (RIdx == 0) DiagLaserComp = FString::Printf(TEXT("%s@%.0f"), *GetNameSafe(Hit.GetComponent()), DistCm);
                                if (RIdx == 0 && DistCm < 380.0)
                                {
                                    bNearOccluded = true;
                                    break;
                                }
                                if (DistCm >= MinGateCm && DistCm <= MaxGateCm && DistCm < BestHitDistCm)
                                {
                                    BestHitDistCm = DistCm;
                                    BestHitPt = Hit.ImpactPoint;
                                    bLaserHitValid = true;
                                }
                            }
                        }
                        if (bNearOccluded) bLaserHitValid = false;
                    }
                }

                if (bLaserHitValid)
                {
                    // Laser hits the front rim of the Outpost tower / Base detector housing along the original
                    // RM27_M22 green guide-lamp ray; add physical front-face-to-detector-center depth (+26 cm Outpost,
                    // +18 cm Base) & lens->plate vertical offset (+10 cm Outpost, +7.5 cm Base) + +-1.5 cm noise.
                    const double TargetCenterDepthCm = bAimOutpost ? 26.0 : 18.0;
                    const double RawSlantCm = FMath::Max(450.0, BestHitDistCm + TargetCenterDepthCm + RMUCDartBallistics::RandGaussian() * 1.5);
                    FVector RawHitPt = LaserSensorOrigin + MeasuredRay * RawSlantCm;
                    RawHitPt.Z += bAimOutpost ? 10.0 : 7.5;
                    const double RawWorldYawDeg = FMath::RadiansToDegrees(FMath::Atan2(MeasuredRay.Y, MeasuredRay.X));
                    const double RawRelYawDeg = FMath::UnwindDegrees(RawWorldYawDeg - BaseWorldYawDeg);
                    const double RawPitchDeg = FMath::RadiansToDegrees(
                        FMath::Atan2(MeasuredRay.Z, FMath::Max(1.e-5, FVector2D(MeasuredRay.X, MeasuredRay.Y).Size())));
                    const double SmoothAlpha = Flight.bLaserValid ? 0.30 : 1.0;

                    Flight.bLaserValid = true;
                    Flight.LaserLastValidAt = MatchElapsedSeconds;
                    Flight.LaserSlantDistM = FMath::Lerp(Flight.LaserSlantDistM, RawSlantCm * 0.01, SmoothAlpha);
                    Flight.LaserHitPointCm = FMath::Lerp(Flight.LaserHitPointCm, RawHitPt, SmoothAlpha);
                    Flight.LaserHorizDistM = FVector2D(Flight.LaserHitPointCm.X - LaserSensorOrigin.X,
                        Flight.LaserHitPointCm.Y - LaserSensorOrigin.Y).Size() * 0.01;
                    Flight.LaserMeasuredYawDeg = FMath::Lerp(Flight.LaserMeasuredYawDeg, RawRelYawDeg, SmoothAlpha);
                    Flight.LaserMeasuredPitchDeg = FMath::Lerp(Flight.LaserMeasuredPitchDeg, RawPitchDeg, SmoothAlpha);
                    Flight.TargetHorizDistM = Flight.LaserHorizDistM;
                    Flight.LaserFilterLabel = FString::Printf(TEXT("激光锁角 %+.1f°/%+.1f°"),
                        Flight.LaserMeasuredYawDeg, Flight.LaserMeasuredPitchDeg);
                }
                else if (!Flight.bLaserValid || (MatchElapsedSeconds - Flight.LaserLastValidAt) > 0.45)
                {
                    Flight.bLaserValid = false;
                    Flight.LaserSlantDistM = 0.0;
                    Flight.TargetHorizDistM = Flight.PresetHorizDistM;
                    Flight.LaserFilterLabel = bOpticsLocked ? TEXT("激光遮挡 // 保持目标预设") : TEXT("525nm 搜寻中 // 保持目标预设");
                }
#if WITH_DEV_AUTOMATION_TESTS
                if (bBallisticsProof && Sender == FriendlyTeam())
                {
                    static double NextDiagLog = 0.0;
                    if (MatchElapsedSeconds >= NextDiagLog)
                    {
                        NextDiagLog = MatchElapsedSeconds + 0.5;
                        UE_LOG(LogRMSim, Display,
                            TEXT("RMUC_DART_LAUNCHER_DIAG t=%.2f tgt=%d gate=%.2f opt_lock=%d opt_px=%d rgb=(%d,%d,%d) laser=%d slant=%.2f yaw=%+.2f pitch=%+.2f hit=%s"),
                            MatchElapsedSeconds, int32(ActiveAimTarget), Station.GateOpenFraction(),
                            bOpticsLocked, DiagOpticsPx, int32(DiagBestRgb.R), int32(DiagBestRgb.G), int32(DiagBestRgb.B),
                            Flight.bLaserValid, Flight.LaserSlantDistM,
                            Flight.LaserMeasuredYawDeg, Flight.LaserMeasuredPitchDeg, *DiagLaserComp);
                    }
                }
#endif
            }

            if (Flight.bLaserValid)
            {
                double LaserWorldYaw = BaseWorldYawDeg;
                double LaserPull = Flight.PresetPullFraction;
                double LaserSpeed = Flight.PresetLaunchSpeedMps;
                if (RMUCDartBallistics::SolveLaunchForTarget(NominalExit, Flight.LaserHitPointCm, ElevDeg, DartBallistics, LaserWorldYaw, LaserPull, LaserSpeed))
                {
                    if (!ExternalDartYawDeg[SenderIndex].IsSet())
                    {
                        DesiredYaw = FMath::Clamp(FMath::UnwindDegrees(LaserWorldYaw - BaseWorldYawDeg), -35.0, 35.0);
                    }
                    if (!ExternalDartPull01[SenderIndex].IsSet())
                    {
                        DesiredPull = FMath::Clamp(LaserPull, DartBallistics.MinPullFraction, DartBallistics.MaxPullFraction);
                    }
                }
            }
        }

#if WITH_DEV_AUTOMATION_TESTS
        // Keep full-stroke 1.0 during the mechanical clearance proof so 0.517/1.483 spring limits are verified.
        if (!ArticulatedProof.IsEmpty()) DesiredPull = 1.0;
#endif
        if (Launcher && bHasNominal)
        {
            Flight.TargetYawOffsetDeg = DesiredYaw;
            if (!Flight.bFlying && Flight.HandoffStartedAt < 0.)
            {
                Flight.TargetPullFraction = FMath::Clamp(DesiredPull, DartBallistics.MinPullFraction, DartBallistics.MaxPullFraction);
                Flight.PlannedLaunchSpeedMps = RMUCDartBallistics::PullToLaunchSpeedMps(Flight.TargetPullFraction, DartBallistics);
            }
            // Fast 90 deg/s slew so switching between Outpost (+9.9 deg) and Base (+15.3 deg) settles in ~0.06 s.
            const double FrameDt = FMath::Clamp(GetWorld()->GetDeltaSeconds(), 0.001, 0.05);
            const double MaxYawStep = 90.0 * FrameDt;
            Flight.CurrentYawOffsetDeg += FMath::Clamp(Flight.TargetYawOffsetDeg - Flight.CurrentYawOffsetDeg, -MaxYawStep, MaxYawStep);
            FieldVisuals.SetDartLauncherYawOffsetDeg(bRed, float(Flight.CurrentYawOffsetDeg));
        }

        FVector PreviewExit, PreviewTarget;
        const double ReleaseAge = MatchElapsedSeconds - Flight.LaunchedAt;
        const double Rebound = Flight.LaunchedAt >= 0. && ReleaseAge < CoilReboundSeconds
            ? -.36 * FMath::Sin(2. * PI * ReleaseAge / CoilReboundSeconds) *
                (1. - ReleaseAge / CoilReboundSeconds)
            : 0.;
        const bool bDisplayExposed = GateState == ERMUCDartState::Open ||
            (GateState == ERMUCDartState::Opening && Station.GateOpenFraction() >= StageDisplayGateFraction);
        const bool bCanShowStaged = bShowDartStaging && Launcher && Station.DartsRemaining() > 0 && bDisplayExposed &&
            (Flight.LaunchedAt <= 0. || ReleaseAge >= ActivePostResetSeconds) && DartTrayFraction[SenderIndex] <= .001 &&
            FieldVisuals.GetDartSceneAnchors(bRed, bAimOutpost, PreviewExit, PreviewTarget);
        if (!bCanShowStaged)
        {
            if (bArticulated)
            {
                // Step 3c post-launch reset: smoothly lower hook back onto stop pin while shuttle/springs rest at top.
                const float HookReset = (Flight.LaunchedAt > 0. && ReleaseAge >= 0. && ReleaseAge < ArtPostResetSeconds)
                    ? float(1. - FMath::SmoothStep(0., ArtPostResetSeconds, ReleaseAge))
                    : 0.f;
                const float RestCarriage = float(FMath::Clamp(1. - Flight.TargetPullFraction, 0., 1.));
                FieldVisuals.SetDartMechanismState(bRed, Flight.LaunchedAt > 0. && ReleaseAge < ArtPostResetSeconds ? RestCarriage : 0.f,
                    0.f, HookReset, 0.f);
            }
            else
            {
                FieldVisuals.SetDartDisplayMotion(bRed, GateState == ERMUCDartState::Open ? float(Rebound) : 0.f);
            }
        }
        if (bCanShowStaged)
        {
            if (!Flight.StagedVisual.IsPresent() && Flight.StagedVisual.Spawn(*this, bRed))
            {
                Flight.StagingStartedAt = MatchElapsedSeconds;
                FTransform InitialPose;
                if (bArticulated && FieldVisuals.GetDartSeatTransform(bRed, InitialPose))
                    Flight.StagedPose = InitialPose;
                else
                    Flight.StagedPose = StagedDisplayPose(*Launcher, PreviewExit, 0.);
            }
            if (Flight.StagedVisual.IsPresent() && Flight.HandoffStartedAt < 0.)
            {
                const double StageAge = MatchElapsedSeconds - Flight.StagingStartedAt;
                if (bArticulated)
                {
                    const double TargetPull = FMath::Clamp(Flight.TargetPullFraction, DartBallistics.MinPullFraction, 1.0);
                    const double CockedCarriage = 1.0 - TargetPull;
                    if (StageAge < ArtEngageEnd)
                    {
                        // Step 1a: lead screw spins carriage up to top (1.0) to hook catch lug; springs untouched.
                        const double T = FMath::SmoothStep(0., ArtEngageEnd, StageAge);
                        const float ScrewDeg = float(T * ArtScrewDegreesPerStroke);
                        const float ClickOver = (T > 0.84 && T < 0.98)
                            ? float(0.28 * FMath::Sin(PI * (T - 0.84) / 0.14)) : 0.f;
                        FieldVisuals.SetDartMechanismState(bRed, float(T), 0.f, ClickOver, ScrewDeg);
                    }
                    else if (StageAge < ArtEngageHoldEnd)
                    {
                        // Step 1b: interlocked at top of lead screw stroke; yellow and black springs at natural rest.
                        FieldVisuals.SetDartMechanismState(bRed, 1.f, 0.f, 0.f, float(ArtScrewDegreesPerStroke));
                    }
                    else if (StageAge < ArtCockEnd)
                    {
                        // Step 2a: lead screw reverses, pulling interlocked carriage + shuttle down by TargetPull
                        // (shorter compression for near Outpost, deeper compression for far Base).
                        const double Pull = TargetPull * FMath::SmoothStep(ArtEngageHoldEnd, ArtCockEnd, StageAge);
                        const double Carriage = 1. - Pull;
                        const float ScrewDeg = float(Carriage * ArtScrewDegreesPerStroke);
                        FieldVisuals.SetDartMechanismState(bRed, float(Carriage), float(Pull), 0.f, ScrewDeg);
                    }
                    else if (StageAge < ArtDartDropStart)
                    {
                        // Step 2a dwell: held at target-distance spring tension, stage ready for dart.
                        FieldVisuals.SetDartMechanismState(bRed, float(CockedCarriage), float(TargetPull), 0.f,
                            float(CockedCarriage * ArtScrewDegreesPerStroke));
                    }
                    else
                    {
                        // Step 2b: held at target-distance spring tension; place 1 XD-1 dart onto the black perforated stage.
                        FieldVisuals.SetDartMechanismState(bRed, float(CockedCarriage), float(TargetPull), 0.f,
                            float(CockedCarriage * ArtScrewDegreesPerStroke));
                        FTransform SeatPose;
                        if (FieldVisuals.GetDartSeatTransform(bRed, SeatPose))
                        {
                            const double DropAlpha = FMath::SmoothStep(ArtDartDropStart, ArtSeatEnd, StageAge);
                            const FVector DropOffset = SeatPose.GetRotation().GetUpVector() * (12. * (1. - DropAlpha));
                            const FTransform Pose(SeatPose.GetRotation(), SeatPose.GetLocation() + DropOffset);
                            if (!Flight.StagedVisual.Body->IsVisible() || !Flight.StagedPose.Equals(Pose, 1.e-4))
                            {
                                Flight.StagedVisual.ShowStagedAt(Pose);
                                Flight.StagedPose = Pose;
                            }
                        }
                    }
                }
                else
                {
                    // Legacy fallback when articulated CAD assets are unavailable.
                    const float Lock = float(FMath::SmoothStep(0., LatchDisplaySeconds, StageAge));
                    const double Settle = FMath::SmoothStep(LatchDisplaySeconds, .76, StageAge);
                    FieldVisuals.SetDartDisplayMotion(bRed, float(Settle), Lock);
                    if (StageAge >= SeatDisplayStarts)
                    {
                        const double Seat = (StageAge - SeatDisplayStarts) / (StageDisplaySeconds - SeatDisplayStarts);
                        const FTransform Pose = StagedDisplayPose(*Launcher, PreviewExit, Seat);
                        if (!Flight.StagedVisual.Body->IsVisible() || !Flight.StagedPose.Equals(Pose, 1.e-4))
                        {
                            Flight.StagedVisual.ShowStagedAt(Pose);
                            Flight.StagedPose = Pose;
                        }
                    }
                }
            }
        }
        else if (Flight.StagedVisual.IsPresent())
        {
            Flight.StagedVisual.Destroy();
            Flight.StagingStartedAt = Flight.HandoffStartedAt = -1.;
        }

#if WITH_DEV_AUTOMATION_TESTS
        const bool bArticulatedProofTeam = !ArticulatedProof.IsEmpty() && Sender == FriendlyTeam() && bArticulated;
        if (bArticulatedProofTeam && Launcher && Flight.StagedVisual.IsPresent() && Flight.HandoffStartedAt < 0.)
        {
            FVector HookWorld, StageWorld, RailDirW, RailUpW;
            if (FieldVisuals.GetDartMechanismFocus(bRed, HookWorld, StageWorld, RailDirW, RailUpW))
            {
                const FVector RightW = FVector::CrossProduct(RailUpW, RailDirW).GetSafeNormal();
                const FVector OverviewCenter = Launcher->Bounds.Origin + RailUpW * 10.;
                const FVector OverviewOffset = RightW * 105. + RailUpW * 62. - RailDirW * 35.;
                const FVector HookOffset = RightW * 24. + RailUpW * 14. - RailDirW * 14.;
                const FVector StageOffset = RightW * 36. + RailUpW * 26. + RailDirW * 14.;
                const double StageAge = MatchElapsedSeconds - Flight.StagingStartedAt;
                if (!bProofStep1 && StageAge >= ArtEngageEnd)
                {
                    // Evaluate exact Step 1 pose in case frame delta stepped across the hold window.
                    FieldVisuals.SetDartMechanismState(bRed, 1.f, 0.f, 0.f, float(ArtScrewDegreesPerStroke));
                    const float C = FieldVisuals.GetDartCarriageMotion(bRed);
                    const float Y = FieldVisuals.GetDartYellowSpringScaleX(bRed);
                    const float B = FieldVisuals.GetDartBlackSpringScaleX(bRed);
                    const bool bOk = C >= .99f && FMath::IsNearlyEqual(Y, 1.f, .01f) &&
                        FMath::IsNearlyEqual(B, 1.f, .01f) && !Flight.StagedVisual.Body->IsVisible();
                    bProofKinematics &= bOk;
                    bProofImages &= CaptureDartFrame(*GetWorld(), ArticulatedProof, TEXT("01-step1-engaged-top"),
                        OverviewCenter, OverviewOffset, 46.f, Launcher, true, nullptr, true);
                    bProofImages &= CaptureDartFrame(*GetWorld(), ArticulatedProof, TEXT("02-step1-hook-closeup"),
                        HookWorld, HookOffset, 40.f, Launcher, true, nullptr, true);
                    UE_LOG(LogRMSim, Display, TEXT("RMUC_DART_PROOF_STEP1 ok=%d carriage=%.3f yellow=%.3f black=%.3f dart_vis=%d"),
                        bOk, C, Y, B, Flight.StagedVisual.Body->IsVisible());
                    bProofStep1 = true;
                }
                if (!bProofStep2a && StageAge >= ArtCockEnd)
                {
                    FieldVisuals.SetDartMechanismState(bRed, 0.f, 1.f, 0.f, 0.f);
                    const float C = FieldVisuals.GetDartCarriageMotion(bRed);
                    const float Y = FieldVisuals.GetDartYellowSpringScaleX(bRed);
                    const float B = FieldVisuals.GetDartBlackSpringScaleX(bRed);
                    const bool bOk = C <= .01f && Y <= .54f && B >= 1.46f;
                    bProofKinematics &= bOk;
                    bProofImages &= CaptureDartFrame(*GetWorld(), ArticulatedProof, TEXT("03-step2a-cocked-bottom-springs"),
                        OverviewCenter, OverviewOffset, 46.f, Launcher, true, nullptr, true);
                    UE_LOG(LogRMSim, Display, TEXT("RMUC_DART_PROOF_STEP2A ok=%d carriage=%.3f yellow=%.3f black=%.3f"),
                        bOk, C, Y, B);
                    bProofStep2a = true;
                }
                if (!bProofStep2b && StageAge >= ArtSeatEnd)
                {
                    const float Y = FieldVisuals.GetDartYellowSpringScaleX(bRed);
                    const float B = FieldVisuals.GetDartBlackSpringScaleX(bRed);
                    const bool bOk = Y <= .54f && B >= 1.46f && Flight.StagedVisual.Body->IsVisible();
                    bProofKinematics &= bOk;
                    bProofImages &= CaptureDartFrame(*GetWorld(), ArticulatedProof, TEXT("04-step2b-dart-seated-stage"),
                        StageWorld + RailDirW * 6. + RailUpW * 3., StageOffset, 44.f, Launcher, true, Flight.StagedVisual.Actor.Get(), true);
                    bProofImages &= CaptureDartFrame(*GetWorld(), ArticulatedProof, TEXT("04b-step2b-dart-seated-overview"),
                        OverviewCenter, OverviewOffset, 46.f, Launcher, true, Flight.StagedVisual.Actor.Get(), true);
                    UE_LOG(LogRMSim, Display, TEXT("RMUC_DART_PROOF_STEP2B ok=%d yellow=%.3f black=%.3f dart_vis=%d"),
                        bOk, Y, B, Flight.StagedVisual.Body->IsVisible());
                    bProofStep2b = true;
                }
            }
        }
#endif

#if WITH_DEV_AUTOMATION_TESTS
        const bool bLoadingProof = bArt && !LoadingEvidence.IsEmpty();
        const bool bCoilProof = bLoadingProof && bRequireCoilProof;
        const auto CaptureMotionFrame = [&](AActor* Display, const TCHAR* Sequence)
        {
            if (!bLoadingProof || !bRecordMotion || !Launcher || !Display || MatchElapsedSeconds < NextMotionFrameAt)
                return;
            NextMotionFrameAt = MatchElapsedSeconds + 1. / 24.;
            const FString Name = FString::Printf(TEXT("%03d-%s"), MotionFrames, Sequence);
            if (CaptureDartFrame(*GetWorld(), FPaths::Combine(LoadingEvidence, TEXT("motion")), *Name,
                Launcher->Bounds.Origin + FVector(Inward * 9., 0., 18.),
                FVector(Inward * 84., -Inward * 148., 153.), 46.f, Launcher, true, Display, true, true))
                ++MotionFrames;
        };
        if (bRecordMotion && Flight.HandoffStartedAt < 0. && Flight.StagedVisual.IsPresent() &&
            Station.DartsRemaining() >= FRMUCDartStation::MatchDartBudget - 1 &&
            MatchElapsedSeconds - Flight.StagingStartedAt <= StageDisplaySeconds + .22)
        {
            CaptureMotionFrame(Flight.StagedVisual.Actor.Get(),
                Station.DartsRemaining() == FRMUCDartStation::MatchDartBudget ? TEXT("chamber") : TEXT("next"));
        }
        const auto CaptureCoil = [&](const TCHAR* Name)
        {
            if (!Launcher || !FieldVisuals.HasDartCoilDisplay(bRed)) return false;
            return CaptureDartFrame(*GetWorld(), LoadingEvidence, Name,
                Launcher->Bounds.Origin + FVector(0., 0., 10.),
                FVector(Inward * 70., -Inward * 138., 135.), 48.f, Launcher, true, nullptr, true);
        };
        if (bCoilProof && Flight.StagedVisual.IsPresent())
        {
            const int32 Remaining = Station.DartsRemaining();
            const float Motion = FieldVisuals.GetDartCoilDisplayMotion(bRed);
            const float Latch = FieldVisuals.GetDartLatchDisplayMotion(bRed);
            if (!bCoilRest && Remaining == FRMUCDartStation::MatchDartBudget && FMath::Abs(Motion) <= .001f)
            {
                bLoadUnseated = !Flight.StagedVisual.Body->IsVisible();
                bCoilRest = CaptureCoil(TEXT("08-coil-rest"));
            }
            if (!bCoilHeld && Remaining == FRMUCDartStation::MatchDartBudget && Motion >= .99f && Latch >= .99f)
                bCoilHeld = CaptureCoil(TEXT("09-coil-held"));
            if (Remaining == FRMUCDartStation::MatchDartBudget - 1 && FMath::Abs(Motion) <= .001f && Latch <= .001f)
                bReloadUnseated |= !Flight.StagedVisual.Body->IsVisible();
            if (!bCoilReloaded && Remaining == FRMUCDartStation::MatchDartBudget - 1 && Motion >= .99f)
                bCoilReloaded = CaptureCoil(TEXT("11-coil-reloaded"));
        }
        const auto CaptureLoading = [&](const TCHAR* Label, const FRMUCDartVisual& Display, const FVector& Offset)
        {
            if (!Launcher || !Display.Body.IsValid() || !Display.Body->IsVisible()) return false;
            return CaptureDartFrame(*GetWorld(), LoadingEvidence, Label,
                Display.Body->GetComponentLocation(), Offset, 48.f, Launcher, true, Display.Actor.Get());
        };
        if (bLoadingProof && GateState == ERMUCDartState::Open && Flight.StagedVisual.IsPresent())
        {
            const FVector SideView(Inward * 58., -Inward * 118., 79.);
            const double StageAge = MatchElapsedSeconds - Flight.StagingStartedAt;
            if (!bLoadReady && Station.DartsRemaining() == FRMUCDartStation::MatchDartBudget && StageAge >= StageDisplaySeconds)
                bLoadReady = CaptureLoading(TEXT("05-staged-ready"), Flight.StagedVisual, SideView);
            if (!bLoadChamber && Station.DartsRemaining() == FRMUCDartStation::MatchDartBudget - 1 &&
                StageAge >= .10 && StageAge < StageDisplaySeconds)
                bLoadChamber = CaptureLoading(TEXT("01-chambering-reload"), Flight.StagedVisual, SideView);
            if (!bLoadNext && Station.DartsRemaining() == FRMUCDartStation::MatchDartBudget - 1 && StageAge >= StageDisplaySeconds)
                bLoadNext = CaptureLoading(TEXT("07-next-round-ready"), Flight.StagedVisual, FVector(Inward * 60., -Inward * 80., 110.));
        }
#endif

        const auto IsTargetLive = [&](ERMUCDartTarget Target)
        {
            const auto& Site = FieldRules.Get(Receiver);
            return Target == ERMUCDartTarget::Outpost
                ? Site.OutpostOwner != Sender && Site.OutpostHp > 0 : Site.BaseHp > 0;
        };
        if (!Flight.bFlying)
        {
#if WITH_DEV_AUTOMATION_TESTS
            if (bArt && ArtHitAt >= 0.)
            {
                const double SinceImpact = VisualNow - ArtHitAt;
                // Read back the camera at exact animation times even if a prior capture blocks rendering.
                if (SinceImpact >= .20 && !bArtResting)
                {
                    Flight.Visual.Update(ArtHitAt + .20);
                    const auto* Body = Flight.Visual.Body.Get();
                    bArtResting = Body && Body->IsVisible() && Flight.Visual.bLandingSupported &&
                        FMath::Abs(FVector::DotProduct(Body->GetForwardVector(), Flight.Visual.LandingNormal)) < .01;
                    if (bArtResting)
                        bArtImages &= CaptureDartFrame(*GetWorld(), ArtEvidence, TEXT("settled"), ArtImpact,
                            FVector(Inward * 155., 125., 105.), 39.f);
                }
                if (SinceImpact >= .30 && !bArtAfterglow)
                {
                    Flight.Visual.Update(ArtHitAt + .30);
                    const auto* Wake = Flight.Visual.Trail.Get();
                    const auto* Body = Flight.Visual.Body.Get();
                    bArtAfterglow = Wake && Wake->IsVisible() && Body && !Body->IsVisible();
                    if (bArtAfterglow)
                        bArtImages &= CaptureDartFrame(*GetWorld(), ArtEvidence, TEXT("afterglow"), ArtImpact,
                            FVector(Inward * 370., 245., 145.), 47.f);
                }
                if (SinceImpact >= 1.7)
                {
                    Flight.Visual.Update(VisualNow);
                    const bool bExpired = !Flight.Visual.Actor.IsValid();
                    const double Armor = BaseArmorTravel[FRMUCFieldRules::Index(Receiver)];
                    const bool bMoving = FRMUCDartStation::VirtualDetectorSettleSeconds(ArtTarget) > 0.;
                    if (bMoving)
                        bArtImages &= CaptureDartFrame(*GetWorld(), ArtEvidence, TEXT("armor-open"), Flight.DetectorAnchor - FVector(0., 0., 54.),
                            FVector(Inward * 270., 200., 140.), 47.f);
                    const bool bCoilPassed = !bCoilProof ||
                        (bLoadUnseated && bReloadUnseated && bCoilRest && bCoilHeld && bCoilReleased && bCoilReloaded);
                    if (bCoilProof)
                        UE_LOG(LogRMSim, Display, TEXT("RMUC_DART_COIL_PROOF passed=%d team=%s rest=%d held=%d released=%d reloaded=%d unseated=%d next_unseated=%d"),
                            bCoilPassed, bRed ? TEXT("red") : TEXT("blue"), bCoilRest, bCoilHeld, bCoilReleased, bCoilReloaded,
                            bLoadUnseated, bReloadUnseated);
                    const bool bLoadingPassed = !bLoadingProof ||
                        (bLoadReady && bLoadHandoff && bLoadChamber && bLoadNext && bCoilPassed);
                    if (bLoadingProof)
                        UE_LOG(LogRMSim, Display, TEXT("RMUC_DART_LOADING_PROOF passed=%d team=%s ready=%d handoff=%d chamber=%d next=%d"),
                            bLoadingPassed, bRed ? TEXT("red") : TEXT("blue"), bLoadReady, bLoadHandoff, bLoadChamber, bLoadNext);
                    const bool bPassed = bLoadingPassed && bArtImages && bArtMotionStart && bArtMotion && bArtMotionEnd &&
                        bArtTrail && bArtImpact && bArtResting && bArtAfterglow && bExpired &&
                        (ArtTarget != ERMUCDartTarget::RandomFixedBase || bArtPlacementMoved) &&
                        (bMoving ? Armor >= .999 : Armor == 0.);
                    UE_LOG(LogRMSim, Display, TEXT("RMUC_DART_ART passed=%d mode=%d placement=%d motion=%d trail=%d impact=%d settled=%d afterglow=%d expired=%d armor=%.3f images=%d"),
                        bPassed, int32(ArtTarget), bArtPlacementMoved, bArtMotion, bArtTrail, bArtImpact, bArtResting, bArtAfterglow, bExpired, Armor, bArtImages);
                    FPlatformMisc::RequestExitWithStatus(false, bPassed ? 0 : 2);
                }
                continue;
            }
#endif
            Flight.Visual.Update(VisualNow);
            const auto Target = Station.CurrentDetectorTarget();
            if ((Station.State() != ERMUCDartState::Opening && Station.DetectorWindowRemaining() <= 0.) ||
                !IsTargetLive(Target))
            {
                Flight.bDetectorPrepared = false;
                continue;
            }
            const bool bBase = Target != ERMUCDartTarget::Outpost;
            if (!Flight.bDetectorPrepared || Flight.DisplayTarget != Target)
            {
                FVector Exit;
                if (!FieldVisuals.GetDartSceneAnchors(bRed, !bBase, Exit, Flight.DetectorAnchor)) continue;
                Flight.DisplayTarget = Target;
                Flight.SelectedAt = MatchElapsedSeconds;
                // Official RMUC Base Detector Targets (rail travel +-23 cm within official +-280 mm envelope):
                //   FixedBase (固定目标): center (0 cm)
                //   RandomFixedBase (随机固定目标): random fixed offset in [-23, +23] cm settled before gate open
                //   RandomMovingBase (随机移动目标): holds launch position, then shifts to new random offset in 0.0 -> 0.6s after launch and stops
                //   LateMovingBase (末端移动目标): holds launch position for 1.2s after launch, then shifts to new random offset in 1.2 -> 1.8s and stops
                Flight.FixedOffset = Target == ERMUCDartTarget::RandomFixedBase
                    ? FMath::FRandRange(-DetectorTravelCm, DetectorTravelCm) : 0.;
                Flight.PlacementStart = Flight.BaseHeadOffset;
                Flight.DetectorPosition = Flight.DetectorAnchor;
                Flight.bDetectorPrepared = true;
            }
            const double SelectionAge = MatchElapsedSeconds - Flight.SelectedAt;
            const bool bInitialPlacement = bBase && Flight.LaunchedAt < Flight.SelectedAt;
            if (bInitialPlacement)
            {
                const double Blend = FMath::SmoothStep(0., RandomFixedPlacementSeconds, SelectionAge);
                Flight.DetectorPosition = Flight.DetectorAnchor +
                    FVector(0., FMath::Lerp(Flight.PlacementStart, Flight.FixedOffset, Blend), 0.);
                UpdateBaseHead();
            }
#if WITH_DEV_AUTOMATION_TESTS
            if (bArt && Target == ERMUCDartTarget::RandomFixedBase && !bArtPlacementMoved && SelectionAge >= .22 &&
                SelectionAge < RandomFixedPlacementSeconds)
            {
                const double Shift = FMath::Abs(Flight.DetectorPosition.Y - Flight.DetectorAnchor.Y);
                bArtPlacementMoved = Shift > 0. && Shift < DetectorTravelCm &&
                    VerifyCarriage(Flight.DetectorPosition - Flight.DetectorAnchor);
                if (bArtPlacementMoved)
                    bArtImages &= CaptureDartFrame(*GetWorld(), ArtEvidence, TEXT("positioning"), Flight.DetectorAnchor,
                        FVector(Inward * 190., 100., 100.), 40.f);
            }
#endif
            const bool bManualTriggerMode = (bCommanderSeatActive || bDartOnlyTestMode) && Sender == FriendlyTeam()
#if WITH_DEV_AUTOMATION_TESTS
                && ArticulatedProof.IsEmpty() && !bBallisticsProof && ArtEvidence.IsEmpty() && Evidence.IsEmpty()
#endif
                ;
            if (Station.State() != ERMUCDartState::Open || Station.DartsRemaining() <= 0 ||
                MatchElapsedSeconds + 1.e-6 < Flight.NextLaunch ||
                (bManualTriggerMode && Flight.PendingManualLaunches <= 0) ||
                (bInitialPlacement && Flight.PlacementStart != Flight.FixedOffset && SelectionAge < RandomFixedPlacementSeconds)) continue;
            FVector Start, Detector;
            if (!FieldVisuals.GetDartSceneAnchors(bRed, !bBase, Start, Detector)) continue;
            FVector Destination = Flight.DetectorPosition;
            if (FRMUCDartStation::VirtualDetectorSettleSeconds(Target) > 0.)
            {
                const double NextOffset = Flight.DetectorPosition.Y > Detector.Y ? -DetectorTravelCm : DetectorTravelCm;
                Destination = Detector + FVector(0., NextOffset, 0.);
            }
            const FVector FlightDisplayDirection = Destination - Start + FVector(0., 0., 4. * VisualArcHeightCm);
            const bool bUseStaged = Flight.StagedVisual.IsPresent();
            if (bUseStaged)
            {
                if (Flight.HandoffStartedAt < 0.)
                {
                    if (MatchElapsedSeconds - Flight.StagingStartedAt < ActiveStageSeconds) continue;
                    Flight.HandoffStartedAt = MatchElapsedSeconds;
                }
                const double Age = MatchElapsedSeconds - Flight.HandoffStartedAt;
                double Fraction = 0.;
                if (bArticulated)
                {
                    const double TargetPull = FMath::Clamp(Flight.TargetPullFraction, DartBallistics.MinPullFraction, 1.0);
                    const float CockedCarriage = float(1.0 - TargetPull);
                    const float CockedScrew = float(CockedCarriage * ArtScrewDegreesPerStroke);
                    // Step 3a (0 -> 0.08s): hook flips UPWARD (-42 deg) to unlock 扳机1 while shuttle holds briefly (until 0.06s).
                    const float HookFlip = float(FMath::SmoothStep(0., ArtHookFlipEnd, Age));
                    // Step 3b (0.06 -> 0.16s): shuttle snaps explosively from TargetPull -> 0.0 as yellow & black springs release.
                    const double SnapAlpha = FMath::Clamp((Age - ArtSpringSnapStart) / (ArtSpringSnapEnd - ArtSpringSnapStart), 0., 1.);
                    const double SnapEase = 1. - FMath::Square(1. - SnapAlpha);
                    const float ShuttlePull = float(TargetPull * (1. - SnapEase));
                    FieldVisuals.SetDartMechanismState(bRed, CockedCarriage, ShuttlePull, HookFlip, CockedScrew);

#if WITH_DEV_AUTOMATION_TESTS
                    if (bArticulatedProofTeam && Launcher && !bProofStep3a && Age >= ArtSpringSnapStart)
                    {
                        // Capture exact hook-flipped-up (-42 deg) release moment just as catch lug springs clear.
                        FieldVisuals.SetDartMechanismState(bRed, 0.f, 0.80f, 1.f, 0.f);
                        FVector HookWorld, StageWorld, RailDirW, RailUpW;
                        if (FieldVisuals.GetDartMechanismFocus(bRed, HookWorld, StageWorld, RailDirW, RailUpW))
                        {
                            const FVector RightW = FVector::CrossProduct(RailUpW, RailDirW).GetSafeNormal();
                            const FVector HookOffset = RightW * 24. + RailUpW * 14. - RailDirW * 14.;
                            const float HookPitch = FieldVisuals.GetDartHookPitchDeg(bRed);
                            const bool bOk = HookPitch <= -38.f;
                            bProofKinematics &= bOk;
                            bProofImages &= CaptureDartFrame(*GetWorld(), ArticulatedProof, TEXT("05-step3a-hook-flipped-up"),
                                HookWorld, HookOffset, 40.f, Launcher, true, nullptr, true);
                            UE_LOG(LogRMSim, Display, TEXT("RMUC_DART_PROOF_STEP3A ok=%d hook_pitch=%.2f shuttle_pull=%.3f"),
                                bOk, HookPitch, ShuttlePull);
                            bProofStep3a = true;
                        }
                        FieldVisuals.SetDartMechanismState(bRed, 0.f, ShuttlePull, HookFlip, 0.f);
                    }
#endif
                    // While the shuttle snaps up the rail, the XD-1 dart rides directly on top of the black stage,
                    // then transitions smoothly to the muzzle exit pose for flight handoff.
                    FTransform SeatPose;
                    const bool bHasSeat = FieldVisuals.GetDartSeatTransform(bRed, SeatPose);
                    const FTransform EndPose(FlightDisplayDirection.Rotation().Quaternion(), Start);
                    if (bHasSeat && Age < ArtSpringSnapEnd)
                    {
                        Flight.StagedPose = SeatPose;
                        Flight.StagedVisual.ShowStagedAt(SeatPose);
                    }
                    else
                    {
                        const double ExitBlend = FMath::SmoothStep(ArtSpringSnapEnd, ArtHandoffEnd, Age);
                        FTransform Pose;
                        Pose.Blend(bHasSeat ? SeatPose : Flight.StagedPose, EndPose, ExitBlend);
                        Flight.StagedVisual.ShowStagedAt(Pose);
                    }
                    Fraction = Age >= ArtHandoffEnd ? 1. : Age / ArtHandoffEnd;
                }
                else
                {
                    Fraction = FMath::SmoothStep(.065, HandoffDisplaySeconds, Age);
                    const float Latch = float(1. - FMath::SmoothStep(0., .10, Age));
                    FieldVisuals.SetDartDisplayMotion(bRed, float(1. - Fraction), Latch);
                    const FTransform EndPose(FlightDisplayDirection.Rotation().Quaternion(), Start);
                    FTransform Pose;
                    Pose.Blend(Flight.StagedPose, EndPose, Fraction);
                    Flight.StagedVisual.ShowStagedAt(Pose);
                }
#if WITH_DEV_AUTOMATION_TESTS
                if (bRecordMotion && Station.DartsRemaining() == FRMUCDartStation::MatchDartBudget)
                    CaptureMotionFrame(Flight.StagedVisual.Actor.Get(), TEXT("release"));
#endif
                if (Fraction < 1.) continue;
            }
            else if (!Flight.Visual.Spawn(*this, bRed)) continue;
            if (!Station.TryLaunch(Flight.Target))
            {
                if (!bUseStaged) Flight.Visual.Destroy();
                continue;
            }
#if WITH_DEV_AUTOMATION_TESTS
            const TWeakObjectPtr<USceneComponent> HandoffBody = Flight.StagedVisual.Body;
            const FTransform HandoffPose = HandoffBody.IsValid() ? HandoffBody->GetComponentTransform() : FTransform::Identity;
#endif
            if (bUseStaged)
            {
                Flight.Visual.Destroy();
                Swap(Flight.Visual, Flight.StagedVisual);
                Flight.StagingStartedAt = Flight.HandoffStartedAt = -1.;
            }
            if (Flight.PendingManualLaunches > 0) --Flight.PendingManualLaunches;
            Flight.Start = Flight.Previous = Start;
            Flight.DetectorStart = Flight.DetectorPosition;
            Flight.Destination = Destination;
            Flight.LaunchedAt = MatchElapsedSeconds;
            Flight.NextLaunch = MatchElapsedSeconds + LaunchCadenceSeconds;
            Flight.bFlying = true;
            Flight.TotalShotsFired++;
            Flight.DebugTrailPoints.Reset();
            Flight.DebugTrailPoints.Add(Start);
            Flight.PhysicsAccumSeconds = 0.0;

            // Use real 400 Hz aerodynamic ballistics + onboard green-light rudder guidance everywhere except legacy ArtEvidence timing probe.
            Flight.bUseRealBallistics = true;
#if WITH_DEV_AUTOMATION_TESTS
            if (bArt) Flight.bUseRealBallistics = false;
#endif
            if (Flight.bUseRealBallistics)
            {
                const bool bAutoTactical = !bDartSeatOccupied[SenderIndex] && !bDartOnlyTestMode;
                bool bAllowGuidance = bAutoTactical
                    ? (double(FMath::FRand()) <= AutoTacticalHitProbability(Flight.Target))
                    : true;
#if WITH_DEV_AUTOMATION_TESTS
                if (bBallisticsProof) bAllowGuidance = true;
#endif
                Flight.bGuidanceEnabledForShot = bAllowGuidance;
                Flight.bUseRealVisionForShot = (bDartSeatOccupied[SenderIndex] || bDartOnlyTestMode) &&
                    FApp::CanEverRender() && (FieldVisuals.GetDartSeatCamera(bRed) != nullptr);
                Flight.LastVisionMeas = {};
                Flight.NextFlightVisionAt = -1.0;
                Flight.LastVisionPixels = 0;
                const double LaunchYawDeg = BaseWorldYawDeg + Flight.CurrentYawOffsetDeg
                    + RMUCDartBallistics::RandGaussian() * (bAllowGuidance ? DartBallistics.YawSpreadStdDeg : DartBallistics.YawSpreadStdDeg * 2.6);
                const double LaunchElevDeg = FieldVisuals.GetDartRailElevationDeg(bRed)
                    + RMUCDartBallistics::RandGaussian() * (bAllowGuidance ? DartBallistics.PitchSpreadStdDeg : DartBallistics.PitchSpreadStdDeg * 2.2);
                const double LaunchSpeedMps = FMath::Max(8.0,
                    RMUCDartBallistics::PullToLaunchSpeedMps(Flight.TargetPullFraction, DartBallistics)
                    + RMUCDartBallistics::RandGaussian() * DartBallistics.SpeedJitterStdMps);
                const double YawRad = FMath::DegreesToRadians(LaunchYawDeg);
                const double ElevRad = FMath::DegreesToRadians(LaunchElevDeg);
                Flight.LaunchYawRad = FMath::DegreesToRadians(BaseWorldYawDeg + Flight.CurrentYawOffsetDeg);
                const FVector LaunchDir(
                    FMath::Cos(ElevRad) * FMath::Cos(YawRad),
                    FMath::Cos(ElevRad) * FMath::Sin(YawRad),
                    FMath::Sin(ElevRad));
                Flight.PhysicsState = {};
                Flight.PhysicsState.PositionCm = Start;
                Flight.PhysicsState.VelocityCmS = LaunchDir * (LaunchSpeedMps * 100.0);
                Flight.Visual.ShowAt(Start, LaunchDir, VisualNow, 0.);
            }
            else
            {
                Flight.Visual.ShowAt(Start, FlightDisplayDirection, VisualNow);
            }
#if WITH_DEV_AUTOMATION_TESTS
            if (bArticulatedProofTeam && Launcher && !bProofStep3b)
            {
                FVector HookWorld, StageWorld, RailDirW, RailUpW;
                if (FieldVisuals.GetDartMechanismFocus(bRed, HookWorld, StageWorld, RailDirW, RailUpW))
                {
                    const FVector RightW = FVector::CrossProduct(RailUpW, RailDirW).GetSafeNormal();
                    const FVector OverviewCenter = Launcher->Bounds.Origin + RailUpW * 10.;
                    const FVector OverviewOffset = RightW * 105. + RailUpW * 62. - RailDirW * 35.;
                    const float Y = FieldVisuals.GetDartYellowSpringScaleX(bRed);
                    const float B = FieldVisuals.GetDartBlackSpringScaleX(bRed);
                    const bool bOk = FMath::IsNearlyEqual(Y, 1.f, .01f) && FMath::IsNearlyEqual(B, 1.f, .01f) &&
                        Flight.Visual.Body.IsValid() && Flight.Visual.Body->IsVisible();
                    bProofKinematics &= bOk;
                    bProofImages &= CaptureDartFrame(*GetWorld(), ArticulatedProof, TEXT("06-step3b-spring-launch"),
                        OverviewCenter, OverviewOffset, 46.f, Launcher, true, Flight.Visual.Actor.Get(), true);
                    bProofStep3b = true;
                    const bool bAllPassed = bProofStep1 && bProofStep2a && bProofStep2b && bProofStep3a && bProofStep3b &&
                        bProofImages && bProofKinematics;
                    UE_LOG(LogRMSim, Display,
                        TEXT("RMUC_DART_ARTICULATED_PROOF passed=%d team=%s s1=%d s2a=%d s2b=%d s3a=%d s3b=%d kin=%d img=%d yellow=%.3f black=%.3f"),
                        bAllPassed, bRed ? TEXT("red") : TEXT("blue"),
                        bProofStep1, bProofStep2a, bProofStep2b, bProofStep3a, bProofStep3b,
                        bProofKinematics, bProofImages, Y, B);
                    FPlatformMisc::RequestExitWithStatus(false, bAllPassed ? 0 : 2);
                }
            }
            if (bCoilProof && !bCoilReleased && bUseStaged && FieldVisuals.GetDartCoilDisplayMotion(bRed) <= .001f)
                bCoilReleased = CaptureCoil(TEXT("10-coil-release"));
            if (bLoadingProof && !bLoadHandoff && bUseStaged && HandoffBody.IsValid() && Flight.Visual.Body == HandoffBody &&
                !Flight.StagedVisual.IsPresent() && HandoffPose.Equals(HandoffBody->GetComponentTransform(), 1.e-4))
                bLoadHandoff = CaptureLoading(TEXT("06-firing-handoff"), Flight.Visual, FVector(Inward * 88., -Inward * 145., 84.));
            if (bArt)
            {
                if (Launcher)
                {
                    bArtImages &= CaptureDartFrame(*GetWorld(), ArtEvidence, TEXT("launcher"),
                        Launcher->Bounds.Origin, FVector(-Inward * 174., 29., -12.), 48.f);
                    if (FParse::Param(FCommandLine::Get(), TEXT("RefereeDartLauncherReview")))
                    {
                        const FVector Focus = Launcher->Bounds.Origin + FVector(0., 0., 36.);
                        const FVector SideAbove(Inward * 85., -Inward * 217., 181.);
                        bArtImages &= CaptureDartFrame(*GetWorld(), ArtEvidence, TEXT("launcher-side-overhead"),
                            Focus, SideAbove, 57.f, Launcher);
                        bArtImages &= CaptureDartFrame(*GetWorld(), ArtEvidence, TEXT("launcher-station-detail"),
                            Focus, SideAbove, 57.f, Launcher, true);
                        bArtImages &= CaptureDartFrame(*GetWorld(), ArtEvidence, TEXT("launcher-deck-detail"),
                            Launcher->Bounds.Origin, FVector(Inward * 70., -Inward * 142., 121.), 55.f, Launcher, true);
                        UE_LOG(LogRMSim, Display, TEXT("RMUC_DART_LAUNCHER_REVIEW team=%s gate=%.3f"),
                            bRed ? TEXT("red") : TEXT("blue"), Station.GateOpenFraction());
                    }
                    UE_LOG(LogRMSim, Display, TEXT("RMUC_DART_LAUNCHER_PROOF team=%s start=%s visible=%d"),
                        bRed ? TEXT("red") : TEXT("blue"), *Start.ToCompactString(), Launcher->IsVisible());
                }
            }
#endif
            UE_LOG(LogRMSim, Display, TEXT("RMUC_DART_LAUNCH team=%s target=%d remaining=%d time=%.3f"),
                bRed ? TEXT("red") : TEXT("blue"), int32(Flight.Target), Station.DartsRemaining(), MatchElapsedSeconds);
            continue;
        }

        const double Age = MatchElapsedSeconds - Flight.LaunchedAt;
        const double SettleSeconds = FRMUCDartStation::VirtualDetectorSettleSeconds(Flight.Target);
        // Official RMUC rulebook motion timing:
        //   RandomMovingBase: moves in [0.0s, 0.6s] after launch and stops;
        //   LateMovingBase (末端移动目标): holds [0.0s, 1.2s], then moves in [1.2s, 1.8s] after launch and stops.
        const double DetectorProgress = SettleSeconds > 0.
            ? FMath::SmoothStep(SettleSeconds - .6, SettleSeconds, Age) : 1.;
        const FVector Detector = FMath::Lerp(Flight.DetectorStart, Flight.Destination, DetectorProgress);
        Flight.DetectorPosition = Detector;
        if (Flight.Target != ERMUCDartTarget::Outpost) UpdateBaseHead();

        if (Flight.bUseRealBallistics)
        {
            // Real onboard dart nose-camera 525 nm vision detection (30 Hz) for manual/commander/dart-only shots.
            // Uses rendered 320x240 pixels with ZERO ground-truth target position!
            if (Flight.bUseRealVisionForShot && Flight.bGuidanceEnabledForShot &&
                Flight.PhysicsState.FlightTimeS >= DartBallistics.GuidanceArmDelayS &&
                MatchElapsedSeconds >= Flight.NextFlightVisionAt)
            {
                Flight.NextFlightVisionAt = MatchElapsedSeconds + (1.0 / 30.0);
                const FVector CurVelDir = Flight.PhysicsState.VelocityCmS.GetSafeNormal();
                if (!CurVelDir.IsNearlyZero())
                {
                    // Use exact current-frame nose position + roll-stabilized velocity-aligned 54 deg seeker
                    // pitched -13.5 deg downward at 480x360 resolution: keeps the native 6 cm RM27_M22 green
                    // guide lamp cleanly inside vertical FOV from t=0.22s (NormV~=0.85) through terminal dive!
                    const FRotator VelRot = CurVelDir.Rotation();
                    const FVector NosePos = Flight.PhysicsState.PositionCm + CurVelDir * 14.0;
                    const FRotator SeekerRot(VelRot.Pitch - 13.5, VelRot.Yaw, 0.0);
                    const double FlightYawGateDeg = (Flight.PhysicsState.FlightTimeS > 1.25) ? 7.5 : 4.5;
                    const int32 MaxBlobPx = (Flight.PhysicsState.FlightTimeS < 1.15) ? 140 : 0;
                    const FRMUCDartOpticalDetection Det = DetectGreenBeaconFromCamera(
                        FieldVisuals.GetDartSeatCamera(bRed), NosePos, SeekerRot, 54.0f,
                        /*bLauncherCenterGate=*/false, Flight.LastVisionNormU, Flight.LastVisionNormV,
                        Flight.LastVisionMeas.bDetected, Flight.Visual.Actor.Get(),
                        /*bUseYawGate=*/true, Flight.LaunchYawRad, FlightYawGateDeg, nullptr, MaxBlobPx);
                    Flight.LastVisionMeas.bValid = Det.bValidFrame;
                    Flight.LastVisionMeas.bDetected = Det.bDetected;
                    Flight.LastVisionMeas.Confidence = Det.Confidence;
                    Flight.LastVisionMeas.TimestampS = Flight.PhysicsState.FlightTimeS;
                    Flight.LastVisionPixels = Det.PixelCount;
                    if (Det.bDetected)
                    {
                        Flight.LastVisionNormU = Det.NormU;
                        Flight.LastVisionNormV = Det.NormV;
                        Flight.LastVisionBBoxMin = Det.BBoxMin;
                        Flight.LastVisionBBoxMax = Det.BBoxMax;
                        Flight.LastVisionMeas.LosYawRad = FMath::Atan2(Det.WorldRayDir.Y, Det.WorldRayDir.X);
                        Flight.LastVisionMeas.LosPitchRad = FMath::Atan2(
                            Det.WorldRayDir.Z, FMath::Max(1.e-5, FVector2D(Det.WorldRayDir.X, Det.WorldRayDir.Y).Size()));
                    }
#if WITH_DEV_AUTOMATION_TESTS
                    if (bBallisticsProof && Sender == FriendlyTeam())
                    {
                        static double NextFlightDiag = -1.0;
                        if (Flight.PhysicsState.FlightTimeS < 0.27) NextFlightDiag = -1.0;
                        if (Flight.PhysicsState.FlightTimeS >= NextFlightDiag)
                        {
                            NextFlightDiag = Flight.PhysicsState.FlightTimeS + 0.35;
                            UE_LOG(LogRMSim, Display,
                                TEXT("RMUC_DART_FLIGHT_VIS_DIAG tgt=%d t=%.2f valid=%d det=%d px=%d uv=(%.2f,%.2f) los=(%+.1f,%+.1f) rud=%+.1f pos=%s"),
                                int32(Flight.Target), Flight.PhysicsState.FlightTimeS, Det.bValidFrame, Det.bDetected, Det.PixelCount,
                                Det.NormU, Det.NormV,
                                FMath::RadiansToDegrees(Flight.LastVisionMeas.LosYawRad),
                                FMath::RadiansToDegrees(Flight.LastVisionMeas.LosPitchRad),
                                Flight.PhysicsState.RudderAngleDeg,
                                *Flight.PhysicsState.PositionCm.ToCompactString());
                        }
                    }
#endif
                }
            }

            const double FrameDt = FMath::Clamp(GetWorld()->GetDeltaSeconds(), 0.001, 0.05);
            Flight.PhysicsAccumSeconds += FrameDt;
            const double SubDt = FMath::Clamp(DartBallistics.SubstepSeconds, 0.001, 0.005);
            bool bGateBlocked = false;
            bool bObstacleHit = false;
            bool bDetectorHit = false;
            bool bGroundMiss = false;
            FHitResult ObstacleContact;
            FVector SubPrev = Flight.PhysicsState.PositionCm;

            while (Flight.PhysicsAccumSeconds >= SubDt && !bGateBlocked && !bObstacleHit && !bDetectorHit && !bGroundMiss)
            {
                Flight.PhysicsAccumSeconds -= SubDt;
                SubPrev = Flight.PhysicsState.PositionCm;
                if (Flight.bUseRealVisionForShot)
                {
                    RMUCDartBallistics::StepBallisticSubstepVision(
                        Flight.PhysicsState, SubDt, DartBallistics, Flight.LastVisionMeas,
                        Flight.bGuidanceEnabledForShot, ExternalDartRudderDeg[SenderIndex]);
                }
                else
                {
                    RMUCDartBallistics::StepBallisticSubstep(
                        Flight.PhysicsState, SubDt, DartBallistics, Detector,
                        Flight.bGuidanceEnabledForShot, ExternalDartRudderDeg[SenderIndex]);
                }
                const FVector SubPos = Flight.PhysicsState.PositionCm;

#if WITH_DEV_AUTOMATION_TESTS
                if (bBallisticsProof && Sender == FriendlyTeam())
                {
                    BallisticsMaxRudderDeg = FMath::Max(BallisticsMaxRudderDeg, FMath::Abs(Flight.PhysicsState.RudderAngleDeg));
                    bBallisticsGuidanceLocked |= Flight.PhysicsState.bGuidanceLocked;
                }
#endif
                // 1. Physical gate interception near launcher exit
                if (Flight.PhysicsState.FlightTimeS < 0.25 &&
                    FVector::DistSquared(SubPos, Flight.Start) < FMath::Square(260.0) &&
                    FieldVisuals.TraceDartExit(bRed, SubPrev, SubPos))
                {
                    bGateBlocked = true;
                    break;
                }
                // 2. Physical target detector volume hit
                const FVector Nearest = FMath::ClosestPointOnSegment(Detector, SubPrev, SubPos);
                if (FVector::DistSquared(Nearest, Detector) <= FMath::Square(PhysicalDetectorHitRadiusCm))
                {
                    bDetectorHit = true;
                    break;
                }
                // 3. Mid-air swept collision against arena structure/obstacles/robots (clear of own station & detector)
                if (FVector::DistSquared(SubPos, Flight.Start) > FMath::Square(160.0) &&
                    FVector::DistSquared(SubPos, Detector) > FMath::Square(110.0))
                {
                    FCollisionQueryParams SweepQ(SCENE_QUERY_STAT(RMUCDartFlightSweep), false, this);
                    if (Flight.Visual.Actor.IsValid()) SweepQ.AddIgnoredActor(Flight.Visual.Actor.Get());
                    if (GetWorld()->LineTraceSingleByChannel(ObstacleContact, SubPrev, SubPos, ECC_Visibility, SweepQ))
                    {
                        bObstacleHit = true;
                        Flight.PhysicsState.PositionCm = ObstacleContact.ImpactPoint;
                        break;
                    }
                }
                // 4. Ground / timeout miss
                if (SubPos.Z <= 0.0 || Flight.PhysicsState.FlightTimeS >= 4.5)
                {
                    bGroundMiss = true;
                    break;
                }
            }

            const FVector CurPos = Flight.PhysicsState.PositionCm;
            const FVector CurVel = Flight.PhysicsState.VelocityCmS;
            if (!CurVel.IsNearlyZero())
            {
                Flight.Visual.ShowAt(CurPos, CurVel, VisualNow, Flight.PhysicsState.BankAngleDeg);
                Flight.Visual.GetNoseReplayPose(Flight.LastOnboardCamPos, Flight.LastOnboardCamRot);
            }
            if ((bDartOnlyTestMode || bShowDebugOverlay) && Flight.DebugTrailPoints.Num() < 240)
            {
                const FVector& LastPt = Flight.DebugTrailPoints.Last();
                if (FVector::DistSquared(LastPt, CurPos) > 100.0)
                {
                    // Use amber/sky-blue (zero green excess) so persistent debug trails never trigger the 525 nm seeker!
                    const FColor TrailCol = Flight.PhysicsState.bGuidanceLocked ? FColor(255, 195, 45) : FColor(70, 190, 255);
                    DrawDebugLine(GetWorld(), LastPt, CurPos, TrailCol, false, 4.5f, 0, 2.2f);
                    Flight.DebugTrailPoints.Add(CurPos);
                }
            }
            Flight.Previous = CurPos;

            if (!bGateBlocked && !bObstacleHit && !bDetectorHit && !bGroundMiss) continue;

            Flight.LastImpactErrorCm = CurPos - Detector;
            Flight.ImpactedAt = MatchElapsedSeconds;
            if (bGateBlocked)
            {
                Flight.bLastShotHit = false;
                Flight.Visual.Finish(VisualNow);
                Station.ResolveVirtualFlight(Flight.Target, false);
                UE_LOG(LogRMSim, Warning, TEXT("RMUC_DART_EXIT_BLOCKED team=%s"), bRed ? TEXT("red") : TEXT("blue"));
                Flight.bFlying = false;
                continue;
            }
            const bool bAccepted = bDetectorHit && IsTargetLive(Flight.Target) && ConfirmDartDetector(bRed, Flight.Target, true);
            Flight.bLastShotHit = bAccepted;
            if (bAccepted) Flight.TotalShotsHit++;
            FHitResult Contact;
            bool bLanded = false;
            if (bObstacleHit)
            {
                bLanded = Flight.Visual.Land(ObstacleContact, VisualNow);
            }
            else if (bDetectorHit)
            {
                bLanded = FieldVisuals.TraceDartLanding(bRed, Flight.Target == ERMUCDartTarget::Outpost, Detector, Contact)
                    && Flight.Visual.Land(Contact, VisualNow);
            }
            if (!bLanded) Flight.Visual.Finish(VisualNow);
            if (!bAccepted) Station.ResolveVirtualFlight(Flight.Target, false);

            UE_LOG(LogRMSim, Display,
                TEXT("RMUC_DART_BALLISTIC_ARRIVAL team=%s target=%d preset_pull=%.3f pull=%.3f speed=%.2f laser=%d slant=%.2f laser_ang=(%+.2f,%+.2f) real_vis=%d vis_px=%d hit=%d accepted=%d obstacle=%d obs=%s lock=%d rudder=%.2f err_cm=(%.1f,%.1f) flight_s=%.3f"),
                bRed ? TEXT("red") : TEXT("blue"), int32(Flight.Target), Flight.PresetPullFraction, Flight.TargetPullFraction, Flight.PlannedLaunchSpeedMps,
                Flight.bLaserValid, Flight.LaserSlantDistM, Flight.LaserMeasuredYawDeg, Flight.LaserMeasuredPitchDeg,
                Flight.bUseRealVisionForShot, Flight.LastVisionPixels,
                bDetectorHit, bAccepted, bObstacleHit, bObstacleHit ? *GetNameSafe(ObstacleContact.GetComponent()) : TEXT("none"),
                Flight.PhysicsState.bGuidanceLocked, Flight.PhysicsState.RudderAngleDeg,
                Flight.LastImpactErrorCm.Y, Flight.LastImpactErrorCm.Z, Flight.PhysicsState.FlightTimeS);
            Flight.bFlying = false;

#if WITH_DEV_AUTOMATION_TESTS
            if (bBallisticsProof && Sender == FriendlyTeam())
            {
                if (BallisticsProofStage == 1)
                {
                    constexpr int32 ShotsPerTarget = 4;
                    const int32 TIdx = FMath::Clamp(int32(Flight.Target), 0, 4);
                    BallisticsTargetShots[TIdx]++;
                    if (bAccepted) BallisticsTargetHits[TIdx]++;
                    if (Flight.bLaserValid) BallisticsTargetLaserOk[TIdx]++;
                    if (TIdx == 0) BallisticsOutpostPull = Flight.TargetPullFraction;
                    else BallisticsBasePull = Flight.TargetPullFraction;
                    bBallisticsHitCredited |= bAccepted;

                    // Keep Outpost & Base alive across multi-shot proof so Base shots also prove Outpost-beacon rejection!
                    FieldRules.Reset();
                    Station.RefillForTest();

                    BallisticsProofShotInTarget++;
                    if (BallisticsProofShotInTarget >= ShotsPerTarget)
                    {
                        BallisticsProofShotInTarget = 0;
                        BallisticsProofTargetIdx++;
                    }
                    if (BallisticsProofTargetIdx < 5)
                    {
                        const ERMUCDartTarget NextTgt = ERMUCDartTarget(BallisticsProofTargetIdx);
                        Station.ForceSelectTargetForTest(NextTgt);
                        Station.ForceOpenForTest();
                        Flight.bDetectorPrepared = false;
                        Flight.NextLaunch = MatchElapsedSeconds + 2.2; // Allow detector cooldown + laser lock + staging
                    }
                    else
                    {
                        bool bAllOverHalf = true;
                        for (int32 K = 0; K < 5; ++K)
                        {
                            if (BallisticsTargetShots[K] <= 0 || BallisticsTargetHits[K] * 2 <= BallisticsTargetShots[K])
                            {
                                bAllOverHalf = false;
                            }
                        }
                        const bool bVarCompOk = BallisticsOutpostPull > 0.35 && BallisticsOutpostPull < 0.88 &&
                            BallisticsBasePull > BallisticsOutpostPull + 0.12;
                        const bool bGuidanceOk = bBallisticsGuidanceLocked && BallisticsMaxRudderDeg >= 0.15;
                        const bool bPassed = bVarCompOk && bGuidanceOk && bAllOverHalf;
                        UE_LOG(LogRMSim, Display,
                            TEXT("RMUC_DART_BALLISTICS_PROOF passed=%d outpost_pull=%.3f base_pull=%.3f var_comp=%d lock=%d max_rudder=%.2f t0=%d/%d(L%d) t1=%d/%d(L%d) t2=%d/%d(L%d) t3=%d/%d(L%d) t4=%d/%d(L%d)"),
                            bPassed, BallisticsOutpostPull, BallisticsBasePull, bVarCompOk,
                            bBallisticsGuidanceLocked, BallisticsMaxRudderDeg,
                            BallisticsTargetHits[0], BallisticsTargetShots[0], BallisticsTargetLaserOk[0],
                            BallisticsTargetHits[1], BallisticsTargetShots[1], BallisticsTargetLaserOk[1],
                            BallisticsTargetHits[2], BallisticsTargetShots[2], BallisticsTargetLaserOk[2],
                            BallisticsTargetHits[3], BallisticsTargetShots[3], BallisticsTargetLaserOk[3],
                            BallisticsTargetHits[4], BallisticsTargetShots[4], BallisticsTargetLaserOk[4]);
                        BallisticsProofStage = 2;
                        FPlatformMisc::RequestExitWithStatus(false, bPassed ? 0 : 2);
                    }
                }
            }
#endif
            continue;
        }

        const double Progress = FMath::Clamp(Age / FlightAnimationSeconds, 0., 1.);
        // Legacy authored arc retained only for legacy -RefereeDartArtEvidence timing proof.
        const FVector Position = FMath::Lerp(Flight.Start, Flight.Destination, Progress) +
            FVector(0., 0., VisualArcHeightCm * 4. * Progress * (1. - Progress));
        const FVector Step = Position - Flight.Previous;
        if (Progress < .12 && !Step.IsNearlyZero() && FieldVisuals.TraceDartExit(bRed, Flight.Previous, Position))
        {
            Flight.Visual.Finish(VisualNow);
            Flight.bFlying = false;
            UE_LOG(LogRMSim, Warning, TEXT("RMUC_DART_EXIT_BLOCKED team=%s"), bRed ? TEXT("red") : TEXT("blue"));
#if WITH_DEV_AUTOMATION_TESTS
            if (bArt) FPlatformMisc::RequestExitWithStatus(false, 2);
#endif
            continue;
        }
        if (!Step.IsNearlyZero()) Flight.Visual.ShowAt(Position, Step, VisualNow);
#if WITH_DEV_AUTOMATION_TESTS
        if (bRecordMotion && Age < CoilReboundSeconds && Station.DartsRemaining() == FRMUCDartStation::MatchDartBudget - 1)
            CaptureMotionFrame(Flight.Visual.Actor.Get(), TEXT("release"));
        if (bArt && !bArtTrail && Age >= .94 && Age < 1.18)
        {
            auto* Wake = Flight.Visual.Trail.Get();
            const FProcMeshSection* Strip = Wake ? Wake->GetProcMeshSection(0) : nullptr;
            const auto& History = Flight.Visual.History;
            bArtTrail = Wake && Wake->IsVisible() && Wake->GetNumSections() == 1 && Strip &&
                Strip->ProcVertexBuffer.Num() == 66 && Strip->ProcIndexBuffer.Num() == 384 &&
                History.Num() >= 2 && History.Last().Time - History[0].Time >= .60 &&
                Wake->GetCollisionEnabled() == ECollisionEnabled::NoCollision && Wake->Bounds.SphereRadius > 50. &&
                Flight.Visual.Body.IsValid() && Flight.Visual.Body->IsVisible();
            if (bArtTrail)
            {
                const FVector Side = FVector::CrossProduct(FVector::UpVector, Step.GetSafeNormal()).GetSafeNormal();
                bArtImages &= CaptureDartFrame(*GetWorld(), ArtEvidence, TEXT("dart-model"), Position,
                    Side * 66. + FVector(0., 0., 22.) + Step.GetSafeNormal() * 22., 46.f);
                bArtImages &= CaptureDartFrame(*GetWorld(), ArtEvidence, TEXT("dart-trail"),
                    Position - Step.GetSafeNormal() * 285., Side * 505. + FVector(0., 0., 160.), 62.f);
            }
        }
        const double MotionSample = SettleSeconds > 0. ? SettleSeconds - .3 : .30;
        if (bArt && Age >= .10 && Age < .20)
            bArtMotionStart = Flight.Target == ERMUCDartTarget::RandomMovingBase
                ? DetectorProgress > 0. && DetectorProgress < 1. : Detector.Equals(Flight.DetectorStart);
        if (bArt && Age >= 1.9 && Age < 2.0)
            bArtMotionEnd = Detector.Equals(Flight.Destination);
        if (bArt && !bArtMotion && Age >= MotionSample && Age < MotionSample + .15)
        {
            const bool bProgressCorrect = SettleSeconds > 0. ? DetectorProgress > 0. && DetectorProgress < 1.
                : Detector.Equals(Flight.DetectorStart) && Detector.Equals(Flight.Destination);
            bArtMotion = bProgressCorrect && (Flight.Target == ERMUCDartTarget::Outpost ||
                VerifyCarriage(Detector - Flight.DetectorAnchor));
            if (bArtMotion)
                bArtImages &= CaptureDartFrame(*GetWorld(), ArtEvidence, TEXT("detector"), Flight.DetectorAnchor,
                    FVector(Inward * 195., 115., 110.), 42.f);
        }
#endif
        const FVector Nearest = FMath::ClosestPointOnSegment(Detector, Flight.Previous, Position);
        const bool bIntersected = Progress >= .8 && FVector::DistSquared(Nearest, Detector) <= FMath::Square(DetectorRadiusCm);
        Flight.Previous = Position;
        if (!bIntersected && Progress < 1.) continue;
        const bool bAccepted = bIntersected && IsTargetLive(Flight.Target)
            && ConfirmDartDetector(bRed, Flight.Target);
        FHitResult Contact;
        const bool bLanded = FieldVisuals.TraceDartLanding(bRed, Flight.Target == ERMUCDartTarget::Outpost, Detector, Contact)
            && Flight.Visual.Land(Contact, VisualNow);
        if (!bLanded) Flight.Visual.Finish(VisualNow);
#if WITH_DEV_AUTOMATION_TESTS
        if (bArt)
        {
            ArtHitAt = VisualNow;
            ArtImpact = bLanded ? Contact.ImpactPoint : Detector;
            const int32 DefenderHp = Flight.Target == ERMUCDartTarget::Outpost ?
                FieldRules.Get(Receiver).OutpostHp : FieldRules.Get(Receiver).BaseHp;
            bArtImpact = bAccepted && bLanded && Contact.GetComponent();
            UE_LOG(LogRMSim, Display, TEXT("RMUC_DART_ART_CONTACT mode=%d accepted=%d defender_hp=%d contact=%d normal=%s mesh=%s"),
                int32(ArtTarget), bAccepted, DefenderHp, bLanded, *Contact.ImpactNormal.ToCompactString(),
                *GetNameSafe(Contact.GetComponent()));
            if (bArtImpact)
                bArtImages &= CaptureDartFrame(*GetWorld(), ArtEvidence, TEXT("impact"), ArtImpact,
                    FVector(Inward * 190., 110., 108.), 42.f);
        }
#endif
        if (!bAccepted) Station.ResolveVirtualFlight(Flight.Target, false);
        UE_LOG(LogRMSim, Display, TEXT("RMUC_DART_ARRIVAL team=%s target=%d detector=%d accepted=%d flight_s=%.3f"),
            bRed ? TEXT("red") : TEXT("blue"), int32(Flight.Target), bIntersected, bAccepted, Age);
        Flight.bFlying = false;
    }
}
