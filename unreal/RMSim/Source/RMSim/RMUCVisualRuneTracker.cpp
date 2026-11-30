#include "RMUCVisualRuneTracker.h"

#include "Async/Async.h"
#include "HAL/PlatformProcess.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "VehicleRig.h"

namespace
{
const TCHAR* LossName(RmsimRuneLoss Loss)
{
    switch (Loss)
    {
    case RmsimRuneLoss::None: return TEXT("none");
    case RmsimRuneLoss::InvalidFrame: return TEXT("invalid_frame");
    case RmsimRuneLoss::InferenceError: return TEXT("inference_error");
    case RmsimRuneLoss::NoDetection: return TEXT("no_detection");
    case RmsimRuneLoss::NoEligibleTarget: return TEXT("no_eligible_target");
    case RmsimRuneLoss::InvalidPose: return TEXT("invalid_pose");
    default: return TEXT("diagnostics_unavailable");
    }
}
}

struct FRMUCVisualRuneTracker::FNative
{
    void* Library = nullptr;
    void* State = nullptr;
    RmsimRuneDestroy Destroy = nullptr;
    RmsimRuneReset Reset = nullptr;
    RmsimRuneObserve Observe = nullptr;
    RmsimRunePredict Predict = nullptr;
    RmsimRuneReadDiagnostics ReadDiagnostics = nullptr;
    int64 Generation = -1;

    ~FNative()
    {
        // Guard against teardown after static/engine exit (ONNX Runtime threadpools / CRT may already be torn down).
        // Never FreeDllHandle on the ONNX-linked DLL at process exit; let the OS reclaim cleanly without AV.
        if (!IsEngineExitRequested() && State && Destroy)
        {
            Destroy(State);
            State = nullptr;
        }
    }
};

FRMUCVisualRuneTracker::~FRMUCVisualRuneTracker()
{
    Shutdown();
}

void FRMUCVisualRuneTracker::Shutdown()
{
    QueuedFrame = {};
    if (Pending.IsValid())
    {
        if (!IsEngineExitRequested())
        {
            Pending.Wait();
        }
        Pending = {};
    }
    Native.Reset();
}

bool FRMUCVisualRuneTracker::Initialize(const FString& Library, const FString& Model,
    const FString& TrackerConfig, FString& Error)
{
    auto Loaded = MakeShared<FNative, ESPMode::ThreadSafe>();
    Loaded->Library = FPlatformProcess::GetDllHandle(*Library);
    if (!Loaded->Library)
    {
        Error = FString::Printf(TEXT("Cannot load RMUC rune vision library %s"), *Library);
        return false;
    }
    auto Export = [&](const TCHAR* Name) { return FPlatformProcess::GetDllExport(Loaded->Library, Name); };
    auto Abi = reinterpret_cast<RmsimRuneAbi>(Export(TEXT("rmsim_rune_abi")));
    if (!Abi || Abi() != RmsimRuneAbiVersion)
    {
        Error = TEXT("RMUC rune vision runtime version mismatch. Run Prepare.ps1.");
        return false;
    }
    auto Create = reinterpret_cast<RmsimRuneCreate>(Export(TEXT("rmsim_rune_create")));
    Loaded->Destroy = reinterpret_cast<RmsimRuneDestroy>(Export(TEXT("rmsim_rune_destroy")));
    Loaded->Reset = reinterpret_cast<RmsimRuneReset>(Export(TEXT("rmsim_rune_reset")));
    Loaded->Observe = reinterpret_cast<RmsimRuneObserve>(Export(TEXT("rmsim_rune_observe")));
    Loaded->Predict = reinterpret_cast<RmsimRunePredict>(Export(TEXT("rmsim_rune_predict")));
    Loaded->ReadDiagnostics = reinterpret_cast<RmsimRuneReadDiagnostics>(Export(TEXT("rmsim_rune_read_diagnostics")));
    if (Create && Loaded->Destroy && Loaded->Reset && Loaded->Observe && Loaded->Predict)
        Loaded->State = Create(TCHAR_TO_UTF8(*Model), TCHAR_TO_UTF8(*TrackerConfig));
    if (!Loaded->State)
    {
        Error = TEXT("Cannot initialize the pinned rune model and tracker settings");
        return false;
    }
    Native = MoveTemp(Loaded);
    return true;
}

void FRMUCVisualRuneTracker::Reset()
{
    ++Generation;
    Observation = {};
    QueuedFrame = {};
    BusyDrops = 0;
}

