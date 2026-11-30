#include "RosBridgeComponent.h"
#include "RMUCGameReferee.h"
#include "RMUCVisualRuneTracker.h"
#include "RMSimViewportClient.h"
#include "VehicleRig.h"
#include "RosAimController.h"
#include "RosImuComponent.h"
#include "RosLidarComponent.h"
#include "Misc/SecureHash.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Dom/JsonObject.h"
#include "HAL/PlatformTime.h"
#include "HAL/PlatformProcess.h"
#include "IPAddress.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Misc/App.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "PBDRigidsSolver.h"
#include "PhysicsEngine/PhysicsSettings.h"
#include "RenderingThread.h"
#include "RenderGraphUtils.h"
#include "RHIGPUReadback.h"
#include "SceneViewExtension.h"
#include "ScreenPass.h"
#include "UnrealClient.h"
#include "TextureResource.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "SocketSubsystem.h"
#include "Sockets.h"
#include <atomic>

namespace
{
constexpr double MaxInteger=9007199254740991.;
TArray<TSharedPtr<FJsonValue>> Array(const FVector& V)
{return {MakeShared<FJsonValueNumber>(V.X),MakeShared<FJsonValueNumber>(V.Y),MakeShared<FJsonValueNumber>(V.Z)};}
TSharedRef<FJsonObject> RosPose(const FTransform& Pose,bool Optical=false)
{
    const FVector P=Pose.GetLocation()/100;const FQuat U=Pose.GetRotation();
    FQuat Q(-U.X,U.Y,-U.Z,U.W);
    if(Optical)Q=Q*FQuat(-.5,.5,-.5,.5);
    Q.Normalize();auto J=MakeShared<FJsonObject>();J->SetArrayField(TEXT("position_m"),Array(FVector(P.X,-P.Y,P.Z)));
    J->SetArrayField(TEXT("rotation_xyzw"),{MakeShared<FJsonValueNumber>(Q.X),MakeShared<FJsonValueNumber>(Q.Y),MakeShared<FJsonValueNumber>(Q.Z),MakeShared<FJsonValueNumber>(Q.W)});return J;
}
bool Number(const TSharedPtr<FJsonObject>& J,const TCHAR* Key,double& Value,bool Integer=false)
{
    const auto* V=J->Values.Find(Key);
    if(!V||!V->IsValid()||(*V)->Type!=EJson::Number||!(*V)->TryGetNumber(Value)||!FMath::IsFinite(Value))return false;
    return !Integer||(Value>=0&&Value<=MaxInteger&&FMath::FloorToDouble(Value)==Value);
}
bool String(const TSharedPtr<FJsonObject>& J,const TCHAR* Key,FString& Value)
{
    const auto* V=J->Values.Find(Key);return V&&V->IsValid()&&(*V)->Type==EJson::String&&(*V)->TryGetString(Value);
}
bool FlatJson(const FString& Text,TSharedPtr<FJsonObject>& Result)
{
    auto Reader=TJsonReaderFactory<>::Create(Text);EJsonNotation Kind;int32 Depth=0,Roots=0;TSet<FString> Keys;
    while(Reader->ReadNext(Kind))
    {
        if(Kind==EJsonNotation::ObjectStart){if(++Depth!=1||++Roots!=1)return false;}
        else if(Kind==EJsonNotation::ObjectEnd){if(--Depth!=0)return false;}
        else if(Kind==EJsonNotation::String||Kind==EJsonNotation::Number)
        {const FString Key=Reader->GetIdentifier();if(Depth!=1||Keys.Contains(Key))return false;Keys.Add(Key);}
        else return false;
    }
    return Depth==0&&Roots==1&&(Keys.Num()==8||Keys.Num()==10||Keys.Num()==11||Keys.Num()==16||Keys.Num()==19)&&Reader->GetErrorMessage().IsEmpty()&&
        FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text),Result)&&Result.IsValid();
}
void LittleEndian(TArray<uint8>& Bytes,uint32 Value)
{for(int I=0;I<4;++I)Bytes.Add(uint8(Value>>(I*8)));}
}

struct URosBridgeComponent::FCameraReadback
{
    enum class EStatus { Waiting, Ready, Failed };
    std::atomic<EStatus> Status{EStatus::Waiting};
    std::atomic<bool> PollQueued{false};
    bool bWaitingForPlayerView = false; // Render-thread only.
    TUniquePtr<FRHIGPUTextureReadback> Copy;
    TArray<uint8> Rgb;
    FTransform OpticalMount;
    FTransform CameraAtCapture;
    bool bRuneLampsBlanked = false;
    FIntPoint Extent = FIntPoint::ZeroValue;
    double HorizontalFovDegrees = 0.;
    int64 Stamp=0,Connection=0;
};

class URosBridgeComponent::FPlayerViewReadback final : public FSceneViewExtensionBase
{
public:
    explicit FPlayerViewReadback(const FAutoRegister& AutoRegister) : FSceneViewExtensionBase(AutoRegister) {}

    void Submit(TSharedPtr<FCameraReadback, ESPMode::ThreadSafe> Frame, FViewport* Viewport, FIntPoint MaxExtent)
    {
        ENQUEUE_RENDER_COMMAND(RMSimRequestPlayerView)(
            [Self = StaticCastSharedRef<FPlayerViewReadback>(AsShared()), Frame, Viewport, MaxExtent](FRHICommandListImmediate&)
            {
                if (Self->Pending) Self->Pending->Status.store(FCameraReadback::EStatus::Failed);
                Frame->bWaitingForPlayerView = true;
                Self->Pending = Frame;
                Self->RenderTarget = Viewport;
                Self->Limit = MaxExtent;
            });
    }

    void PostRenderViewFamily_RenderThread(FRDGBuilder& Graph, FSceneViewFamily& Family) override
    {
        if (!Pending || Family.RenderTarget != RenderTarget || Family.Views.Num() != 1) return;
        auto Frame = MoveTemp(Pending);
        const FSceneView& View = *Family.Views[0];
        const FIntRect Rect = View.UnscaledViewRect;
        FRDGTextureRef Source = TryCreateViewFamilyTexture(Graph, Family);
        const double ProjectionX = View.ViewMatrices.GetViewToClip().M[0][0];
        if (!Source || Rect.Width() <= 0 || Rect.Height() <= 0 || ProjectionX <= 0. ||
            Rect.Min.X < 0 || Rect.Min.Y < 0 || Rect.Max.X > Source->Desc.Extent.X || Rect.Max.Y > Source->Desc.Extent.Y)
        {
            Frame->Status.store(FCameraReadback::EStatus::Failed);
            return;
        }
        const double Scale = FMath::Min3(1., double(Limit.X) / Rect.Width(), double(Limit.Y) / Rect.Height());
        Frame->Extent = FIntPoint(FMath::Max(1, FMath::RoundToInt(Rect.Width() * Scale)),
                                  FMath::Max(1, FMath::RoundToInt(Rect.Height() * Scale)));
        Frame->HorizontalFovDegrees = FMath::RadiansToDegrees(2. * FMath::Atan(1. / ProjectionX));
        // Resize the completed viewport image before readback, without rendering the world again.
        const auto Desc = FRDGTextureDesc::Create2D(Frame->Extent, PF_B8G8R8A8, FClearValueBinding::None,
            TexCreate_ShaderResource | TexCreate_RenderTargetable);
        FRDGTextureRef Image = Graph.CreateTexture(Desc, TEXT("RMSim.ManualAimImage"));
        AddDrawTexturePass(Graph, FScreenPassViewInfo(View),
            FScreenPassTexture(Source, Rect), FScreenPassTexture(Image));
        if (!Frame->Copy) Frame->Copy = MakeUnique<FRHIGPUTextureReadback>(TEXT("RMSimManualAimRGB"));
        AddEnqueueCopyPass(Graph, Frame->Copy.Get(), Image);
        Frame->bWaitingForPlayerView = false;
    }

private:
    TSharedPtr<FCameraReadback, ESPMode::ThreadSafe> Pending;
    const FRenderTarget* RenderTarget = nullptr;
    FIntPoint Limit = FIntPoint::ZeroValue;
};

double URosBridgeComponent::SolverTime() const
{
    return IsValid(Rig) ? Rig->GetSimulationTimeSeconds() : 0.;
}

bool URosBridgeComponent::Initialize(AVehicleRig* Vehicle,USceneCaptureComponent2D* Aim,ATrainingRange* Training,bool Control,FString& Error)
{
    return Initialize(Vehicle,Aim,Training,Control,FRosBridgeOptions{},Error);
}

