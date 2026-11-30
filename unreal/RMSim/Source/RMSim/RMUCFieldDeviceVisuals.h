#pragma once

#include "CoreMinimal.h"

class AActor;
class AStaticMeshActor;
class UBoxComponent;
class UMaterialInstanceDynamic;
class UMaterialInterface;
class UPointLightComponent;
class UPrimitiveComponent;
class UProceduralMeshComponent;
class UStaticMesh;
class UStaticMeshComponent;
struct FHitResult;

struct FRMUCRuneFaceVisualState
{
    int32 Lit = 0, Targets = 0, Confirmed = 0, Groups = 0;
    bool bBig = false, bBlanked = false, bActivated = false, bInAttempt = false;
};

#if WITH_DEV_AUTOMATION_TESTS
struct FRMUCRuneLampEvidence
{
    double Plate = 0., Flow = 0., Progress = 0., FlowMoment = 0., FullArm = 0.;
    int32 ProgressSegments = 0;
    int32 ActivePointLights = 0;
    int32 TargetMask = 0, HitRimMask = 0, HitRailsMask = 0, SuccessCentreMask = 0, FullArmMask = 0, FlowMask = 0;
    int32 ProgressByArm[5] = {};
    bool bHubOn = false;
};
#endif

class FRMUCFieldDeviceVisuals
{
public:
    bool Bind(AActor& Owner, AStaticMeshActor* CentrePlatform, AStaticMeshActor* CentreCollision = nullptr);
    bool BindDartGates(AActor& Owner, AStaticMeshActor* RedDartStation, AStaticMeshActor* BlueDartStation,
        AStaticMeshActor* RedDartCollision, AStaticMeshActor* BlueDartCollision);
    bool BindBaseArmor(AActor& Owner, AStaticMeshActor* VisualBase, AStaticMeshActor* CollisionBase);
    void UpdateRune(double AngleRad, double MatchSeconds, const FRMUCRuneFaceVisualState& Red,
        const FRMUCRuneFaceVisualState& Blue, bool bComparePriorBlueLamp = false);
    void UpdateDartGates(double RedOpenFraction, double BlueOpenFraction);
    void UpdateDartTrays(double RedExtension, double BlueExtension);
    void SetDartDisplayMotion(bool bRed, float Coil, float Latch = 0.f);
    bool HasArticulatedDartRig(bool bRed) const { return DartRigs[bRed ? 0 : 1].bReady; }
    void SetDartMechanismState(bool bRed, float Carriage01, float ShuttlePull01, float HookFlip01, float ScrewAngleDeg);
    void SetDartLauncherYawOffsetDeg(bool bRed, float YawOffsetDeg);
    float GetDartLauncherYawOffsetDeg(bool bRed) const { return DartRigs[bRed ? 0 : 1].YawOffsetDeg; }
    double GetDartRailElevationDeg(bool bRed) const { return DartRigs[bRed ? 0 : 1].bReady ? DartRigs[bRed ? 0 : 1].RailElevationDeg : 31.983; }
    bool GetDartSeatTransform(bool bRed, FTransform& OutPose) const;
    bool GetDartMechanismFocus(bool bRed, FVector& OutHookWorld, FVector& OutStageWorld,
        FVector& OutRailDirWorld, FVector& OutRailUpWorld) const;
    void SetDartSeatCameraActive(bool bRed, bool bActive);
    bool IsDartSeatCameraActive(bool bRed) const { return DartRigs[bRed ? 0 : 1].bCameraActive; }
    class USceneCaptureComponent2D* GetDartSeatCamera(bool bRed) const { return DartRigs[bRed ? 0 : 1].GreenLightCamera.Get(); }
    void SetBaseGuideBeaconLit(bool bRed, bool bLit);
#if WITH_DEV_AUTOMATION_TESTS
    bool HasDartCoilDisplay(bool bRed) const;
    float GetDartCoilDisplayMotion(bool bRed) const { return DartCoilDisplayMotion[bRed ? 0 : 1]; }
    float GetDartLatchDisplayMotion(bool bRed) const { return DartLatchDisplayMotion[bRed ? 0 : 1]; }
    float GetDartCarriageMotion(bool bRed) const { return DartRigs[bRed ? 0 : 1].Carriage01; }
    float GetDartYellowSpringScaleX(bool bRed) const;
    float GetDartBlackSpringScaleX(bool bRed) const;
    float GetDartHookPitchDeg(bool bRed) const;
#endif
    const UStaticMeshComponent* GetDartTray(bool bRed) const { return DartTrays[bRed ? 0 : 1].Get(); }
    const UStaticMeshComponent* GetDartGate(bool bRed) const { return DartGates[bRed ? 0 : 1].Get(); }
    const UStaticMeshComponent* GetDartLauncher(bool bRed) const { return DartLaunchers[bRed ? 0 : 1].Get(); }
    bool TraceDartExit(bool bRed, const FVector& Exit, const FVector& NextPoint) const;
    bool GetDartSceneAnchors(bool bRedShooter, bool bOutpost, FVector& Exit, FVector& Detector) const;
    bool TraceDartLanding(bool bRedShooter, bool bOutpost, const FVector& Detector, FHitResult& Contact) const;
    UStaticMeshComponent* GetBaseDartHead(bool bRed) const;
    void SetBaseDartOffset(bool bRed, const FVector& Offset);
    void UpdateOutposts(double RedAngleRad, double BlueAngleRad);
    void UpdateOutpostAffiliation(bool bRedSiteOwnerRed, bool bBlueSiteOwnerRed, bool bRedSiteAlive, bool bBlueSiteAlive);
    void UpdateBaseArmor(double RedOpenFraction, double BlueOpenFraction);
    void GetBaseJointPositions(bool bRed, TArray<double>& OutPositions) const;
    bool GetBaseTarget(const FHitResult& Hit, bool& bRed, bool* bLarge = nullptr) const;
    bool GetRuneTarget(const FHitResult& Hit, bool& bRed, int32& PlateIndex, double* PlateOffsetCm = nullptr) const;
    bool GetOutpostTarget(const FHitResult& Hit, bool& bRed) const;
    const UBoxComponent* GetInfantryOutpostPlate(bool bRed, int32 Index) const
    {
        return Index >= 0 && Index < OutpostPlatesPerTeam ? OutpostPlates[bRed ? 0 : 1][Index].Get() : nullptr;
    }
    bool UndoOutpostRotation(bool bRed, const FVector& ImpactPoint, const FVector& ImpactNormal,
        FVector& RestPoint, FVector& RestNormal) const;
    bool IsRuneReady() const { return Rune.IsValid(); }
    bool AreDartGatesReady() const { return DartGates[0].IsValid() && DartGates[1].IsValid(); }
    bool IsBaseArmorReady() const { return BaseVisibility.IsValid(); }
    bool IsBaseLargeArmorExposed(bool bRed) const
    {
        return IsBaseArmorReady() && BaseArmorProgress[bRed ? 0 : 1] >= BaseLargeThreshold;
    }
    bool OutpostsAreReady() const { return Outposts[0].IsValid() && Outposts[1].IsValid(); }
    bool IsCentreVisibilitySplitReady() const { return CentreVisibility.IsValid(); }
    const UPrimitiveComponent* GetCentreVisibilityComponent() const;
    bool VerifyTargetQueries(AActor& Owner);
    bool VerifyBaseTargetQueries(AActor& Owner);
    double GetRuneAngleRad() const { return RuneAngleRad; }
#if WITH_DEV_AUTOMATION_TESTS
    bool GetRuneFixtureFace(bool bRed, int32 Index, FTransform& Transform) const;
    FRMUCRuneLampEvidence GetRuneLampEvidence(bool bRed) const;
    bool VerifyBaseDartOffset(bool bRed, const FVector& Offset) const;
#endif

private:
    static constexpr int32 NumPlates = 5;
    static constexpr int32 OutpostPlatesPerTeam = 3;
    static constexpr int32 BasePanelsPerTeam = 3;
    static constexpr int32 RuneFlowCount = 9;
    static constexpr int32 RuneProgressCount = 5;
    static constexpr int32 RuneTargetSection = 0;
    static constexpr int32 RuneHitRimSection = 1;
    static constexpr int32 RuneSuccessCentreSection = 2;
    static constexpr int32 RuneSolidArmSection = 3;
    static constexpr int32 RuneHitRailsSection = 4;
    static constexpr int32 RuneFlowSection = 5;
    static constexpr int32 RuneProgressSection = RuneFlowSection + RuneFlowCount;
    static constexpr int32 RuneSectionCount = RuneProgressSection + RuneProgressCount;
    struct FRuneArmLights
    {
        TWeakObjectPtr<UProceduralMeshComponent> Mesh;
        TWeakObjectPtr<UPointLightComponent> NearbyLights[3];
        TWeakObjectPtr<UMaterialInstanceDynamic> Materials[RuneSectionCount];
        float Emission[RuneSectionCount]{};
        float CadEmission = 0.f;
    };
    struct FBasePanel
    {
        TWeakObjectPtr<UStaticMeshComponent> Visual, Query;
        FVector PivotCm = FVector::ZeroVector;
        FVector SlideAxis = FVector::ZeroVector;
        FVector HingeAxis = FVector::ZeroVector;
        double SlideOpenM = 0.;
        double HingeOpenRad = 0.;
    };
    UStaticMesh* BindOutposts(AActor& DeviceOwner, UStaticMeshComponent& CentreMesh);
    int32 BindRuneLights(AActor& DeviceOwner, UStaticMeshComponent& Rotor, UMaterialInterface& Material);
    void BindCentreVisibility(AStaticMeshActor* CentreCollision, bool bIncludesOutposts);
    TWeakObjectPtr<UStaticMeshComponent> Rune;
    TWeakObjectPtr<AStaticMeshActor> Platform;
    TWeakObjectPtr<UStaticMeshComponent> CentreVisibility;
    TWeakObjectPtr<UBoxComponent> Plates[2][NumPlates];
    TArray<TWeakObjectPtr<UMaterialInstanceDynamic>> Lamps[2][NumPlates];
    FRuneArmLights RuneLights[2][NumPlates];
    struct FArticulatedDartRig
    {
        bool bReady = false;
        TWeakObjectPtr<UStaticMeshComponent> LeadScrew;
        TWeakObjectPtr<UStaticMeshComponent> LeadCarriage;
        TWeakObjectPtr<UStaticMeshComponent> LatchHook;
        TWeakObjectPtr<UStaticMeshComponent> Shuttle;
        TWeakObjectPtr<UStaticMeshComponent> YellowSprings;
        TWeakObjectPtr<UStaticMeshComponent> BlackSprings;
        FVector RailDirUE = FVector::ForwardVector;
        FVector RailNormalUE = FVector::UpVector;
        FRotator RailRotator = FRotator::ZeroRotator;
        FVector CarriageBaseLocCm = FVector::ZeroVector;
        FVector ShuttleBaseLocCm = FVector::ZeroVector;
        FVector DartSeatOnShuttleCm = FVector::ZeroVector;
        double StrokeCm = 14.5;
        double LeadScrewPitchCm = 0.4;
        double YellowRestCm = 30.0;
        double BlackRestCm = 30.0;
        double LatchReleasePitchDeg = -42.0;
        double RailElevationDeg = 31.983;
        FRotator BaseLauncherRelRot = FRotator::ZeroRotator;
        float YawOffsetDeg = 0.f;
        float Carriage01 = 0.f;
        float ShuttlePull01 = 0.f;
        float HookFlip01 = 0.f;
        float ScrewAngleDeg = 0.f;
        bool bCameraActive = false;
        TWeakObjectPtr<class USceneCaptureComponent2D> GreenLightCamera;
    };
    TWeakObjectPtr<UStaticMeshComponent> DartGates[2], DartLaunchers[2], DartTrays[2];
    FArticulatedDartRig DartRigs[2];
    TWeakObjectPtr<UMaterialInstanceDynamic> DartDisplayMaterials[2][3];
    float DartCoilDisplayMotion[2]{};
    float DartLatchDisplayMotion[2]{};
    FVector DartLauncherExitCm = FVector::ZeroVector;
    FVector DartRedGateClosedCm = FVector::ZeroVector;
    double DartTrayTravelCm = 0.;
    TWeakObjectPtr<UStaticMeshComponent> Outposts[2];
    TArray<TWeakObjectPtr<UMaterialInstanceDynamic>> OutpostMarkers[2];
    TWeakObjectPtr<UMaterialInstanceDynamic> OutpostArmorLamps[2];
    TArray<TWeakObjectPtr<UPointLightComponent>> OutpostFaceLights[2];
    TWeakObjectPtr<UPointLightComponent> OutpostGuideLights[2];
    TWeakObjectPtr<UMaterialInstanceDynamic> OutpostGuideBeaconMats[2];
    TWeakObjectPtr<UMaterialInstanceDynamic> OutpostFixedGuideMat;
    TWeakObjectPtr<UMaterialInstanceDynamic> BaseGuideBeaconMats[2];
    bool OutpostOwnerRed[2] = {true, false};
    bool OutpostAlive[2] = {true, true};
    bool bOutpostAffiliationInitialized = false;
    TWeakObjectPtr<UBoxComponent> OutpostPlates[2][OutpostPlatesPerTeam];
    TWeakObjectPtr<UStaticMeshComponent> BaseVisibility;
    TWeakObjectPtr<UStaticMeshComponent> BaseDartHeads[2], BaseDartHeadQueries[2];
    TWeakObjectPtr<UBoxComponent> BaseLargePlates[2][BasePanelsPerTeam];
    FBasePanel BasePanels[2][BasePanelsPerTeam];
    double BaseArmorProgress[2] = {-1., -1.};
    double BaseLargeThreshold = 1.;
    double RuneAngleRad = 0.;
    TWeakObjectPtr<UMaterialInstanceDynamic> RuneHubLamps[2];
    TWeakObjectPtr<UPointLightComponent> RuneHubSceneLights[2];
    float RuneHubIntensity[2] = {};
    double RuneLightSeconds = -1.;
};
