#pragma once

#include "CoreMinimal.h"
#include "Async/Future.h"
#include "vision_api.h"

// Lifetime and frame sequencing for the optional RMUC virtual camera observer.
class FRMUCVisualRuneTracker
{
public:
    struct FObservation
    {
        int32 Mode = 0;
        int32 Detected = 0;
        int32 UpstreamStatus = 3;
        int32 FitInliers = -1;
        RmsimRuneLoss Loss = RmsimRuneLoss::Unavailable;
        bool bSelected = false;
        bool bHasPrediction = false;
        double Stamp = 0.;
        FVector Current = FVector::ZeroVector;
        FVector Prediction[9] = {};
    };

    ~FRMUCVisualRuneTracker();
    bool Initialize(const FString& Library, const FString& Model, const FString& TrackerConfig, FString& Error);
    void Shutdown();
    void Reset();
    void Submit(const TArray<uint8>& Rgb, FIntPoint Extent, double HorizontalFovDegrees,
                const FTransform& CameraInObservationFrame, int32 Mode, bool bRed, double Stamp);
    const FObservation* Latest(double Stamp, int32 Mode);

private:
    struct FNative;
    TSharedPtr<FNative, ESPMode::ThreadSafe> Native;
    struct FResult
    {
        FObservation Observation;
        int64 Generation = 0;
    };
    struct FQueuedFrame
    {
        TArray<uint8> Rgb;
        FIntPoint Extent = FIntPoint::ZeroValue;
        double HorizontalFovDegrees = 75.;
        FTransform CameraInObservationFrame = FTransform::Identity;
        int32 Mode = 0;
        bool bRed = false;
        double Stamp = 0.;
        bool bValid = false;
    };
    TFuture<FResult> Pending;
    FQueuedFrame QueuedFrame;
    FObservation Observation;
    int64 Generation = 0;
    int32 BusyDrops = 0;
    void Launch(FQueuedFrame&& Frame);
    void Poll();
};