bool URosBridgeComponent::Initialize(AVehicleRig* Vehicle,USceneCaptureComponent2D* Aim,ATrainingRange* Training,bool Control,const FRosBridgeOptions& Options,FString& Error)
{
    if(!Vehicle||!Vehicle->IsContactPhysics()||!Aim||UPhysicsSettings::Get()->bTickPhysicsAsync)
    {Error=TEXT("ROS bridge requires a physical rig and synchronous post-physics sampling");return false;}
    Rig=Vehicle;bControl=Control;RobotId=Rig->GetVehicleId();
    FParse::Value(FCommandLine::Get(),TEXT("RosRobotId="),RobotId);
    if(!Options.RobotIdOverride.IsEmpty())RobotId=Options.RobotIdOverride;
    bProfileSensorTiming=FParse::Param(FCommandLine::Get(),TEXT("ProfileSensorTiming"));
    bMotorControl=FParse::Param(FCommandLine::Get(),TEXT("RosMotorControl"));
    FString MatchRoster;
    const bool bMatchBridge=FParse::Value(FCommandLine::Get(),TEXT("MatchRoster="),MatchRoster);
    bMatchAutonomy=bControl&&!bMotorControl&&bMatchBridge&&
        FParse::Param(FCommandLine::Get(),TEXT("RmsimMatchAutonomy"));
    bOperatorGyroAvailable=bControl&&!bMotorControl&&Rig->HasSteeringModules()&&
        (bMatchAutonomy||FParse::Param(FCommandLine::Get(),TEXT("RosOperatorGyroControl")));
    bNavigationFrameAvailable=bControl&&!bMotorControl&&Rig->HasSteeringModules()&&
        (bOperatorGyroAvailable||bMatchBridge);
    if(bMotorControl)
    {
        double WheelNmPerAmp=.14,SteerNmPerAmp=.14;
        FParse::Value(FCommandLine::Get(),TEXT("LkWheelNmPerAmp="),WheelNmPerAmp);
        FParse::Value(FCommandLine::Get(),TEXT("LkSteerNmPerAmp="),SteerNmPerAmp);
        if(!bControl||!Rig->EnableMotorCurrentControl(WheelNmPerAmp,SteerNmPerAmp))
        {Error=TEXT("LK current control needs four steering modules and valid torque constants");return false;}
    }
#if WITH_DEV_AUTOMATION_TESTS
    bStallProbe=FParse::Param(FCommandLine::Get(),TEXT("RosBridgeStallProbe"));
#endif
    if(RobotId.IsEmpty()||RobotId.Len()>64||!FChar::IsAlpha(RobotId[0])){Error=TEXT("invalid ROS robot identifier");return false;}
    for(TCHAR C:RobotId)if(C>127||!(FChar::IsAlnum(C)||C=='_')){Error=TEXT("invalid ROS robot identifier");return false;}
    FParse::Value(FCommandLine::Get(),TEXT("RosPort="),Port);
    if(Options.PortOverride>=1024&&Options.PortOverride<=65535)Port=Options.PortOverride;
    FParse::Value(FCommandLine::Get(),TEXT("RosCameraWidth="),Width);FParse::Value(FCommandLine::Get(),TEXT("RosCameraHeight="),Height);
    FParse::Value(FCommandLine::Get(),TEXT("RosCameraHz="),CameraHz);FParse::Value(FCommandLine::Get(),TEXT("RosCameraHFov="),HFovDegrees);
    bManualAim = Options.bManualAim;
    const bool bManualAimPlayerView = Options.bManualAim && FParse::Param(FCommandLine::Get(), TEXT("RefereeManualAimInputProbe"));
    if (Options.bManualAim)
    {
        CameraHz = 15.;
        if (!bManualAimPlayerView) HFovDegrees = 70.;
    }
    CapturePhaseFraction=FMath::IsFinite(Options.CapturePhaseFraction)?FMath::Clamp(Options.CapturePhaseFraction,0.0,0.99):0.0;
    bLightweightAimCamera=Options.bLightweightAimCamera||bMatchBridge||FParse::Param(FCommandLine::Get(),TEXT("RosCameraLightweight"));
    if(FParse::Param(FCommandLine::Get(),TEXT("RosCameraFullRender")))bLightweightAimCamera=false;
    if (Options.bManualAim && !bManualAimPlayerView) bLightweightAimCamera = true;
    if(Port<1024||Port>65535||Width<16||Width>1920||Height<16||Height>1080||
        !FMath::IsFinite(CameraHz)||(CameraHz!=0&&(CameraHz<1||CameraHz>60))||!FMath::IsFinite(HFovDegrees)||HFovDegrees<5||HFovDegrees>150)
    {Error=TEXT("invalid ROS port or camera configuration");return false;}
    FString BindIp=TEXT("127.0.0.1");
    FParse::Value(FCommandLine::Get(),TEXT("RosBindAddress="),BindIp);
    if(!Options.BindAddress.IsEmpty())BindIp=Options.BindAddress;
    Sockets=ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
    Listener=Sockets->CreateSocket(NAME_Stream,TEXT("RMSim loopback listener"),false);
    bool Valid=false;auto Address=Sockets->CreateInternetAddr();Address->SetIp(*BindIp,Valid);Address->SetPort(Port);
    if(!Listener||!Valid||!Listener->SetNonBlocking(true)||!Listener->Bind(*Address)||!Listener->Listen(1))
    {Error=FString::Printf(TEXT("cannot bind exclusive ROS port %s:%d"),*BindIp,Port);CloseSocket(Listener);return false;}
    AimMount=Aim;
    if (bManualAimPlayerView && CameraHz > 0. && FApp::CanEverRender())
        PlayerViewReadback = FSceneViewExtensions::NewExtension<FPlayerViewReadback>();
    if(!bManualAimPlayerView&&CameraHz>0&&FApp::CanEverRender())
    {
        Camera=NewObject<USceneCaptureComponent2D>(Rig,*FString::Printf(TEXT("RosCamera_%d"),Port));Camera->SetupAttachment(Aim);
        Camera->SetRelativeTransform(FTransform::Identity);Camera->FOVAngle=HFovDegrees;Camera->CaptureSource=ESceneCaptureSource::SCS_FinalColorLDR;
        Camera->bCaptureEveryFrame=false;Camera->bCaptureOnMovement=false;Camera->bAlwaysPersistRenderingState=true;
        if(bLightweightAimCamera)
        {
            // Keep direct lighting + dynamic shadows (so the arena stays well-lit and realistic)
            // while stripping UE5 Lumen GI / Lumen Reflections and expensive viewport-only post-process passes.
            auto& Post=Camera->PostProcessSettings;
            Post.bOverride_DynamicGlobalIlluminationMethod=true;
            Post.DynamicGlobalIlluminationMethod=EDynamicGlobalIlluminationMethod::None;
            Post.bOverride_ReflectionMethod=true;
            Post.ReflectionMethod=EReflectionMethod::None;
            Camera->ShowFlags.SetLumenGlobalIllumination(false);
            Camera->ShowFlags.SetLumenReflections(false);
            Camera->ShowFlags.SetDynamicShadows(false);
            Camera->ShowFlags.SetVolumetricFog(false);
            Camera->ShowFlags.SetBloom(false);
            Camera->ShowFlags.SetMotionBlur(false);
            Camera->ShowFlags.SetAmbientOcclusion(false);
            Camera->ShowFlags.SetScreenSpaceReflections(false);
            Camera->ShowFlags.SetAntiAliasing(false);
            Camera->ShowFlags.SetTemporalAA(false);
            Camera->ShowFlags.SetContactShadows(false);
            Camera->ShowFlags.SetAtmosphere(false);
            Camera->ShowFlags.SetFog(false);
            Camera->MaxViewDistanceOverride = 3400.f; // 28x16m RMUC arena diagonal is ~32m; cull exterior beyond 34m.
            if (UWorld* World = GetWorld())
            {
                int32 HiddenVenueActors = 0;
                for (TActorIterator<AActor> It(World); It; ++It)
                {
                    if (It->ActorHasTag(TEXT("rmsim_campus_gym")))
                    {
                        Camera->HiddenActors.Add(*It);
                        ++HiddenVenueActors;
                    }
                }
                UE_LOG(LogRMSim, Display, TEXT("ROS_CAMERA_VENUE_CULL port=%d hidden_venue_actors=%d max_view_cm=%.0f"),
                    Port, HiddenVenueActors, Camera->MaxViewDistanceOverride);
            }
        }
        Target=NewObject<UTextureRenderTarget2D>(this);Target->RenderTargetFormat=RTF_RGBA8_SRGB;
        Target->InitAutoFormat(Width,Height);Target->UpdateResourceImmediate(true);Camera->TextureTarget=Target;
        Rig->AddInstanceComponent(Camera);Camera->RegisterComponent();
    }
    UE_LOG(LogRMSim,Display,TEXT("ROS_CAMERA_CAPTURE enabled=%d nominal_hz=%.3f width=%d height=%d lightweight=%d phase=%.2f player_view=%d manual_industrial=%d"),
        Camera!=nullptr||PlayerViewReadback.IsValid()?1:0,CameraHz,Width,Height,bLightweightAimCamera?1:0,CapturePhaseFraction,
        PlayerViewReadback.IsValid()?1:0,(bManualAim&&!PlayerViewReadback.IsValid())?1:0);
    AimController=NewObject<URosAimController>(GetOwner());GetOwner()->AddInstanceComponent(AimController);AimController->RegisterComponent();
    if(!AimController->Initialize(Rig,Aim,Training,!Options.bManualAim&&FParse::Param(FCommandLine::Get(),TEXT("RosAimControl")),Error))return false;
    AimController->SetReferee(Referee);
    FString RuneLibrary, RuneModel, RuneTracker, RuneRuntime;
    if (!Options.bManualAim && FParse::Value(FCommandLine::Get(), TEXT("RuneVisionLibrary="), RuneLibrary))
    {
        if (!bMatchBridge || !bControl || !Camera || !FParse::Param(FCommandLine::Get(), TEXT("RosAimControl")) ||
            !FParse::Value(FCommandLine::Get(), TEXT("RuneVisionModel="), RuneModel) ||
            !FParse::Value(FCommandLine::Get(), TEXT("RuneVisionTracker="), RuneTracker))
        {
            Error = TEXT("Rune vision requires a rendered RMUC match control seat and explicit model and tracker paths");
            return false;
        }
        RuneVision = MakeShared<FRMUCVisualRuneTracker>();
        FParse::Value(FCommandLine::Get(), TEXT("RuneVisionRuntime="), RuneRuntime);
        if (!RuneRuntime.IsEmpty()) FPlatformProcess::PushDllDirectory(*RuneRuntime);
        const bool bRuneReady = RuneVision->Initialize(RuneLibrary, RuneModel, RuneTracker, Error);
        if (!RuneRuntime.IsEmpty()) FPlatformProcess::PopDllDirectory(*RuneRuntime);
        if (!bRuneReady) return false;
        UE_LOG(LogRMSim, Display, TEXT("RMUC_RUNE_VISION_READY seat=%s"), *RobotId);
    }
    if(Options.bAllowImu&&FParse::Param(FCommandLine::Get(),TEXT("RosImu")))
    {
        FString Profile;
        if(!FParse::Value(FCommandLine::Get(),TEXT("ImuProfile="),Profile))
        {
            FString RigFile;
            if(!FParse::Value(FCommandLine::Get(),TEXT("MeshRigFile="),RigFile)){Error=TEXT("RosImu needs ImuProfile or a mesh-rig package");return false;}
            Profile=FPaths::Combine(FPaths::GetPath(RigFile),TEXT("sensors/imu.json"));
        }
        Imu=NewObject<URosImuComponent>(GetOwner());GetOwner()->AddInstanceComponent(Imu);Imu->RegisterComponent();
        if(!Imu->Initialize(Rig,Profile,Error))return false;
    }
    if(Options.bAllowLidar&&FParse::Param(FCommandLine::Get(),TEXT("RosLidar")))
    {
        FString Profile;
        if(!FParse::Value(FCommandLine::Get(),TEXT("LidarProfile="),Profile))
        {
            FString RigFile;
            if(!FParse::Value(FCommandLine::Get(),TEXT("MeshRigFile="),RigFile)){Error=TEXT("RosLidar needs LidarProfile or a mesh-rig package");return false;}
            Profile=FPaths::Combine(FPaths::GetPath(RigFile),TEXT("sensors/lidar.json"));
        }
        Lidar=NewObject<URosLidarComponent>(GetOwner());GetOwner()->AddInstanceComponent(Lidar);Lidar->RegisterComponent();
        if(!Lidar->Initialize(Rig,Profile,Error,Options.LidarRayScale))return false;
        if(Imu&&Imu->UsesId(Lidar->GetSensorId())){Error=TEXT("IMU and LiDAR sensor ids must be unique");return false;}
    }
    EpochSolverTime=SolverTime();LastPollWall=FPlatformTime::Seconds();
    NextImageSim=(CameraHz>0.0)?(CapturePhaseFraction/CameraHz):0.0;
    Rig->EnableExternalDriveLease(bControl);
    UE_LOG(LogRMSim,Display,TEXT("ROS_BRIDGE_READY loopback=%s:%d control=%d camera=%dx%d %.1fHz lightweight=%d phase=%.2f physics_clock=%s"),
        *BindIp,Port,bControl,Width,Height,CameraHz,bLightweightAimCamera?1:0,CapturePhaseFraction,Rig->GetPhysicsBackendName());
    return true;
}

