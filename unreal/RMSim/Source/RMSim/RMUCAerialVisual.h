#pragma once

#include "CoreMinimal.h"
#include "RMUCAerialRules.h"
#include <array>

class AActor;
class UMaterialInstanceDynamic;
class UPointLightComponent;
class UProceduralMeshComponent;
class USceneComponent;
class UWorld;

/**
 * Refined procedural 3D visuals for the RMUC 2027 Central Hangar Platforms (Red & Blue)
 * and 8 autonomous ducted micro-quadcopters (4 per team) with spinning rotors,
 * full-enclosed propeller shrouds, 4Wh LiPo packs, optical camera pods, top navigation light domes,
 * and dive-strike optical wake ribbons.
 */
class FRMUCAerialVisualSystem
{
public:
    bool Spawn(UWorld& World);
    void Destroy();
    void Sync(const FRMUCAerialSystemRules& Rules, double SimTimeSec);
    bool IsSpawned() const { return bSpawned; }

private:
    struct FDroneRig
    {
        TWeakObjectPtr<AActor> Actor;
        TWeakObjectPtr<USceneComponent> BodyRoot;
        std::array<TWeakObjectPtr<USceneComponent>, 4> Rotors;
        TWeakObjectPtr<UMaterialInstanceDynamic> NavDomeMat;
        TWeakObjectPtr<UMaterialInstanceDynamic> BattLedMat;
        TWeakObjectPtr<UPointLightComponent> NavLight;
        TWeakObjectPtr<UProceduralMeshComponent> TrailMesh;
        TWeakObjectPtr<UMaterialInstanceDynamic> TrailMat;
        TArray<FVector> TrailPoints;
        double LastTrailSampleSec = -10.0;
    };

    struct FHangarRig
    {
        TWeakObjectPtr<AActor> Actor;
        std::array<TWeakObjectPtr<UMaterialInstanceDynamic>, FRMUCAerialSystemRules::DronesPerTeam> BayLedMats;
        TWeakObjectPtr<UMaterialInstanceDynamic> OpticalTowerMat;
    };

    bool BuildHangar(UWorld& World, bool bRed, FHangarRig& OutRig);
    bool BuildDrone(UWorld& World, bool bRed, int32 SlotIndex, FDroneRig& OutRig);
    void UpdateTrail(FDroneRig& Rig, const FVector& WorldPosCm, bool bActiveDive, double SimTimeSec);

    std::array<FHangarRig, 2> Hangars;
    std::array<std::array<FDroneRig, FRMUCAerialSystemRules::DronesPerTeam>, 2> Drones;
    bool bSpawned = false;
};