void FRMUCVisualRuneTracker::Launch(FQueuedFrame&& Queued)
{
    if (!Native || !Queued.bValid || Queued.Rgb.Num() != Queued.Extent.X * Queued.Extent.Y * 3) return;
    const FVector Position = Queued.CameraInObservationFrame.GetLocation() * .01;
    const FQuat Rotation = Queued.CameraInObservationFrame.GetRotation();
    const double Focal = .5 * Queued.Extent.X / FMath::Tan(.5 * FMath::DegreesToRadians(Queued.HorizontalFovDegrees));
    TArray<uint8> Pixels = MoveTemp(Queued.Rgb);
    const FIntPoint Extent = Queued.Extent;
    const int32 Mode = Queued.Mode;
    const bool bRed = Queued.bRed;
    const double Stamp = Queued.Stamp;
    Queued.bValid = false;
    Pending = Async(EAsyncExecution::ThreadPool, [Backend = Native, Pixels = MoveTemp(Pixels), Stamp, Extent,
        Position, Rotation, Focal, Mode, bRed, FrameGeneration = Generation]()
    {
        if (Backend->Generation != FrameGeneration)
        {
            Backend->Reset(Backend->State);
            Backend->Generation = FrameGeneration;
        }
        RmsimRuneFrame Frame{Pixels.GetData(), Extent.X, Extent.Y, Mode, bRed ? 1 : 0, Stamp, Focal,
            {Position.X, -Position.Y, Position.Z}, {-Rotation.X, Rotation.Y, -Rotation.Z, Rotation.W}};
        RmsimRuneObservation Visible;
        FResult Result;
        Result.Generation = FrameGeneration;
        auto& Out = Result.Observation;
        Out.Stamp = Stamp;
        Out.Mode = Mode;
        const bool bObserved = Backend->Observe(Backend->State, &Frame, &Visible) != 0;
        if (Backend->ReadDiagnostics)
        {
            RmsimRuneDiagnostics Diagnostics;
            Backend->ReadDiagnostics(Backend->State, &Diagnostics);
            Out.Loss = Diagnostics.loss;
            Out.FitInliers = Diagnostics.fit_inliers;
        }
        if (!bObserved) return Result;
        auto UePosition = [](const double* P) { return 100. * FVector(P[0], -P[1], P[2]); };
        Out.Detected = Visible.detections;
        Out.UpstreamStatus = Visible.tracking_status;
        Out.Current = UePosition(Visible.current);
        Out.bSelected = Visible.selected != 0;
        Out.bHasPrediction = true;
        for (int32 Index = 0; Out.bHasPrediction && Index < UE_ARRAY_COUNT(Out.Prediction); ++Index)
        {
            double Point[3];
            Out.bHasPrediction = Backend->Predict(Backend->State, Stamp + .1 * Index, Point) != 0;
            if (Out.bHasPrediction) Out.Prediction[Index] = UePosition(Point);
        }
        return Result;
    });
}

void FRMUCVisualRuneTracker::Poll()
{
    if (!Pending.IsValid() || !Pending.IsReady()) return;
    const auto Result = Pending.Get();
    Pending = {};
    if (Result.Generation == Generation)
    {
        Observation = Result.Observation;
        static const bool bTrace = FParse::Param(FCommandLine::Get(), TEXT("RefereeProjectileTrace"));
        if (bTrace && (Observation.Mode == 1 || Observation.Mode == 2))
            UE_LOG(LogRMSim, Display, TEXT("RMUC_RUNE_OBSERVATION stamp=%.3f mode=%d status=%d inliers=%d detections=%d selected=%d busy_drops=%d reason=%s"),
                Observation.Stamp, Observation.Mode, Observation.UpstreamStatus, Observation.FitInliers, Observation.Detected,
                Observation.bSelected, BusyDrops, LossName(Observation.Loss));
    }
    if (QueuedFrame.bValid)
    {
        FQueuedFrame Next = MoveTemp(QueuedFrame);
        QueuedFrame = {};
        Launch(MoveTemp(Next));
    }
}

void FRMUCVisualRuneTracker::Submit(const TArray<uint8>& Rgb, FIntPoint Extent, double HorizontalFovDegrees,
    const FTransform& CameraInObservationFrame, int32 Mode, bool bRed, double Stamp)
{
    Poll();
    if (!Native || Rgb.Num() != Extent.X * Extent.Y * 3) return;
    FQueuedFrame Incoming;
    Incoming.Rgb = Rgb;
    Incoming.Extent = Extent;
    Incoming.HorizontalFovDegrees = HorizontalFovDegrees;
    Incoming.CameraInObservationFrame = CameraInObservationFrame;
    Incoming.Mode = Mode;
    Incoming.bRed = bRed;
    Incoming.Stamp = Stamp;
    Incoming.bValid = true;
    if (Pending.IsValid())
    {
        if (QueuedFrame.bValid) ++BusyDrops;
        QueuedFrame = MoveTemp(Incoming);
        return;
    }
    Launch(MoveTemp(Incoming));
}

const FRMUCVisualRuneTracker::FObservation* FRMUCVisualRuneTracker::Latest(double Stamp, int32 Mode)
{
    Poll();
    return Observation.Mode == Mode && Stamp >= Observation.Stamp && Stamp - Observation.Stamp <= .45
        ? &Observation : nullptr;
}