void URosBridgeComponent::CloseSocket(FSocket*& Socket)
{if(Socket){Socket->Close();Sockets->DestroySocket(Socket);Socket=nullptr;}}

void URosBridgeComponent::Disconnect(const FString& Reason)
{
    ManualAimHeldSince.Reset();
    ManualAimSequence = -1;
    ManualTargetSequence = -1;
    ManualAimStamp = ManualAimReceivedAt = -1.;
    ManualArmorReceivedAt = -1.;
    ManualArmorDistanceCm = 0.;
    bManualArmorVisible = false;
    if (RuneVision) RuneVision->Reset();
    LastRuneMode = 0;
    bRuneAiming = false;
    RuneNextObservation = 0.;
    LastRuneBlackoutTime = -1.;
    NextRuneDiagnostic = 0.;
    if(Client){LastDisconnect=Reason;if(Reason==TEXT("slow_reader"))++SlowReaderDisconnects;
        UE_LOG(LogRMSim,Display,TEXT("ROS_BRIDGE_DISCONNECT reason=%s"),*Reason);}
    SensorMountSamples.Reset();
    ++CameraConnection;
    CloseSocket(Client);Inbound.Reset();ResetOutbound();LastCommandWall=-1;CommandStatus=Reason;
    if(AimController)AimController->Stop(Reason);
    if(Imu)Imu->DiscardPending();
    if(Lidar)Lidar->DiscardPending();
    if(bControl&&IsValid(Rig)){Rig->RenewExternalDriveLease(0);Rig->SetContactDrive(0,0,true);}
}

void URosBridgeComponent::Reject(const FString& Reason)
{
    ++RejectedCommands;LastRejection=Reason;CommandStatus=TEXT("rejected_")+Reason;LastCommandWall=-1;
    if(bControl){Rig->RenewExternalDriveLease(0);Rig->SetContactDrive(0,0,true);}
}

