#include "RMUCGameReferee.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Camera/CameraActor.h"
#include "Camera/CameraComponent.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Dom/JsonObject.h"
#include "Engine/GameViewportClient.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformMisc.h"
#include "ImageUtils.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "RenderingThread.h"
#include "VehicleRig.h"

namespace
{
struct FRuneLampShot
{
    FString Name;
    FRMUCRuneFaceVisualState Stage;
    int32 Targets = 0, HitRims = 0, Centres = 0, SolidArms = 0;
    int32 Progress = 0;
    double Wave = .28;
    bool bPriorBlueLamp = false;
};

const TArray<FRuneLampShot>& RuneLampShots()
{
    static const TArray<FRuneLampShot> Shots = []
    {
        TArray<FRuneLampShot> Array{
            {TEXT("01-idle"), {}, 0, 0, 0, 0, 0},
            {TEXT("02-small-open"), {0, 2, 0, 0, false, false, false, true}, 2, 0, 0, 0, 0},
            {TEXT("03-small-after-hit"), {8, 2, 0, 1, false, false, false, true}, 2, 8, 0, 8, 0},
            {TEXT("04-large-two"), {0, 10, 0, 1, true, false, false, true}, 10, 0, 0, 0, 1},
            {TEXT("05-large-first-hit"), {0, 8, 2, 1, true, false, false, true}, 8, 0, 0, 0, 1},
            {TEXT("06-large-next-group"), {0, 3, 0, 2, true, false, false, true}, 3, 0, 0, 0, 2},
            {TEXT("07-large-mid-progress"), {0, 3, 0, 3, true, false, false, true}, 3, 0, 0, 0, 3},
            {TEXT("07-large-late-progress"), {0, 3, 0, 4, true, false, false, true}, 3, 0, 0, 0, 4},
            {TEXT("08-group-blackout"), {8, 0, 0, 1, false, true, false, true}, 0, 0, 0, 0, 0},
            {TEXT("08-large-group-blackout"), {0, 0, 0, 2, true, true, false, true}, 0, 0, 0, 0, 0},
            {TEXT("09-failure-reset"), {0, 0, 0, 0, true, true, false, true}, 0, 0, 0, 0, 0},
            {TEXT("10-small-success"), {31, 0, 0, 5, false, false, true, false}, 0, 0, 31, 31, 0},
            {TEXT("11-large-success"), {31, 0, 0, 5, true, false, true, false}, 0, 0, 31, 31, 0},
            {TEXT("12-expired"), {}, 0, 0, 0, 0, 0},
        };
        for (int32 Frame = 0; Frame < 17; ++Frame)
            Array.Add({FString::Printf(TEXT("flow-%02d"), Frame), {0, 10, 0, 1, true, false, false, true},
                10, 0, 0, 0, 1, double(Frame) / 17.});
        constexpr double PreviousTrough = (1.75 - .33) / 1.4;
        constexpr double CompareWave = PreviousTrough / .68 + .41 - 1.;
        Array.Add({TEXT("compare-blue-before"), {0, 10, 0, 1, true, false, false, true}, 10, 0, 0, 0, 1, CompareWave, true});
        Array.Add({TEXT("compare-blue-after"), {0, 10, 0, 1, true, false, false, true}, 10, 0, 0, 0, 1, CompareWave});
        return Array;
    }();
    return Shots;
}

TOptional<bool> CaptureRuneLampComparison(FRMUCFieldDeviceVisuals& Field, AVehicleRig& Vehicle,
    const FString& Directory, bool bRed)
{
    struct FSequence
    {
        TWeakObjectPtr<USceneCaptureComponent2D> Camera;
        int32 Index = 0;
        uint64 CaptureAt = 0;
        double EarlyFlow = 0.;
    };
    static FSequence Sequence;
    constexpr double Angle = .18;
    if (!Sequence.Camera.IsValid())
    {
        if (!Field.IsRuneReady() || !IFileManager::Get().MakeDirectory(*Directory, true)) return false;
        const auto* Mount = Vehicle.GetCameras().Find(TEXT("aim_camera"));
        if (!Mount || !IsValid(*Mount)) return false;
        Field.UpdateRune(Angle, 0., {}, {});
        FVector Centre = FVector::ZeroVector;
        for (int32 Index = 0; Index < 5; ++Index)
        {
            FTransform Plate;
            if (!Field.GetRuneFixtureFace(bRed, Index, Plate)) return false;
            Centre += .2 * Plate.GetLocation();
        }

        auto* Camera = NewObject<USceneCaptureComponent2D>(&Vehicle);
        Vehicle.AddInstanceComponent(Camera);
        Camera->bCaptureEveryFrame = false;
        Camera->bCaptureOnMovement = false;
        Camera->bAlwaysPersistRenderingState = true;
        Camera->FOVAngle = 75.f;
        Camera->CaptureSource = ESceneCaptureSource::SCS_FinalColorLDR;
        auto* Target = NewObject<UTextureRenderTarget2D>(Camera);
        Target->RenderTargetFormat = RTF_RGBA8_SRGB;
        Target->InitAutoFormat(1280, 720);
        Target->UpdateResourceImmediate(true);
        Camera->TextureTarget = Target;
        Camera->RegisterComponent();
        const FVector Origin = (*Mount)->GetComponentLocation();
        Camera->SetWorldLocationAndRotation(Origin, (Centre - Origin).Rotation());
        Sequence.Camera = Camera;
    }

    const auto& Shots = RuneLampShots();
    const auto& Shot = Shots[Sequence.Index];
    if (Sequence.CaptureAt == 0)
    {
        // Freeze geometry, mount and exposure. Commit the material/mesh-section changes on
        // real render frames before reading the capture.
        const double Time = .68 * (1. + Shot.Wave - (bRed ? 0. : .41));
        Field.UpdateRune(Angle, -1., {}, {});
        Field.UpdateRune(Angle, Time, bRed ? Shot.Stage : FRMUCRuneFaceVisualState{},
            bRed ? FRMUCRuneFaceVisualState{} : Shot.Stage, Shot.bPriorBlueLamp);
        Sequence.CaptureAt = GFrameCounter + 4;
        return {};
    }
    if (GFrameCounter < Sequence.CaptureAt) return {};

    const auto Evidence = Field.GetRuneLampEvidence(bRed);
    bool bMasks = Evidence.TargetMask == Shot.Targets && Evidence.FlowMask == Shot.Targets &&
        Evidence.HitRimMask == Shot.HitRims && Evidence.HitRailsMask == Shot.HitRims &&
        Evidence.SuccessCentreMask == Shot.Centres &&
        Evidence.FullArmMask == Shot.SolidArms && Evidence.bHubOn == (Shot.Stage.bInAttempt || Shot.Stage.bActivated);
    for (int32 Arm = 0; Arm < 5; ++Arm)
        bMasks &= Evidence.ProgressByArm[Arm] == ((Shot.Targets & (1 << Arm)) ? 0 : Shot.Progress);
    if (Shot.Name == TEXT("flow-04")) Sequence.EarlyFlow = Evidence.FlowMoment;
    if (Shot.Name == TEXT("flow-10")) bMasks &= Evidence.FlowMoment > Sequence.EarlyFlow + .12;

    auto* Camera = Sequence.Camera.Get();
    Camera->CaptureScene();
    FlushRenderingCommands();
    Camera->CaptureScene();
    FlushRenderingCommands();
    FImage Image;
    TArray64<uint8> Bytes;
    const bool bSaved = FImageUtils::GetRenderTargetImage(Camera->TextureTarget, Image) &&
        !Image.RawData.IsEmpty() && FImageUtils::CompressImage(Bytes, TEXT("PNG"), Image) &&
        FFileHelper::SaveArrayToFile(Bytes, *FPaths::Combine(Directory, Shot.Name + TEXT(".png")));
    UE_LOG(LogRMSim, Display, TEXT("RMUC_RUNE_LAMP_COMPARE team=%s frame=%s saved=%d masks=%d target=%d rim=%d centre=%d arm=%d flow=%d progress=%d hub=%d moment=%.4f origin=%s"),
        bRed ? TEXT("red") : TEXT("blue"), *Shot.Name, bSaved, bMasks, Evidence.TargetMask, Evidence.HitRimMask,
        Evidence.SuccessCentreMask, Evidence.FullArmMask, Evidence.FlowMask, Evidence.ProgressSegments, Evidence.bHubOn,
        Evidence.FlowMoment, *Camera->GetComponentLocation().ToCompactString());
    if (!bSaved || !bMasks) return false;
    Sequence.CaptureAt = 0;
    if (++Sequence.Index != Shots.Num() - (bRed ? 2 : 0)) return {};
    Camera->DestroyComponent();
    return true;
}
}

