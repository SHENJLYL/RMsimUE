#pragma once
#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "RosBridgeComponent.generated.h"

class AVehicleRig;
class USceneCaptureComponent2D;
class UTextureRenderTarget2D;
class FSocket;
class ISocketSubsystem;
class FJsonObject;
class FJsonValue;
class ATrainingRange;
class ARMUCGameReferee;
class URosAimController;
class URosImuComponent;
class URosLidarComponent;
class FRMUCVisualRuneTracker;

struct FRosBridgeOptions
{
    int32 PortOverride = -1;
    FString RobotIdOverride;
    FString BindAddress;
    double CapturePhaseFraction = 0.0;
    bool bLightweightAimCamera = false;
    bool bAllowImu = true;
    bool bAllowLidar = true;
    bool bManualAim = false;
    double LidarRayScale = 1.0;
};

UCLASS()
class RMSIM_API URosBridgeComponent : public UActorComponent
{
    GENERATED_BODY()
public:
    bool Initialize(AVehicleRig* Vehicle,USceneCaptureComponent2D* Aim,ATrainingRange* Training,bool Control,FString& Error);
    bool Initialize(AVehicleRig* Vehicle,USceneCaptureComponent2D* Aim,ATrainingRange* Training,bool Control,const FRosBridgeOptions& Options,FString& Error);
    void Advance();
    bool AdvancePreLidar(double& OutSimTime, double& OutNow, bool& OutChassisPowerCut, double& OutSimDelta);
    void StepDedicatedLidarFrame(double SolverAt);
    void AdvancePostLidar(double SimTime, double Now, bool bChassisPowerCut);
    bool NeedsDedicatedLidarReplay() const;
    URosLidarComponent* GetLidar() const { return Lidar; }
    void ResetEpoch();
    void SetOperatorBrake(bool Brake);
    bool UpdateManualAim(bool bFirstPerson, bool bHeld, FVector& Direction);
    bool GetManualAimArmorPoint(FVector& OutWorldPointCm, FVector& OutArmorDir, double& OutDistanceCm) const;
    bool IsManualAimTracking() const { return bManualAim && bManualAimTracking; }
    bool UsesDecoupledManualAim() const { return bManualAim && !PlayerViewReadback.IsValid(); }
    bool SupportsOperatorGyro() const {return bOperatorGyroAvailable;}
    void SetOperatorGyro(double RateRadS);
    FString StatusText() const;
    bool HasClient() const { return Client!=nullptr; }
    void SetMapIdentity(const FString& Id,const FString& Source,bool Mesh,bool SavedScene=false);
    void SetReferee(ARMUCGameReferee* InReferee);
    virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
private:
    UPROPERTY() AVehicleRig* Rig=nullptr;
    UPROPERTY() ARMUCGameReferee* Referee=nullptr;
    UPROPERTY() USceneCaptureComponent2D* AimMount=nullptr;
    UPROPERTY() USceneCaptureComponent2D* Camera=nullptr;
    UPROPERTY() UTextureRenderTarget2D* Target=nullptr;
    UPROPERTY() URosAimController* AimController=nullptr;
    UPROPERTY() URosImuComponent* Imu=nullptr;
    UPROPERTY() URosLidarComponent* Lidar=nullptr;
    ISocketSubsystem* Sockets=nullptr;
    FSocket* Listener=nullptr;
    FSocket* Client=nullptr;
    FString RobotId,Session,CommandStatus=TEXT("waiting"),LastRejection;
    FString LastDisconnect;
    FString MapId,MapHash,MapKind;
    int64 SlowReaderDisconnects=0;
    bool bControl=false,bOperatorBrake=false,bMotorControl=false,bOperatorGyroAvailable=false;
    bool bMatchAutonomy=false;
    int64 MatchStanceSequence=-1;
    int64 MatchAmmoPurchaseSequence=-1;
    int64 MatchRuneRequestSequence=-1;
    double MatchOperatorGyroRateRadS=5.0;
    double OperatorGyroRateRadS=0.0;
    bool bNavigationFrameAvailable=false;
    double NavigationFrameYawRad=0.0;
    bool bStallProbe=false,bStallInjected=false,bProfileSensorTiming=false;
    double ProfileCameraWall=0,ProfileCameraStartSim=0;
    int64 ProfileCameraCount=0;
    int32 Port=9451,Width=1280,Height=720,SendOffset=0;
    int64 Epoch=0,TickIndex=0,AcceptedSeq=-1,RejectedCommands=0,Images=0;
    // Generic ROS retains 10Hz RGB; zero disables pixels while preserving TF/calibration.
    double CameraHz=10,HFovDegrees=60,CapturePhaseFraction=0.0,EpochSolverTime=0,LastCommandWall=-1,LastPollWall=0,LastStateWall=0,LastSendProgressWall=0,NextImageSim=0;
    bool bLightweightAimCamera=false;
    TArray<TSharedPtr<FJsonValue>> SensorMountSamples;
    int64 DroppedSensorMountSamples=0;
    TArray<uint8> Inbound,Outbound,OutboundLidar;
    struct FCameraReadback;
    class FPlayerViewReadback;
    TSharedPtr<FPlayerViewReadback, ESPMode::ThreadSafe> PlayerViewReadback;
    TArray<TSharedPtr<FCameraReadback,ESPMode::ThreadSafe>> CameraReadbacks,FreeCameraReadbacks;
    TSharedPtr<FCameraReadback,ESPMode::ThreadSafe> OutboundCameraFrame;
    int64 CameraConnection=0,CameraReadbackMisses=0;
    bool bFpvVideoCut=false;
    bool bManualAim = false;
    bool bFirstPersonCamera = false;
    bool bManualAimTracking = false;
    TOptional<double> ManualAimHeldSince;
    int64 ManualAimSequence = -1;
    int64 ManualTargetSequence = -1;
    double ManualAimStamp = -1., ManualAimReceivedAt = -1.;
    double ManualArmorReceivedAt = -1.;
    double ManualArmorDistanceCm = 0.;
    bool bManualArmorVisible = false;
    FVector ManualAimDirection = FVector::ZeroVector;
    FVector ManualArmorDirection = FVector::ZeroVector;
    TSharedPtr<FRMUCVisualRuneTracker> RuneVision;
    int32 LastRuneMode=0;
    bool bRuneAiming=false;
    double RuneNextObservation=0.;
    double LastRuneBlackoutTime=-1.;
    double NextRuneDiagnostic=0.;
    double LastSimTime=0,RealTimeFactor=0,RateWindowWall=0,RateWindowSim=0;
    double StallCommandFloor=-1.,LastGameTickGapMs=0.;
    int64 GameTickStalls=0;
    double SolverTime() const;
    void CloseSocket(FSocket*& Socket);
    void Disconnect(const FString& Reason);
    void Reject(const FString& Reason);
    bool ReadCommand(const TArray<uint8>& Line,double SimTime);
    void Receive(double SimTime);
    void SendPending();
    void ResetOutbound();
    void AdvanceCamera(double SimTime);
    void AdvanceVirtualRune(double SimTime);
    bool QueueState(double SimTime);
};