bool URosBridgeComponent::ReadCommand(const TArray<uint8>& Line,double SimTime)
{
    const FUTF8ToTCHAR Converted(reinterpret_cast<const ANSICHAR*>(Line.GetData()),Line.Num());
    const FString Text(Converted.Length(),Converted.Get());TSharedPtr<FJsonObject> J;
    if(!FlatJson(Text,J)){Reject(TEXT("malformed_json"));return false;}
    double Version,CommandEpoch,Sequence,Stamp;FString Kind,Identity,Frame;
    if(!Number(J,TEXT("v"),Version,true)||Version!=1||!String(J,TEXT("kind"),Kind)||
        !(((Kind==TEXT("command")||Kind==TEXT("operator_idle"))&&J->Values.Num()==10)||(Kind==TEXT("motor_current")&&J->Values.Num()==16)||
          (Kind==TEXT("aim")&&J->Values.Num()==19)||
          (Kind==TEXT("manual_target")&&J->Values.Num()==11)||
          ((Kind==TEXT("match_stance")||Kind==TEXT("match_ammo_purchase")||Kind==TEXT("match_rune_activate"))&&J->Values.Num()==8)||
          (Kind==TEXT("dart_cmd")&&J->Values.Num()>=7))||
        !String(J,TEXT("session"),Identity)||!Number(J,TEXT("epoch"),CommandEpoch,true)||!Number(J,TEXT("seq"),Sequence,true)||Sequence<1||
        !Number(J,TEXT("stamp_ns"),Stamp,true)||!String(J,TEXT("frame_id"),Frame))
    {Reject(TEXT("fields"));if(AimController)AimController->Reject(TEXT("fields"));return true;}
    if(Kind==TEXT("dart_cmd"))
    {
        if(IsValid(Referee))
        {
            const bool bCmdRed = bManualAim ? Referee->IsFriendlyRed() :
                (RobotId.Contains(TEXT("red")) ? true : (RobotId.Contains(TEXT("blue")) ? false : Referee->IsFriendlyRed()));
            Referee->ApplyExternalDartCommand(bCmdRed, J);
            CommandStatus=TEXT("dart_cmd");
        }
        return true;
    }
    if(Kind==TEXT("manual_target"))
    {
        if (bManualAim && Identity == Session && CommandEpoch == Epoch &&
            Frame == TEXT("rmsim_world") && Sequence > ManualTargetSequence)
        {
            ManualTargetSequence = int64(Sequence);
            double Visible = 0., ArmorYaw = 0., ArmorPitch = 0., ArmorDistM = 0.;
            if (Number(J, TEXT("visible"), Visible, true) && Visible > 0.5 &&
                Number(J, TEXT("armor_yaw"), ArmorYaw) && Number(J, TEXT("armor_pitch"), ArmorPitch) &&
                Number(J, TEXT("armor_dist_m"), ArmorDistM) &&
                FMath::Abs(ArmorYaw) <= PI && FMath::Abs(ArmorPitch) <= PI / 2. &&
                ArmorDistM >= 0.1 && ArmorDistM <= 60.0)
            {
                ManualArmorDirection = FVector(
                    FMath::Cos(ArmorPitch) * FMath::Cos(ArmorYaw),
                    -FMath::Cos(ArmorPitch) * FMath::Sin(ArmorYaw),
                    -FMath::Sin(ArmorPitch));
                ManualArmorDistanceCm = ArmorDistM * 100.0;
                bManualArmorVisible = true;
                ManualArmorReceivedAt = FPlatformTime::Seconds();
            }
            else
            {
                bManualArmorVisible = false;
                ManualArmorReceivedAt = -1.;
            }
        }
        return true;
    }
    if(Kind==TEXT("match_stance"))
    {
        FString Stance;
        const double Age=SimTime-Stamp/1.e9;
        if(bMatchAutonomy&&IsValid(Referee)&&Identity==Session&&CommandEpoch==Epoch&&
            Frame==RobotId+TEXT("/base_link")&&Sequence>MatchStanceSequence&&Age<=.2&&Age>=-.05&&
            String(J,TEXT("stance"),Stance)&&Referee->SetSimMatchStance(Rig,Stance))
            MatchStanceSequence=int64(Sequence);
        return true;
    }
    if(Kind==TEXT("match_ammo_purchase"))
    {
        double Mode;
        const double Age=SimTime-Stamp/1.e9;
        if(bMatchAutonomy&&IsValid(Referee)&&Identity==Session&&CommandEpoch==Epoch&&
            Frame==RobotId+TEXT("/base_link")&&Sequence>MatchAmmoPurchaseSequence&&Age<=.2&&Age>=-.05&&
            Number(J,TEXT("purchase_mode"),Mode,true)&&(Mode==1||Mode==2))
        {
            MatchAmmoPurchaseSequence=int64(Sequence);
            Referee->RequestSentryAmmoPurchase(Rig,Mode==2);
        }
        return true;
    }
    if(Kind==TEXT("match_rune_activate"))
    {
        double RequestValue;
        const double Age=SimTime-Stamp/1.e9;
        if(bMatchAutonomy&&IsValid(Referee)&&Identity==Session&&CommandEpoch==Epoch&&
            Frame==RobotId+TEXT("/base_link")&&Sequence>MatchRuneRequestSequence&&Age<=.2&&Age>=-.05&&
            Number(J,TEXT("rune_request"),RequestValue,true)&&RequestValue==1)
        {
            MatchRuneRequestSequence=int64(Sequence);
            const FString Result=Referee->RequestClientRune(Rig);
            UE_LOG(LogRMSim,Display,TEXT("RMUC_RUNE_BEHAVIOR_REQUEST seat=%s seq=%lld result=%s"),
                *RobotId,MatchRuneRequestSequence,*Result);
        }
        return true;
    }
    if(StallCommandFloor>=0. && Stamp*1.e-9<=StallCommandFloor)
    {
        Reject(TEXT("pre_stall_command"));
        if(Kind==TEXT("aim")&&AimController)AimController->Reject(TEXT("pre_stall_command"));
        return true;
    }
    if(Kind==TEXT("aim"))
    {
        if (bManualAim)
        {
            const double StampSeconds = Stamp * 1.e-9;
            if (!ManualAimHeldSince.IsSet() || Identity != Session || CommandEpoch != Epoch ||
                Frame != TEXT("rmsim_world") || Sequence <= ManualAimSequence ||
                StampSeconds < ManualAimHeldSince.GetValue() || SimTime - StampSeconds > .35 ||
                StampSeconds - SimTime > .05)
                return true;
            ManualAimSequence = int64(Sequence);
            double YawType, PitchType, Yaw, Pitch;
            if (!Number(J,TEXT("yaw_type"),YawType,true) || !Number(J,TEXT("pitch_type"),PitchType,true) ||
                YawType != 1 || PitchType != 1 || !Number(J,TEXT("yaw"),Yaw) ||
                !Number(J,TEXT("pitch"),Pitch) || FMath::Abs(Yaw) > PI || FMath::Abs(Pitch) > PI / 2.)
            {
                ManualAimStamp = ManualAimReceivedAt = -1.;
                return true;
            }
            // Consume only the look direction. The referee still receives the trigger from the player.
            ManualAimDirection = FVector(FMath::Cos(Pitch) * FMath::Cos(Yaw),
                -FMath::Cos(Pitch) * FMath::Sin(Yaw), -FMath::Sin(Pitch));
            ManualAimStamp = StampSeconds;
            ManualAimReceivedAt = FPlatformTime::Seconds();
            return true;
        }
        if(Identity!=Session||CommandEpoch!=Epoch){AimController->Reject(TEXT("session_epoch"));return true;}
        if(Frame!=TEXT("rmsim_world")&&Frame!=RobotId+TEXT("/base_link")){AimController->Reject(TEXT("frame"));return true;}
        const double Age=SimTime-Stamp/1.e9;
        if(Age>.2||Age<-.05){AimController->Reject(TEXT("timestamp"));return true;}
        if (!bRuneAiming) AimController->Accept(J,int64(Sequence),SimTime);
        return true;
    }
    if(Identity!=Session||CommandEpoch!=Epoch){Reject(TEXT("session_epoch"));return true;}
    const bool NavigationFrame=bNavigationFrameAvailable&&Kind==TEXT("command")&&
        Frame==RobotId+TEXT("/odom");
    if(Frame!=RobotId+TEXT("/base_link")&&!NavigationFrame){Reject(TEXT("frame"));return true;}
    if(Sequence<=AcceptedSeq){Reject(TEXT("sequence"));return true;}
    const double Age=SimTime-Stamp/1.e9;
    if(Age>.25||Age<-.05){Reject(TEXT("timestamp"));return true;}
    if(!bControl){Reject(TEXT("manual_mode"));return true;}
    if(bOperatorBrake){Reject(TEXT("operator_brake"));return true;}
    if((Kind==TEXT("motor_current"))!=bMotorControl){Reject(TEXT("control_mode"));return true;}
    if(IsValid(Referee)&&!Referee->IsChassisPoweredFor(Rig))
    {Reject(TEXT("referee_chassis_power_cut"));return true;}
    if(bMotorControl)
    {
        double Brake;
        if(!Number(J,TEXT("brake"),Brake,true)||Brake>1){Reject(TEXT("motor_brake"));return true;}
        TArray<double> Steer,Wheel;
        for(int I=0;I<4;++I)
        {
            double S,W;
            if(!Number(J,*FString::Printf(TEXT("steer%d"),I),S)||!Number(J,*FString::Printf(TEXT("wheel%d"),I),W)||
                FMath::Abs(S)>2000||FMath::Abs(W)>2000||S!=FMath::RoundToDouble(S)||W!=FMath::RoundToDouble(W))
            {Reject(TEXT("motor_limits"));return true;}
            Steer.Add(S);Wheel.Add(W);
        }
        if(Brake>0)Rig->SetContactDrive(0,0,true);
        else if(!Rig->SetMotorCurrentCommands(Steer,Wheel)){Reject(TEXT("motor_backend"));return true;}
    }
    else
    {
        double Vx,Vy,Wz;
        if(!Number(J,TEXT("vx"),Vx)||!Number(J,TEXT("vy"),Vy)||!Number(J,TEXT("wz"),Wz)){Reject(TEXT("fields"));return true;}
        const double MaxSpeed=Rig->GetDriveParameter(TEXT("MaxForwardSpeedMps"));
        // Coordinate rotations can overshoot a saturated float velocity by a few ULPs.
        constexpr double LimitTolerance=1.e-6;
        if(FMath::Abs(Vx)>MaxSpeed+LimitTolerance||FMath::Abs(Vy)>MaxSpeed+LimitTolerance||FVector2D(Vx,Vy).Size()>MaxSpeed+LimitTolerance||FMath::Abs(Wz)>Rig->GetDriveParameter(TEXT("GyroMaxRadS"))+LimitTolerance)
        {Reject(TEXT("limits"));return true;}
        // Nav2 supplies the target; the shared vehicle profile shapes the wheel command.
        // A deliberate zero and command expiry retain the physical safety brake.
        const bool StopRequested=FMath::Abs(Vx)<1.e-4&&FMath::Abs(Vy)<1.e-4&&FMath::Abs(Wz)<1.e-4;
        const bool OperatorIdle=Kind==TEXT("operator_idle");
        if(OperatorIdle&&(!StopRequested||!bOperatorGyroAvailable))
        {Reject(TEXT("operator_idle"));return true;}
        const double GyroMax=Rig->GetDriveParameter(TEXT("GyroMaxRadS"));
        const bool bExplicitTacticalSpin=bMatchAutonomy&&bOperatorGyroAvailable&&!OperatorIdle&&FMath::Abs(Wz)>=1.e-4;
        const bool OperatorGyro=bOperatorGyroAvailable&&(bExplicitTacticalSpin||((!StopRequested||OperatorIdle)&&OperatorGyroRateRadS>0.0));
        const double OrdinaryYawLimit=Rig->GetDriveParameter(TEXT("ManualYawRateRadS"));
        double YawTarget=bExplicitTacticalSpin
            ? FMath::Clamp(Wz,-GyroMax,GyroMax)
            : (OperatorGyro?OperatorGyroRateRadS:FMath::Clamp(Wz,-OrdinaryYawLimit,OrdinaryYawLimit));
        const bool BrakeTarget=StopRequested&&!OperatorGyro;
        FVector2D Translation(Vx,Vy);
        if(NavigationFrame)
        {
            // The odometry origin is calibrated at the stationary start of this
            // sensor session. Rotate its fixed velocity axes into the actuator frame.
            const double Delta=NavigationFrameYawRad+FMath::DegreesToRadians(Rig->GetActorRotation().Yaw);
            const double C=FMath::Cos(Delta),S=FMath::Sin(Delta);
            Translation=FVector2D(C*Vx-S*Vy,S*Vx+C*Vy);
        }
        if(bMatchAutonomy&&!BrakeTarget&&IsValid(Referee))
        {
            double PowerLimitW=100.0,BufferJ=60.0,MeasuredPowerW=0.0;
            if(Referee->GetChassisPowerBudgetFor(Rig,PowerLimitW,BufferJ,MeasuredPowerW))
            {
                ApplyRMUCChassisPowerGovernor(Translation.X,Translation.Y,YawTarget,PowerLimitW,BufferJ,MeasuredPowerW);
            }
        }
        if(!Rig->SetExternalVelocityTarget(Translation,YawTarget,BrakeTarget,OperatorGyro||NavigationFrame))
        {Reject(TEXT("drive_backend"));return true;}
    }
    AcceptedSeq=int64(Sequence);LastCommandWall=FPlatformTime::Seconds();CommandStatus=TEXT("active");
    Rig->RenewExternalDriveLease(.25);return true;
}

void URosBridgeComponent::Receive(double SimTime)
{
    int32 Lines=0;
    for(int32 Chunk=0;Client&&Chunk<16&&Lines<64;++Chunk)
    {
        int32 Newline;
        while(Client&&Inbound.Find(uint8('\n'),Newline))
        {
            if(Newline>4096){Reject(TEXT("oversized"));Disconnect(TEXT("oversized"));return;}
            TArray<uint8> Line;Line.Append(Inbound.GetData(),Newline);Inbound.RemoveAt(0,Newline+1,EAllowShrinking::No);
            if(!ReadCommand(Line,SimTime)){Disconnect(TEXT("malformed_json"));return;}
            if(++Lines>=64)break;
        }
        if(Inbound.Num()>4096){Reject(TEXT("oversized"));Disconnect(TEXT("oversized"));return;}
        if(Lines>=64)break;
        uint8 Buffer[4096];int32 Count=0;
        if(!Client->Recv(Buffer,sizeof(Buffer),Count))
        {
            // UE's stream wrapper returns true/zero for EWOULDBLOCK and false
            // for EOF or an unrecoverable error; do not reuse a stale last-error code.
            Disconnect(TEXT("disconnected"));return;
        }
        if(Count==0)break;
        Inbound.Append(Buffer,Count);
    }
}

void URosBridgeComponent::ResetOutbound()
{
    Outbound.Reset();
    OutboundLidar.Reset();
    SendOffset=0;
    if(OutboundCameraFrame)FreeCameraReadbacks.Add(MoveTemp(OutboundCameraFrame));
}

void URosBridgeComponent::SendPending()
{
    if(!Client||Outbound.IsEmpty())return;
    const TConstArrayView<uint8> CameraBytes=OutboundCameraFrame
        ? TConstArrayView<uint8>(OutboundCameraFrame->Rgb) : TConstArrayView<uint8>{};
    const TConstArrayView<uint8> Parts[]={TConstArrayView<uint8>(Outbound),CameraBytes,TConstArrayView<uint8>(OutboundLidar)};
    int32 Budget=4*1024*1024;
    int32 PartStart=0;
    for(const auto Part:Parts)
    {
        const int32 PartEnd=PartStart+Part.Num();
        while(SendOffset<PartEnd&&Budget>0)
        {
            int32 Sent=0;
            if(!Client->Send(Part.GetData()+(SendOffset-PartStart),FMath::Min(PartEnd-SendOffset,Budget),Sent))
            {
                if(Sockets->GetLastErrorCode()==SE_EWOULDBLOCK)break;
                Disconnect(TEXT("socket_write_error"));return;
            }
            if(Sent<=0)break;
            SendOffset+=Sent;Budget-=Sent;LastSendProgressWall=FPlatformTime::Seconds();
        }
        if(SendOffset<PartEnd)break;
        PartStart=PartEnd;
    }
    if(SendOffset==Outbound.Num()+CameraBytes.Num()+OutboundLidar.Num())ResetOutbound();
    else if(FPlatformTime::Seconds()-LastSendProgressWall>1)Disconnect(TEXT("slow_reader"));
}