AActor* ARMUCGameReferee::GetRuneProbeCamera() const
{
    return RuneLifecycleProbe.Camera.Get();
}

void ARMUCGameReferee::StepRuneLifecycleProbe()
{
    using Phase = FRMUCRuneRules::Phase;
    static const FString CompareDirectory = []()
    {
        FString Path;
        FParse::Value(FCommandLine::Get(), TEXT("RefereeRuneLampComparison="), Path);
        return Path;
    }();
    if (!CompareDirectory.IsEmpty())
    {
        if (GameProgress != ERMUCGameProgress::Running || MatchElapsedSeconds < 3.) return;
        const auto Result = Rig ? CaptureRuneLampComparison(FieldVisuals, *Rig, CompareDirectory, IsFriendlyRed()) : TOptional<bool>(false);
        if (Result.IsSet())
        {
            UE_LOG(LogRMSim, Display, TEXT("RMUC_RUNE_LAMP_COMPARE_FINISHED passed=%d"), Result.GetValue());
            FPlatformMisc::RequestExitWithStatus(true, Result.GetValue() ? 0 : 2);
        }
        return;
    }
    static const FString Output = []()
    {
        FString Path;
        FParse::Value(FCommandLine::Get(), TEXT("RefereeRuneLifecycleProbe="), Path);
        return Path;
    }();
    if (Output.IsEmpty() || GameProgress != ERMUCGameProgress::Running) return;
    static double DarkSince = -1., MaxDark = 0., MinPlate = 100., MaxPlate = 0.;
    auto& Probe = RuneLifecycleProbe;
    const bool bRed = IsFriendlyRed();
    const TCHAR* Mode = Probe.bBig ? TEXT("large") : TEXT("small");
    auto Finish = [Mode](bool bPassed, const TCHAR* Reason)
    {
        UE_LOG(LogRMSim, Display, TEXT("RMUC_RUNE_PROOF_FINISHED mode=%s passed=%d reason=%s"), Mode, bPassed, Reason);
        FPlatformMisc::RequestExitWithStatus(true, bPassed ? 0 : 2);
    };
    if (!FieldVisuals.IsRuneReady()) { Finish(false, TEXT("missing_mesh")); return; }
    if (!Probe.Camera.IsValid())
    {
        FTransform Plate;
        FVector Centre = FVector::ZeroVector;
        for (int32 Index = 0; Index < 5; ++Index)
        {
            if (!FieldVisuals.GetRuneFixtureFace(bRed, Index, Plate)) { Finish(false, TEXT("missing_plate")); return; }
            Centre += .2 * Plate.GetLocation();
        }
        const FVector Out = (bRed ? 1. : -1.) * Plate.GetRotation().GetForwardVector();
        const FVector Location = Centre + 465. * Out + FVector(0., 0., 35.);
        Probe.Camera = GetWorld()->SpawnActor<ACameraActor>(Location, (Centre - Location).Rotation());
        if (!Probe.Camera.IsValid()) { Finish(false, TEXT("missing_probe_camera")); return; }
        Probe.Camera->GetCameraComponent()->FieldOfView = 42.f;
        UE_LOG(LogRMSim, Display, TEXT("RMUC_RUNE_PROOF_WAITING mode=small"));
    }
    if (auto* PC = GetWorld()->GetFirstPlayerController()) PC->SetViewTarget(Probe.Camera.Get());
    const auto Capture = [&](const TCHAR* Name)
    {
        FScreenshotRequest::RequestScreenshot(FPaths::Combine(Output, FString::Printf(TEXT("%s-%s.png"), Mode, Name)),
            false, false);
    };
    const double Time = MatchElapsedSeconds;
    const auto& Face = RuneRules.Get(bRed);
    const auto Light = FieldVisuals.GetRuneLampEvidence(bRed);
    if (!Probe.bStarted)
    {
        if (Face.State != Phase::Activating) return;
        const int32 ExpectedTargets = Probe.bBig ? 2 : 1;
        if (FMath::CountBits(static_cast<uint32>(Face.Targets)) != ExpectedTargets || Face.bBig != Probe.bBig)
        { Finish(false, TEXT("opening_targets")); return; }
        DarkSince = -1.;
        MaxDark = 0.;
        MinPlate = 100.;
        MaxPlate = 0.;
        Probe.bStarted = true;
        Probe.BegunAt = Time;
        Probe.NextShot = Time + .90;
        UE_LOG(LogRMSim, Display, TEXT("RMUC_RUNE_PROOF_ACTIVATING mode=%s time=%.3f targets=%d"), Mode, Time, Face.Targets);
    }

    if (Face.State == Phase::Activating)
    {
        if (Time - Probe.BegunAt < .90)
        {
            if (Light.Flow > .05)
            {
                Probe.MinFlow = FMath::Min(Probe.MinFlow, Light.FlowMoment);
                Probe.MaxFlow = FMath::Max(Probe.MaxFlow, Light.FlowMoment);
            }
            if (Time - Probe.BegunAt > .22)
            {
                MinPlate = FMath::Min(MinPlate, Light.Plate);
                MaxPlate = FMath::Max(MaxPlate, Light.Plate);
            }
            if (Time - Probe.BegunAt > .20 && !Probe.bTargetScreenshot)
            {
                Probe.bTargetScreenshot = true;
                Capture(TEXT("targets"));
            }
        }
        const bool bHasPartialProgress = Probe.bBig ? Light.ProgressSegments > 0 : Light.FullArm > .05;
        if (Face.Groups > 0 && Face.Targets != 0 && bHasPartialProgress && !Probe.bProgressScreenshot)
        {
            Probe.bProgressScreenshot = true;
            Capture(TEXT("progress"));
        }
        if (Face.Targets == 0 && Face.Groups > 0 && Light.Plate <= .01 && Light.Flow <= .01 && Light.Progress <= .01)
        {
            Probe.bBlackout = true;
            if (DarkSince < 0.) DarkSince = Time;
        }
        else if (DarkSince >= 0.)
        {
            MaxDark = FMath::Max(MaxDark, Time - DarkSince);
            DarkSince = -1.;
        }
        if (Face.Confirmed && Light.TargetMask == Face.Targets && Light.FlowMask == Face.Targets)
            Probe.bConfirmed = true;
        if (Time >= Probe.NextShot && Face.Targets)
        {
            const int32 Target = FMath::CountTrailingZeros(static_cast<uint32>(Face.Targets));
            FTransform Plate;
            if (!FieldVisuals.GetRuneFixtureFace(bRed, Target, Plate)) { Finish(false, TEXT("lost_plate")); return; }
            const FVector Out = (bRed ? 1. : -1.) * Plate.GetRotation().GetForwardVector();
            const FTransform TestMuzzle((-Out).Rotation(), Plate.GetLocation() + 20. * Out);
            if (RequestRosShot(Rig, TestMuzzle) != TEXT("accepted")) { Finish(false, TEXT("test_muzzle_rejected")); return; }
            Probe.NextShot = Time + .23;
        }
        if (Time - Probe.BegunAt > 12.) Finish(false, TEXT("no_full_hit_sequence"));
        return;
    }
    if (Face.State == Phase::Failed) { Finish(false, TEXT("test_missed_moving_plate")); return; }
    if (Face.State == Phase::Activated)
    {
        if (Probe.ActiveAt < 0.)
        {
            const double Duration = Face.BuffUntil - Time;
            const int32 ExpectedHits = Probe.bBig ? 10 : 5;
            const int32 ExpectedDefence = Probe.bBig ? 50 : 25;
            const int32 ExpectedAttack = Probe.bBig ? 300 : 0;
            const int32 ExpectedCooling = Probe.bBig ? 5 : 1;
            const double ExpectedDuration = Probe.bBig ? 60. : 45.;
            if (Face.Groups != 5 || Face.Hits != ExpectedHits || Face.DefencePercent != ExpectedDefence ||
                Face.AttackPercent != ExpectedAttack || Face.CoolingMultiplier != ExpectedCooling ||
                !FMath::IsNearlyEqual(Duration, ExpectedDuration, .10) || !Probe.bBlackout || MaxDark <= 0. || MaxDark > .20 ||
                (Probe.bBig && !Probe.bConfirmed) || Probe.MaxFlow - Probe.MinFlow < .15 || MinPlate <= .5 ||
                MaxPlate - MinPlate > .25 || !Probe.bProgressScreenshot)
            {
                UE_LOG(LogRMSim, Warning, TEXT("RMUC_RUNE_PROOF_SETTLE_MISMATCH groups=%d hits=%d duration=%.3f dark_ms=%.1f flow_span=%.3f plate_min=%.3f plate_max=%.3f confirmed=%d progress=%d"),
                    Face.Groups, Face.Hits, Duration, 1000. * MaxDark, Probe.MaxFlow - Probe.MinFlow,
                    MinPlate, MaxPlate, Probe.bConfirmed, Probe.bProgressScreenshot);
                Finish(false, TEXT("settlement_or_visual_transition_missing"));
                return;
            }
            Probe.ActiveAt = Time;
            UE_LOG(LogRMSim, Display, TEXT("RMUC_RUNE_PROOF_SETTLED mode=%s time=%.3f groups=%d hits=%d ring_total=%d defence=%d attack=%d cooling=%d duration=%.3f flow_span=%.3f blink_span=%.3f max_blackout_ms=%.1f"),
                Mode, Time, Face.Groups, Face.Hits, Face.RingTotal, Face.DefencePercent, Face.AttackPercent,
                Face.CoolingMultiplier, Duration, Probe.MaxFlow - Probe.MinFlow, MaxPlate - MinPlate, 1000. * MaxDark);
        }
        // A hit changes the referee state after this tick's lamp update. Check the
        // rendered success pattern after the subsequent lighting update has settled.
        if (Time - Probe.ActiveAt > .30 && !Probe.bActiveScreenshot)
        {
            Probe.bActiveScreenshot = true;
            if (Light.FullArm <= .05 || Own().EnergyBuffTimer <= 0. || Light.ActivePointLights != 15 ||
                Light.SuccessCentreMask != 31 || Light.HitRimMask != 0 || Light.FullArmMask != 31 || Light.FlowMask != 0)
            { Finish(false, TEXT("no_activated_lamps_or_robot_buff")); return; }
            UE_LOG(LogRMSim, Display, TEXT("RMUC_RUNE_DIRECT_LIGHTS mode=%s arm_emitters=%d"),
                Mode, Light.ActivePointLights);
            Capture(TEXT("activated"));
        }
        return;
    }

    if (Probe.ActiveAt < 0.) { Finish(false, TEXT("activation_expired_early")); return; }
    if (Time < Face.BuffUntil + .40) return;
    if (Face.DefencePercent || Face.AttackPercent || Face.CoolingMultiplier != 1 || Own().EnergyBuffTimer > 0. ||
        FMath::Max(FMath::Max(Light.Plate, Light.Flow), FMath::Max(Light.Progress, Light.FullArm)) > .03 ||
        Light.ActivePointLights != 0)
    {
        UE_LOG(LogRMSim, Warning, TEXT("RMUC_RUNE_PROOF_EXPIRY_MISMATCH mode=%s groups=%d plate=%.3f flow=%.3f progress=%.3f full=%.3f buff_seconds=%.3f"),
            Mode, Face.Groups, Light.Plate, Light.Flow, Light.Progress, Light.FullArm, Own().EnergyBuffTimer);
        Finish(false, TEXT("buff_or_lights_not_expired"));
        return;
    }
    if (Probe.ExpiredAt < 0.)
    {
        Probe.ExpiredAt = Time;
        Capture(TEXT("expired"));
        UE_LOG(LogRMSim, Display, TEXT("RMUC_RUNE_PROOF_EXPIRED mode=%s time=%.3f elapsed=%.3f off=1"),
            Mode, Time, Time - Probe.ActiveAt);
    }
    if (Time < Probe.ExpiredAt + 2.50) return;
    if (Probe.bBig) { Finish(true, TEXT("both_lifecycles_complete")); return; }
    const auto Camera = Probe.Camera;
    Probe = {};
    Probe.Camera = Camera;
    Probe.bBig = true;
    MatchElapsedSeconds = 180.;
    StageRemainSeconds = 240.;
    RuneRules.AdvanceTo(MatchElapsedSeconds);
    UE_LOG(LogRMSim, Display, TEXT("RMUC_RUNE_PROOF_WAITING mode=large"));
}
#endif