void URosBridgeComponent::AdvanceCamera(double SimTime)
{
    if(CameraHz<=0||((!Camera||!Target)&&!PlayerViewReadback)||!FApp::CanEverRender())return;
    const FIntPoint Extent(Width,Height);
    for(const auto& Readback:CameraReadbacks)
    {
        if(Readback->PollQueued.load()||Readback->Status.load()!=FCameraReadback::EStatus::Waiting)continue;
        Readback->PollQueued.store(true);
        ENQUEUE_RENDER_COMMAND(RMSimPollCamera)([Readback](FRHICommandListImmediate&)
        {
            auto Status=Readback->Status.load();
            if(Status==FCameraReadback::EStatus::Waiting&&!Readback->bWaitingForPlayerView&&Readback->Copy&&Readback->Copy->IsReady())
            {
                const FIntPoint CapturedExtent = Readback->Extent;
                int32 Pitch=0,Rows=0;
                const auto* Source=static_cast<const FColor*>(Readback->Copy->Lock(Pitch,&Rows));
                Status=FCameraReadback::EStatus::Failed;
                if(Source&&Pitch>=CapturedExtent.X&&Rows>=CapturedExtent.Y)
                {
                    // Pack the wire format while the pitched GPU readback is locked.
                    Readback->Rgb.SetNumUninitialized(CapturedExtent.X * CapturedExtent.Y * 3);
                    uint8* Destination = Readback->Rgb.GetData();
                    for (int32 Y = 0; Y < CapturedExtent.Y; ++Y)
                    {
                        const FColor* Row = Source + Y * Pitch;
                        for (int32 X = 0; X < CapturedExtent.X; ++X)
                        {
                            *Destination++ = Row[X].R;
                            *Destination++ = Row[X].G;
                            *Destination++ = Row[X].B;
                        }
                    }
                    Status=FCameraReadback::EStatus::Ready;
                }
                if(Source)Readback->Copy->Unlock();
            }
            Readback->Status.store(Status);
            Readback->PollQueued.store(false);
        });
    }
    while(!CameraReadbacks.IsEmpty())
    {
        const auto& First=CameraReadbacks[0];
        if(First->PollQueued.load()||First->Status.load()==FCameraReadback::EStatus::Waiting)break;
        if(First->Connection==CameraConnection&&First->Status.load()==FCameraReadback::EStatus::Ready)break;
        if(First->Connection==CameraConnection)++CameraReadbackMisses;
        FreeCameraReadbacks.Add(First);
        CameraReadbacks.RemoveAt(0);
    }
    if(!Client||bFpvVideoCut||SimTime+1.e-8<NextImageSim)return;
    FViewport* PlayerViewport = PlayerViewReadback && bFirstPersonCamera && GEngine && GEngine->GameViewport
        ? GEngine->GameViewport->Viewport : nullptr;
    if (PlayerViewReadback && !PlayerViewport)
    {
        NextImageSim = SimTime;
        return;
    }
    const double EffectiveCameraHz = (RuneVision && LastRuneMode > 0) ? FMath::Max(CameraHz, 30.0) : CameraHz;
    const int64 Due=1+FMath::FloorToInt64(FMath::Max(0.,SimTime-NextImageSim)*EffectiveCameraHz);
    NextImageSim+=double(Due)/EffectiveCameraHz;
    CameraReadbackMisses+=Due-1;
    constexpr int32 MaxInFlight=3;
    if(CameraReadbacks.Num()>=MaxInFlight){++CameraReadbackMisses;return;}

    const double Start=bProfileSensorTiming?FPlatformTime::Seconds():0.;
    auto Readback=FreeCameraReadbacks.IsEmpty()?MakeShared<FCameraReadback,ESPMode::ThreadSafe>():FreeCameraReadbacks.Pop(EAllowShrinking::No);
    Readback->Stamp=FMath::RoundToInt64(SimTime*1.e9);
    Readback->Connection=CameraConnection;
    if (PlayerViewReadback)
    {
        Readback->OpticalMount = AimMount->GetComponentTransform().GetRelativeTransform(Rig->GetActorTransform());
        Readback->Status.store(FCameraReadback::EStatus::Waiting);
        PlayerViewReadback->Submit(Readback, PlayerViewport, Extent);
        CameraReadbacks.Add(MoveTemp(Readback));
        return;
    }
    Readback->Extent = Extent;
    Readback->HorizontalFovDegrees = HFovDegrees;
    Readback->OpticalMount=Camera->GetComponentTransform().GetRelativeTransform(Rig->GetActorTransform());
    if (RuneVision)
    {
        Readback->CameraAtCapture = Camera->GetComponentTransform();
        Readback->bRuneLampsBlanked = false;
        bool bRed = false;
        if (IsValid(Referee)) Referee->GetVisualRuneMode(Rig, bRed, &Readback->bRuneLampsBlanked);
    }
    Readback->Status.store(FCameraReadback::EStatus::Waiting);
    FTextureRenderTargetResource* Resource=Target->GameThread_GetRenderTargetResource();
    Camera->CaptureScene();
    // Observe the same render command order as the scene capture. The staging fence is polled in later frames.
    ENQUEUE_RENDER_COMMAND(RMSimCopyCamera)([Readback,Resource](FRHICommandListImmediate& Commands)
    {
        FRHITexture* Texture=Resource->GetRenderTargetTexture().GetReference();
        if(!Texture||Texture->GetFormat()!=PF_B8G8R8A8)
        {
            Readback->Status.store(FCameraReadback::EStatus::Failed);
            return;
        }
        if(!Readback->Copy)Readback->Copy=MakeUnique<FRHIGPUTextureReadback>(TEXT("RMSimCameraRGB"));
        Readback->Copy->EnqueueCopy(Commands,Texture);
    });
    CameraReadbacks.Add(MoveTemp(Readback));
    if(bProfileSensorTiming)
    {
        ProfileCameraWall+=FPlatformTime::Seconds()-Start;++ProfileCameraCount;
        if(SimTime-ProfileCameraStartSim>=5.0)
        {
            UE_LOG(LogRMSim,Display,TEXT("RMSIM_CAMERA_TIMING samples=%lld submit_wall_total_ms=%.3f submit_mean_ms=%.3f sim_elapsed=%.3f missed_total=%lld"),
                ProfileCameraCount,ProfileCameraWall*1000,1000*ProfileCameraWall/FMath::Max(1.,double(ProfileCameraCount)),SimTime-ProfileCameraStartSim,CameraReadbackMisses);
            ProfileCameraWall=0;ProfileCameraCount=0;ProfileCameraStartSim=SimTime;
        }
    }
}

bool URosBridgeComponent::QueueState(double SimTime)
{
    const int64 Stamp=FMath::RoundToInt64(SimTime*1.e9);if(Stamp<0||Stamp>MaxInteger)return false;
    const auto Pose=RosPose(Rig->GetActorTransform());
    TSharedPtr<FCameraReadback,ESPMode::ThreadSafe> Frame;
    if(!bFpvVideoCut&&!CameraReadbacks.IsEmpty())
    {
        const auto& First=CameraReadbacks[0];
        if(!First->PollQueued.load()&&First->Status.load()==FCameraReadback::EStatus::Ready&&First->Connection==CameraConnection)
        {
            Frame=First;
            CameraReadbacks.RemoveAt(0);
            ++Images;
            bool bRed = false;
            const int32 Mode = RuneVision && IsValid(Referee) ? Referee->GetVisualRuneMode(Rig, bRed) : 0;
            if (Mode > 0 && !bOperatorBrake)
            {
                if (Frame->bRuneLampsBlanked)
                {
                    if (FParse::Param(FCommandLine::Get(), TEXT("RefereeProjectileTrace")))
                        UE_LOG(LogRMSim, Display, TEXT("RMUC_RUNE_CAPTURE_SKIPPED stamp=%.3f mode=%d reason=referee_blackout"),
                            Frame->Stamp * 1.e-9, Mode);
                }
                else
                {
                    // Rule-mandated blank frames are absent observations. Camera pose is
                    // sampled at capture, independent of the referee's target geometry.
                    const FTransform ObservationFrame(FRotator(0., bRed ? -135. : 45., 0.));
                    RuneVision->Submit(Frame->Rgb, FIntPoint(Width, Height), HFovDegrees,
                        Frame->CameraAtCapture.GetRelativeTransform(ObservationFrame), Mode, bRed, Frame->Stamp * 1.e-9);
                }
            }
        }
    }
    const USceneCaptureComponent2D* ActiveMount=Camera?Camera:AimMount;
    const auto Local=RosPose(Frame?Frame->OpticalMount:(ActiveMount?ActiveMount->GetComponentTransform().GetRelativeTransform(Rig->GetActorTransform()):FTransform::Identity),true);
    auto State=MakeShared<FJsonObject>();State->SetNumberField(TEXT("v"),Lidar?2:1);State->SetStringField(TEXT("kind"),TEXT("state"));
    State->SetStringField(TEXT("session"),Session);State->SetStringField(TEXT("robot_id"),RobotId);
    State->SetNumberField(TEXT("epoch"),Epoch);State->SetNumberField(TEXT("tick"),TickIndex);State->SetNumberField(TEXT("sim_time_ns"),double(Stamp));
    State->SetObjectField(TEXT("pose"),Pose);
    auto Map=MakeShared<FJsonObject>();Map->SetStringField(TEXT("id"),MapId);Map->SetStringField(TEXT("source_md5"),MapHash);Map->SetStringField(TEXT("kind"),MapKind);State->SetObjectField(TEXT("map"),Map);
    auto Sensor=MakeShared<FJsonObject>();
    Sensor->SetNumberField(TEXT("width"),Frame?Frame->Extent.X:Width);
    Sensor->SetNumberField(TEXT("height"),Frame?Frame->Extent.Y:Height);
    Sensor->SetNumberField(TEXT("hfov_rad"),FMath::DegreesToRadians(Frame?Frame->HorizontalFovDegrees:HFovDegrees));
    Sensor->SetNumberField(TEXT("stamp_ns"),double(Frame?Frame->Stamp:Stamp));
    Sensor->SetNumberField(TEXT("missed_captures"),CameraReadbackMisses);
    Sensor->SetNumberField(TEXT("nominal_hz"),CameraHz);
    Sensor->SetBoolField(TEXT("capture_enabled"),!bFpvVideoCut&&(Camera!=nullptr||(PlayerViewReadback&&bFirstPersonCamera))&&CameraHz>0&&FApp::CanEverRender());
    if(const auto* Observer=Camera?Cast<USceneCaptureComponent2D>(Camera->GetAttachParent()):AimMount)
        Sensor->SetNumberField(TEXT("observer_hfov_rad"),FMath::DegreesToRadians(double(Observer->FOVAngle)));
    Sensor->SetStringField(TEXT("frame_id"),RobotId+TEXT("/aim_camera_optical_frame"));Sensor->SetObjectField(TEXT("pose_in_base"),Local);State->SetObjectField(TEXT("camera"),Sensor);
    auto Command=MakeShared<FJsonObject>();Command->SetNumberField(TEXT("accepted_seq"),double(AcceptedSeq));Command->SetStringField(TEXT("status"),CommandStatus);
    Command->SetNumberField(TEXT("age_s"),LastCommandWall<0?-1:FPlatformTime::Seconds()-LastCommandWall);
    Command->SetNumberField(TEXT("rejected_count"),RejectedCommands);Command->SetStringField(TEXT("last_rejection"),LastRejection);
    State->SetObjectField(TEXT("command"),Command);State->SetNumberField(TEXT("captured_images"),Images);
    auto Drive=Rig->GetVelocityCommandState();
    Drive->SetBoolField(TEXT("operator_gyro_available"),bOperatorGyroAvailable);
    Drive->SetBoolField(TEXT("match_autonomy"),bMatchAutonomy);
    Drive->SetBoolField(TEXT("navigation_frame_available"),bNavigationFrameAvailable);
    Drive->SetNumberField(TEXT("operator_gyro_setpoint_rad_s"),OperatorGyroRateRadS);
    Drive->SetNumberField(TEXT("measured_yaw_rad_s"),Rig->GetMeasuredYawRate());
    State->SetObjectField(TEXT("drive"),Drive);
    if(const auto* Viewport=Cast<URMSimViewportClient>(GetWorld()->GetGameViewport()))
        State->SetObjectField(TEXT("rendering"),Viewport->RenderState());
    if(AimController)
    {
        auto AimState = AimController->State(Stamp);
        if (bManualAim)
        {
            AimState->SetBoolField(TEXT("manual_assist"), true);
            AimState->SetBoolField(TEXT("manual_assist_requested"), ManualAimHeldSince.IsSet());
            AimState->SetBoolField(TEXT("manual_assist_tracking"), bManualAimTracking);
        }
        State->SetObjectField(TEXT("aim"),AimState);
        State->SetObjectField(TEXT("training_evaluation"),AimController->Evaluation());
    }
    if(IsValid(Referee))
    {
        auto RefState=Referee->StateFor(Rig);
        RefState->SetBoolField(TEXT("rune_vision_ready"),RuneVision.IsValid());
        State->SetObjectField(TEXT("referee"),RefState);
        const bool bTeamRed = bManualAim ? Referee->IsFriendlyRed() :
            (RobotId.Contains(TEXT("red")) ? true : (RobotId.Contains(TEXT("blue")) ? false : Referee->IsFriendlyRed()));
        State->SetObjectField(TEXT("dart"),Referee->GetDartTelemetryJson(bTeamRed));
    }
    if(bMotorControl)State->SetObjectField(TEXT("motors"),Rig->GetMotorFeedback());
    if(!SensorMountSamples.IsEmpty()){State->SetArrayField(TEXT("sensor_mounts"),SensorMountSamples);State->SetNumberField(TEXT("dropped_sensor_mounts"),DroppedSensorMountSamples);SensorMountSamples.Reset();}
    if(Imu)State->SetObjectField(TEXT("imu"),Imu->TakeState());
    TArray<uint8> LidarBytes;const int32 CameraBytes=Frame?Frame->Rgb.Num():0;
    if(Lidar)
    {State->SetNumberField(TEXT("camera_bytes"),CameraBytes);State->SetObjectField(TEXT("lidar"),Lidar->TakeState(LidarBytes,CameraBytes));}
    if(CameraBytes+LidarBytes.Num()>16*1024*1024)return false;
    State->SetNumberField(TEXT("game_tick_stalls"),double(GameTickStalls));
    State->SetNumberField(TEXT("last_game_tick_gap_ms"),LastGameTickGapMs);
    if(Rig->IsMujocoPhysics())State->SetNumberField(TEXT("mujoco_warning_count"),Rig->GetMujocoWarningCount());
    State->SetStringField(TEXT("last_disconnect"),LastDisconnect);State->SetNumberField(TEXT("slow_reader_disconnects"),SlowReaderDisconnects);
    State->SetBoolField(TEXT("development_stall_injected"),bStallInjected);
    const double DedicatedPeriod=Rig->GetDedicatedMujocoPeriod();
    State->SetStringField(TEXT("clock_source"),DedicatedPeriod>0?TEXT("dedicated_MuJoCo_snapshot"):
        Rig->IsMujocoPhysics()?TEXT("synchronous_MuJoCo_solver"):TEXT("synchronous_Chaos_solver"));
    State->SetStringField(TEXT("physics_backend"),Rig->GetPhysicsBackendName());
    State->SetNumberField(TEXT("dynamics_step_s"),Rig->GetDynamicsStepSeconds());
    State->SetNumberField(TEXT("simulation_rate"),RealTimeFactor);
    const double EngineStep=FApp::UseFixedTimeStep()?FApp::GetFixedDeltaTime():0;
    State->SetNumberField(TEXT("fixed_step_s"),DedicatedPeriod>0?DedicatedPeriod:EngineStep);
    State->SetNumberField(TEXT("engine_fixed_step_s"),EngineStep);
    FString Json;
    TArray<uint8> Utf8Bytes;
    auto SerializeUtf8 = [&]()
    {
        Json.Reset();
        FJsonSerializer::Serialize(State, TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Json));
        const FTCHARToUTF8 Conv(*Json);
        Utf8Bytes.SetNumUninitialized(Conv.Length());
        if (Conv.Length() > 0) FMemory::Memcpy(Utf8Bytes.GetData(), Conv.Get(), Conv.Length());
    };
    SerializeUtf8();
    if(Utf8Bytes.Num()>65536)
    {
        // Under heavy CPU hitching, accumulated mount/IMU history can push one state packet over
        // the 64 KB wire ceiling. Trim oldest samples in this packet instead of disconnecting Nav2.
        const int32 OriginalBytes = Utf8Bytes.Num();
        const TArray<TSharedPtr<FJsonValue>>* Mounts = nullptr;
        if (State->TryGetArrayField(TEXT("sensor_mounts"), Mounts) && Mounts->Num() > 4)
        {
            const int32 DropCount = Mounts->Num() - 4;
            TArray<TSharedPtr<FJsonValue>> Trimmed;
            Trimmed.Append(Mounts->GetData() + DropCount, 4);
            DroppedSensorMountSamples += DropCount;
            State->SetArrayField(TEXT("sensor_mounts"), Trimmed);
            State->SetNumberField(TEXT("dropped_sensor_mounts"), DroppedSensorMountSamples);
            SerializeUtf8();
        }
        const TSharedPtr<FJsonObject>* ImuObj = nullptr;
        const TArray<TSharedPtr<FJsonValue>>* ImuSamples = nullptr;
        if (Utf8Bytes.Num() > 65536 && State->TryGetObjectField(TEXT("imu"), ImuObj) &&
            (*ImuObj)->TryGetArrayField(TEXT("samples"), ImuSamples) && ImuSamples->Num() > 16)
        {
            const int32 DropCount = ImuSamples->Num() - 16;
            TArray<TSharedPtr<FJsonValue>> Trimmed;
            Trimmed.Append(ImuSamples->GetData() + DropCount, 16);
            (*ImuObj)->SetArrayField(TEXT("samples"), Trimmed);
            SerializeUtf8();
        }
        UE_LOG(LogRMSim, Warning, TEXT("ROS_BRIDGE_STATE_TRIMMED port=%d original_bytes=%d final_bytes=%d"),
            Port, OriginalBytes, Utf8Bytes.Num());
        if (Utf8Bytes.Num() > 65536) return false;
    }
    // The readback slot stays owned by this packet until its final byte is sent.
    OutboundCameraFrame=MoveTemp(Frame);
    OutboundLidar=MoveTemp(LidarBytes);
    LittleEndian(Outbound,Utf8Bytes.Num());LittleEndian(Outbound,CameraBytes+OutboundLidar.Num());
    Outbound.Append(Utf8Bytes);
    LastSendProgressWall=FPlatformTime::Seconds();return true;
}

bool URosBridgeComponent::NeedsDedicatedLidarReplay() const
{
    return Lidar != nullptr && IsValid(Rig) && Rig->GetDedicatedMujocoPeriod() > 0.;
}

void URosBridgeComponent::AdvanceVirtualRune(double SimTime)
{
    if (!RuneVision) return;
    bool bRed = false;
    bool bLampsBlanked = false;
    const int32 Mode = Client && !bFpvVideoCut && !bOperatorBrake && IsValid(Referee)
        ? Referee->GetVisualRuneMode(Rig, bRed, &bLampsBlanked) : 0;
    if (Mode != LastRuneMode)
    {
        LastRuneMode = Mode;
        RuneVision->Reset();
        RuneNextObservation = 0.;
        LastRuneBlackoutTime = -1.;
        if (Mode > 0) NextImageSim = FMath::Min(NextImageSim, SimTime);
        UE_LOG(LogRMSim, Display, TEXT("RMUC_RUNE_VISION_MODE seat=%s mode=%d"), *RobotId, Mode);
    }
    if (bLampsBlanked) LastRuneBlackoutTime = SimTime;
    const auto* Obs = Mode && !bLampsBlanked ? RuneVision->Latest(SimTime, Mode) : nullptr;
    const bool bPredatesBlackout = Obs && Obs->Stamp <= LastRuneBlackoutTime;
    const bool bHadAim = bRuneAiming;
    bRuneAiming = Obs && !bPredatesBlackout && Obs->bHasPrediction;
    if (!bRuneAiming)
    {
        if (bHadAim)
        {
            if (FParse::Param(FCommandLine::Get(), TEXT("RefereeProjectileTrace")))
                UE_LOG(LogRMSim, Display, TEXT("RMUC_RUNE_VISION_LOST t=%.3f mode=%d reason=%s"), SimTime, Mode,
                    Mode == 0 ? TEXT("mode_ended") : (bLampsBlanked || bPredatesBlackout ? TEXT("referee_blackout") :
                        (Obs ? TEXT("no_prediction") : TEXT("observation_expired"))));
            AimController->Stop(TEXT("virtual_rune_lost"));
        }
        return;
    }
    if (!bHadAim)
        UE_LOG(LogRMSim, Display, TEXT("RMUC_RUNE_VISION_OBSERVED seat=%s mode=%d detections=%d"), *RobotId, Mode, Obs->Detected);

    const FTransform ObservationFrame(FRotator(0., bRed ? -135. : 45., 0.));
    const FTransform Muzzle = AimMount->GetComponentTransform();
    const FVector Start = Muzzle.GetLocation();
    const double Age = SimTime - Obs->Stamp;
    const auto EvalPredictedPoint = [&](double QueryLead) -> FVector
    {
        const double Clamped = FMath::Clamp(QueryLead, 0., 0.1 * double(UE_ARRAY_COUNT(Obs->Prediction) - 1));
        const int32 Left = FMath::Min(FMath::FloorToInt32(10. * Clamped), int32(UE_ARRAY_COUNT(Obs->Prediction)) - 2);
        const FVector InFrame = FMath::Lerp(Obs->Prediction[Left], Obs->Prediction[Left + 1], 10. * Clamped - Left);
        return ObservationFrame.TransformPosition(InFrame);
    };
    double Lead = Age;
    double Flight = 0.;
    FVector Velocity;
    for (int32 Refine = 0; Refine < 3; ++Refine)
    {
        if (Lead > .8) return;
        const FVector Point = EvalPredictedPoint(Lead);
        if (!Referee->SuggestVirtualRunePath(Start, Point, Velocity) || Velocity.SizeSquared2D() < 1.) return;
        Flight = (Point - Start).Size2D() / Velocity.Size2D();
        Lead = Age + Flight;
    }
    FVector VelocityNext = FVector::ZeroVector;
    double LookaheadDt = 0.;
    if (Lead + .05 <= .8)
    {
        const FVector NextPoint = EvalPredictedPoint(Lead + .05);
        if (Referee->SuggestVirtualRunePath(Start, NextPoint, VelocityNext) && VelocityNext.SizeSquared2D() >= 1.)
            LookaheadDt = .05;
    }
    AimController->SetVirtualRuneDirection(Velocity, VelocityNext, LookaheadDt);
    const double Alignment = FVector::DotProduct(Muzzle.GetRotation().GetForwardVector(), Velocity.GetSafeNormal());
    const double ErrorDeg = FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(Alignment, -1., 1.)));
    constexpr double FireAlignmentCos = 0.999914; // ~0.75 deg (~5.1 cm at 3.95 m -> Ring 7-10 bullseye)
    const bool bAligned = Alignment >= FireAlignmentCos;
    static const bool bTrace = FParse::Param(FCommandLine::Get(), TEXT("RefereeProjectileTrace"));
    if (bTrace && SimTime >= NextRuneDiagnostic)
    {
        NextRuneDiagnostic = SimTime + .25;
        UE_LOG(LogRMSim, Display, TEXT("RMUC_RUNE_VISION_TRACK t=%.3f mode=%d status=%d age=%.3f flight=%.3f error_deg=%.4f aligned=%d from=%s current=%s"),
            SimTime, Mode, Obs->UpstreamStatus, Age, Flight, ErrorDeg, bAligned ? 1 : 0,
            *Start.ToCompactString(), *ObservationFrame.TransformPosition(Obs->Current).ToCompactString());
        double JointYaw, JointPitch, ServoYaw, ServoPitch;
        Rig->GetGimbalAngles(JointYaw, JointPitch);
        Rig->GetGimbalTargets(ServoYaw, ServoPitch);
        const FRotator Requested = Velocity.Rotation();
        const FRotator Actual = Muzzle.Rotator();
        const FRotator LocalGoal = Rig->GetActorTransform().InverseTransformVectorNoScale(Velocity).Rotation();
        UE_LOG(LogRMSim, Display, TEXT("RMUC_RUNE_GIMBAL t=%.3f mode=%d owner=%s pitch_limited=%d world_goal_yaw=%.3f world_goal_pitch=%.3f world_yaw=%.3f world_pitch=%.3f joint_goal_yaw=%.3f joint_goal_pitch=%.3f servo_yaw=%.3f servo_pitch=%.3f measured_yaw=%.3f measured_pitch=%.3f"),
            SimTime, Mode, *AimController->ControlStatus(), AimController->IsPitchLimited(), Requested.Yaw, Requested.Pitch,
            Actual.Yaw, Actual.Pitch, -LocalGoal.Yaw, -LocalGoal.Pitch, FMath::RadiansToDegrees(ServoYaw),
            FMath::RadiansToDegrees(ServoPitch), FMath::RadiansToDegrees(JointYaw), FMath::RadiansToDegrees(JointPitch));
        if (Obs->bSelected && Obs->UpstreamStatus == 1 && Obs->Stamp >= RuneNextObservation && !bAligned)
            UE_LOG(LogRMSim, Display, TEXT("RMUC_RUNE_GIMBAL_MISALIGNED t=%.3f mode=%d error_deg=%.4f gate_deg=0.7500"),
                SimTime, Mode, ErrorDeg);
    }
    if (!Obs->bSelected || Obs->UpstreamStatus != 1 || Obs->Stamp < RuneNextObservation || !bAligned)
        return;
    const FString Result = Referee->RequestRosShot(Rig, Muzzle);
    if (Result == TEXT("accepted"))
    {
        RuneNextObservation = SimTime + Flight + .05;
        UE_LOG(LogRMSim, Display, TEXT("RMUC_RUNE_VISION_VIRTUAL_SHOT seat=%s mode=%d sim=%.3f error_deg=%.4f flight=%.3f"),
            *RobotId, Mode, SimTime, ErrorDeg, Flight);
    }
}

bool URosBridgeComponent::AdvancePreLidar(double& OutSimTime, double& OutNow, bool& OutChassisPowerCut, double& OutSimDelta)
{
    if(!Listener||!IsValid(Rig))return false;
    const double Now=FPlatformTime::Seconds();

    const double SimTime=FMath::Max(0.,SolverTime()-EpochSolverTime);
    if(bMatchAutonomy)
        OperatorGyroRateRadS=bOperatorGyroAvailable&&IsValid(Referee)&&Referee->IsSimMatchAutonomyActive(Rig)
            ? FMath::Min(MatchOperatorGyroRateRadS,Rig->GetDriveParameter(TEXT("GyroMaxRadS"))) : 0.;
    const bool bChassisPowerCut=bControl&&IsValid(Referee)&&!Referee->IsChassisPoweredFor(Rig);
    if(bChassisPowerCut)
    {
        LastCommandWall=-1;
        CommandStatus=TEXT("referee_chassis_power_cut");
        Rig->RenewExternalDriveLease(0);
        Rig->SetContactDrive(0,0,true);
    }
    if(Client&&Now-LastPollWall>.25)
    {
        if(Rig->GetDedicatedMujocoPeriod()>0.)
        {
            ++GameTickStalls;
            LastGameTickGapMs=(Now-LastPollWall)*1000.;
            StallCommandFloor=SimTime;
            LastCommandWall=-1.;CommandStatus=TEXT("game_tick_stall_brake");
            if(bControl){Rig->RenewExternalDriveLease(0);Rig->SetContactDrive(0,0,true);}
            if(AimController)AimController->Stop(CommandStatus);
            UE_LOG(LogRMSim,Warning,TEXT("ROS_BRIDGE_STALL_BRAKE gap_ms=%.2f solver_delta_s=%.4f warnings=%d"),
                LastGameTickGapMs,SimTime-LastSimTime,Rig->GetMujocoWarningCount());
        }
        else Disconnect(TEXT("game_tick_stall"));
    }
    LastPollWall=Now;++TickIndex;
    if(RateWindowWall<=0||SimTime<RateWindowSim){RateWindowWall=Now;RateWindowSim=SimTime;}
    else if(Now-RateWindowWall>=1.)
    {
        RealTimeFactor=(SimTime-RateWindowSim)/(Now-RateWindowWall);
        RateWindowWall=Now;RateWindowSim=SimTime;
    }
    const double SimDelta=FMath::Max(0.,SimTime-LastSimTime);LastSimTime=SimTime;
    // The in-engine rune command prepares the next physical step. External
    // commands are still received below and apply on the following frame.
    AdvanceVirtualRune(SimTime);
    if(AimController)AimController->Advance(SimDelta);
    const bool Dedicated=Rig->GetDedicatedMujocoPeriod()>0;
    if(Dedicated)
    {
        // Act on incoming brake/velocity packets before the LiDAR batch and RGB
        // readback can consume a render frame. The worker still checks the lease.
        if(Client)Receive(SimTime);
        if(bControl&&bOperatorBrake)
        {
            Rig->RenewExternalDriveLease(0);
            Rig->SetContactDrive(0,0,true);
        }
        Rig->SubmitDedicatedMujocoInputs();
    }
    OutSimTime=SimTime;
    OutNow=Now;
    OutChassisPowerCut=bChassisPowerCut;
    OutSimDelta=SimDelta;
    return true;
}

void URosBridgeComponent::StepDedicatedLidarFrame(double SolverAt)
{
    if(!IsValid(Rig))return;
    const bool UsesMount=(Imu&&Imu->UsesArticulatedMount())||(Lidar&&Lidar->UsesArticulatedMount());
    auto CaptureMount=[&](double At)
    {
        if(!Client||!UsesMount)return;
        if(SensorMountSamples.Num()>=32){SensorMountSamples.RemoveAt(0,1,EAllowShrinking::No);++DroppedSensorMountSamples;}
        SensorMountSamples.Add(MakeShared<FJsonValueObject>(Rig->GetSensorJointState(FMath::RoundToInt64(At*1.e9))));
    };
    if(SolverAt >= 0.0)
    {
        if(SolverAt<EpochSolverTime)return;
        const double Relative=SolverAt-EpochSolverTime;
        CaptureMount(Relative);
        if(Imu)Imu->Advance(Relative,Client!=nullptr,EpochSolverTime);
        if(Lidar)Lidar->Advance(Relative,Client!=nullptr,EpochSolverTime);
    }
    else
    {
        const double SimTime=LastSimTime;
        if(SimTime>0)CaptureMount(SimTime);
        if(Imu)Imu->Advance(SimTime,Client!=nullptr,EpochSolverTime);
        if(Lidar)Lidar->Advance(SimTime,Client!=nullptr,EpochSolverTime);
    }
}

void URosBridgeComponent::AdvancePostLidar(double SimTime, double Now, bool bChassisPowerCut)
{
    if(!Listener||!IsValid(Rig))return;
    const bool Dedicated=Rig->GetDedicatedMujocoPeriod()>0;
    // Retire an EOF peer before deciding whether a newly queued connection is
    // a competing client; otherwise an immediate reconnect can lose one attempt.
    if(Client&&!Dedicated)Receive(SimTime);
    if(bStallProbe&&!bStallInjected&&bControl&&AcceptedSeq>=5&&LastCommandWall>=0)
    {
        bStallInjected=true;UE_LOG(LogRMSim,Display,TEXT("ROS_BRIDGE_TEST_STALL injected_400ms"));
        FPlatformProcess::Sleep(.4f);return; // Development-only fault injection, never a network command.
    }
    bool Pending=false;
    if(Listener->HasPendingConnection(Pending)&&Pending)
    {
        auto* Incoming=Listener->Accept(TEXT("RMSim local ROS client"));
        if(Incoming)
        {
            if(Client)CloseSocket(Incoming);
            else
            {
                Client=Incoming;Client->SetNonBlocking(true);Client->SetNoDelay(true);int32 Actual=0;Client->SetSendBufferSize(4*1024*1024,Actual);
                StallCommandFloor=-1.;GameTickStalls=0;LastGameTickGapMs=0.;
                Session=FGuid::NewGuid().ToString();AcceptedSeq=-1;MatchStanceSequence=-1;MatchAmmoPurchaseSequence=-1;MatchRuneRequestSequence=-1;
                LastCommandWall=-1;CommandStatus=bControl?TEXT("waiting"):TEXT("manual_mode");
                NavigationFrameYawRad=-FMath::DegreesToRadians(Rig->GetActorRotation().Yaw);
                LastStateWall=0;NextImageSim=SimTime+((CameraHz>0.0)?(CapturePhaseFraction/CameraHz):0.0);Inbound.Reset();ResetOutbound();
                if(AimController)AimController->Reset(false);
                if(Imu)Imu->DiscardPending();
                if(Lidar)Lidar->DiscardPending();
            }
        }
    }
    if(bControl&&!bChassisPowerCut&&(bOperatorBrake||LastCommandWall<0||Now-LastCommandWall>.25))
    {
        Rig->RenewExternalDriveLease(0);Rig->SetContactDrive(0,0,true);
        if(bOperatorBrake)CommandStatus=TEXT("operator_brake");
        else if(LastCommandWall>=0)CommandStatus=TEXT("expired");
    }
    const bool bWasFpvVideoCut=bFpvVideoCut;
    bFpvVideoCut=IsValid(Referee)&&Referee->IsFpvVideoCutFor(Rig);
    if(bFpvVideoCut&&!bWasFpvVideoCut)
    {
        ++CameraConnection; // Pending GPU readbacks will retire without being published.
        if(OutboundCameraFrame)
        {
            if(SendOffset>0)Disconnect(TEXT("referee_fpv_video_cut")); // Preserve framing after an incomplete write.
            else ResetOutbound();
        }
    }
    if(!bFpvVideoCut&&bWasFpvVideoCut)NextImageSim=SimTime;
    if(Client)SendPending();
    AdvanceCamera(SimTime);
    const double EffectiveCameraHz = (RuneVision && LastRuneMode > 0) ? FMath::Max(CameraHz, 30.0) : CameraHz;
    const double StateInterval=EffectiveCameraHz>0?FMath::Min(.02,1./EffectiveCameraHz):.02;
    // A completed sensor frame is delivered on its own simulation cadence, including100Hz clouds.
    // Existing camera/control heartbeat cadence remains available between cloud boundaries.
    if(Client&&Outbound.IsEmpty()&&(bMotorControl||(Lidar&&Lidar->HasPendingScans())||Now-LastStateWall>=StateInterval))
    {
        if(!QueueState(SimTime)){Disconnect(TEXT("state_encoding_failed"));return;}
        LastStateWall=Now;SendPending();
    }
}

void URosBridgeComponent::Advance()
{
    double SimTime = 0., Now = 0., SimDelta = 0.;
    bool bChassisPowerCut = false;
    if (!AdvancePreLidar(SimTime, Now, bChassisPowerCut, SimDelta)) return;
    if (NeedsDedicatedLidarReplay())
    {
        Rig->ReplayDedicatedLidarFrames(Client!=nullptr,[&](double At)
        {
            StepDedicatedLidarFrame(At);
        });
    }
    else
    {
        if (SimDelta > 0 || !Client) StepDedicatedLidarFrame(-1.0);
        else
        {
            if (Imu) Imu->Advance(SimTime, Client != nullptr, EpochSolverTime);
            if (Lidar) Lidar->Advance(SimTime, Client != nullptr, EpochSolverTime);
        }
    }
    AdvancePostLidar(SimTime, Now, bChassisPowerCut);
}

void URosBridgeComponent::ResetEpoch()
{
    ++Epoch;EpochSolverTime=SolverTime();TickIndex=0;NextImageSim=(CameraHz>0.0)?(CapturePhaseFraction/CameraHz):0.0;LastSimTime=0;RealTimeFactor=0;RateWindowWall=0;RateWindowSim=0;Disconnect(TEXT("reset"));
    if(AimController)AimController->Reset(true);
    if(Imu)Imu->Reset();
    if(Lidar)Lidar->Reset();
}

void URosBridgeComponent::SetMapIdentity(const FString& Id,const FString& Source,bool Mesh,bool SavedScene)
{MapId=Id;MapHash=LexToString(FMD5Hash::HashFile(*Source));MapKind=SavedScene?TEXT("rm_scene_map"):Mesh?TEXT("rm_mesh_map"):TEXT("rm_flat_map");}

void URosBridgeComponent::SetOperatorGyro(double RateRadS)
{
    if(bMatchAutonomy)
    {
        MatchOperatorGyroRateRadS=FMath::IsFinite(RateRadS)?
            FMath::Clamp(RateRadS,0.,Rig->GetDriveParameter(TEXT("GyroMaxRadS"))):0.;
        return;
    }
    OperatorGyroRateRadS=bOperatorGyroAvailable&&FMath::IsFinite(RateRadS)?
        FMath::Clamp(RateRadS,0.0,Rig->GetDriveParameter(TEXT("GyroMaxRadS"))):0.0;
}

void URosBridgeComponent::SetReferee(ARMUCGameReferee* InReferee)
{
    Referee=InReferee;
    if(AimController)AimController->SetReferee(InReferee);
}

void URosBridgeComponent::SetOperatorBrake(bool Brake)
{
    bOperatorBrake=Brake;
    if(AimController)AimController->SetOperatorBrake(Brake);
    if(Brake&&bControl){LastCommandWall=-1;Rig->RenewExternalDriveLease(0);Rig->SetContactDrive(0,0,true);}
}

bool URosBridgeComponent::UpdateManualAim(bool bFirstPerson, bool bHeld, FVector& Direction)
{
    if (!bManualAim) return false;
    bManualAimTracking = false;
    if (PlayerViewReadback && !bFirstPerson && bFirstPersonCamera) ++CameraConnection;
    bFirstPersonCamera = bFirstPerson;
    if (!bFirstPerson || !bHeld || !Client || !IsValid(Referee) || Referee->IsFpvVideoCutFor(Rig) ||
        !Rig->IsMatchGimbalEnabled())
    {
        ManualAimHeldSince.Reset();
        ManualAimStamp = ManualAimReceivedAt = -1.;
        return false;
    }
    const double Now = SolverTime() - EpochSolverTime;
    if (!ManualAimHeldSince.IsSet()) ManualAimHeldSince = Now;
    if (ManualAimStamp < ManualAimHeldSince.GetValue() || Now - ManualAimStamp > .35 ||
        FPlatformTime::Seconds() - ManualAimReceivedAt > .35)
        return false;
    Direction = ManualAimDirection;
    bManualAimTracking = true;
    return true;
}

bool URosBridgeComponent::GetManualAimArmorPoint(FVector& OutWorldPointCm, FVector& OutArmorDir, double& OutDistanceCm) const
{
    if (!bManualAim || !bManualAimTracking || !bManualArmorVisible || !AimMount ||
        ManualArmorDistanceCm < 10.0 || FPlatformTime::Seconds() - ManualArmorReceivedAt > 0.45)
    {
        return false;
    }
    const FVector Origin = Camera ? Camera->GetComponentLocation() : AimMount->GetComponentLocation();
    OutArmorDir = ManualArmorDirection.GetSafeNormal();
    OutDistanceCm = ManualArmorDistanceCm;
    OutWorldPointCm = Origin + OutArmorDir * OutDistanceCm;
    return !OutArmorDir.IsNearlyZero();
}

FString URosBridgeComponent::StatusText() const
{return FString::Printf(TEXT("ROS %s | sim %.2fx | %s | images %lld | rejected %lld"),bMotorControl?TEXT("LK CURRENT"):bControl?TEXT("CONTROL"):TEXT("OBSERVE"),RealTimeFactor,*CommandStatus,Images,RejectedCommands);}

void URosBridgeComponent::EndPlay(const EEndPlayReason::Type Reason)
{
    if (RuneVision)
    {
        RuneVision->Shutdown();
        RuneVision.Reset();
    }
    Disconnect(TEXT("closed"));CloseSocket(Listener);
    if(IsValid(Rig))Rig->EnableExternalDriveLease(false);
    if(IsValid(Camera))Camera->DestroyComponent();
    Super::EndPlay(Reason);
}
