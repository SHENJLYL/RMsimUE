#include "RMUCGameReferee.h"
#include "RMUCArmorPresentation.h"

#include "CollisionQueryParams.h"
#include "CollisionShape.h"
#include "Components/PointLightComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Kismet/GameplayStatics.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "RMUCPhysicalAudio.h"
#include "VehicleRig.h"

namespace
{
constexpr ECollisionChannel ProjectileChannel = ECC_GameTraceChannel2;
constexpr float PelletRadiusCm = .85f;
constexpr double MaxLifetimeSeconds = 2.2;
constexpr double MaxStepSeconds = .01;
constexpr int32 MaxBounces = 4;
constexpr double NormalRestitution = .42;
constexpr double TangentRetention = .78;
constexpr double ContactSkinCm = .10;
constexpr double RestSpeedCmS = 45.;
}

bool ARMUCGameReferee::SuggestVirtualRunePath(const FVector& Start, const FVector& End, FVector& Velocity) const
{
    UGameplayStatics::FSuggestProjectileVelocityParameters Path(this, Start, End, float(LaunchSpeedCmS));
    Path.OverrideGravityZ = -float(GravityCmS2);
    Path.TraceOption = ESuggestProjVelocityTraceOption::DoNotTrace;
    return UGameplayStatics::SuggestProjectileVelocity(Path, Velocity);
}

void ARMUCGameReferee::BindProjectileVehicleSurfaces(AVehicleRig* Vehicle)
{
    if (!Vehicle) return;
    TArray<UStaticMeshComponent*> Meshes;
    Vehicle->GetComponents<UStaticMeshComponent>(Meshes);
    for (UStaticMeshComponent* Mesh : Meshes)
    {
        if (!Mesh || !Mesh->GetStaticMesh()) continue;
        if (Mesh->IsVisible())
        {
            // Visual components use their complex triangles. Collision proxies continue to own driving physics.
            if (Mesh->GetCollisionEnabled() == ECollisionEnabled::NoCollision)
            {
                Mesh->SetCollisionResponseToAllChannels(ECR_Ignore);
                Mesh->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
            }
            Mesh->SetCollisionResponseToChannel(ProjectileChannel, ECR_Block);
        }
        else
        {
            Mesh->SetCollisionResponseToChannel(ProjectileChannel, ECR_Ignore);
        }
    }
}

void ARMUCGameReferee::FireProjectile(const FTransform& MuzzleTransform)
{
    RequestRosShot(Rig, MuzzleTransform);
}

void ARMUCGameReferee::SetRosFlywheels(AVehicleRig* Robot, bool bRequested)
{
    const FMatchRobotSlot* Slot = FindSlot(Robot);
    if (!Slot) return;
    const auto& Shooter = Slot->State;
    const auto& Points = Slot->PointEffects;
    URMUCPhysicalAudio::SetFlywheelsRequested(Robot, bRequested && GameProgress == ERMUCGameProgress::Running &&
        !Shooter.ShooterLocked() && (Shooter.ProjectileAllowance17mm > 0 || Shooter.OwnLogistics.FortressReserve(Points) > 0));
}

FString ARMUCGameReferee::RequestRosShot(AVehicleRig* Robot, const FTransform& MuzzleTransform)
{
    FMatchRobotSlot* Slot = FindSlot(Robot);
    if (!Slot) return TEXT("invalid_robot");
    if (MuzzleTransform.ContainsNaN()) return TEXT("invalid_muzzle");
    if (GameProgress != ERMUCGameProgress::Running) return TEXT("match_not_running");
    auto& Shooter = Slot->State;
    const auto& Points = Slot->PointEffects;
    const double HeatLimit = Slot->HeatLimit();
    const int32 MaxHp = Slot->MaxHp();
    if (Shooter.Hp <= 0) return TEXT("dead");
    if (Shooter.IsWeak()) return TEXT("weak");
    if (Shooter.bOverheatMatchLocked) return TEXT("severe_overheat");
    if (Shooter.bOverheatLocked) return TEXT("overheat");
    if (Shooter.bOverspeedMatchLocked) return TEXT("overspeed_match_lock");
    if (Shooter.OverspeedLockTimer > 0.0) return TEXT("overspeed");
    if (Shooter.ProjectileAllowance17mm <= 0 && Shooter.OwnLogistics.FortressReserve(Points) <= 0) return TEXT("no_ammo");
    if (MatchElapsedSeconds + 1e-8 < Shooter.NextShotTime) return TEXT("fire_interval");
    const bool bRed = Slot->Team == FieldTeam::Red;
    const FString ShooterName = Slot->DisplayName();

    if (!Shooter.OwnLogistics.ConsumeFortressRound(Points)) --Shooter.ProjectileAllowance17mm;
    Shooter.OwnLogistics.MarkCombat(MatchElapsedSeconds);
    ++Shooter.TotalShotsFired;
    // RMUC 2027 Table 5-14: Infantry gains +1 XP per shot fired
    if (Slot->IsInfantry())
    {
        AwardInfantryExperience(*Slot, 10, true);
    }
    // RMUC 2027 §5.1.3: Shot is allowed to cross HeatLimit, then triggers overheat lock + FPV video cut until heat cools to 0!
    Shooter.BarrelHeat += HeatPerShot;
    Shooter.NextShotTime = MatchElapsedSeconds + ShotInterval;

    if (Shooter.BarrelHeat >= 2.0 * HeatLimit)
    {
        const int32 SevereDmg = FMath::Max(1, FMath::RoundToInt(
            ComputeRMUCSevereOverheatDamage(Shooter.BarrelHeat, HeatLimit, MaxHp)));
        Shooter.BarrelHeat = 2.0 * HeatLimit;
        ApplyRobotDamage(*Slot, nullptr, 0, SevereDmg, ERMUCHpDeductionReason::OverHeat);
    }
    if (Shooter.BarrelHeat >= HeatLimit + SevereOverheat17mmOffset)
    {
        Shooter.bOverheatMatchLocked = true;
        Shooter.bOverheatLocked = true;
        PushCombatBroadcast(bRed ? 1 : -1, ShooterName,
            TEXT("SEVERE OVERHEAT"), 0, TEXT("MATCH LOCKED"), 4.0);
    }
    else if (Shooter.BarrelHeat > HeatLimit)
    {
        Shooter.bOverheatLocked = true;
        PushCombatBroadcast(bRed ? 1 : -1, ShooterName,
            TEXT("OVERHEAT LOCK"), 0, TEXT("VIDEO CUT -> COOL TO 0"), 3.5);
    }

    // RMUC 2027 Table 5-3: 17mm overspeed penalty (>25 m/s -> 15s, >=+5 -> 20s, >=+10 -> match lock)
    const double OverspeedMs = (LaunchSpeedCmS - SpeedLimit17mmCmS) * 0.01;
    if (OverspeedMs >= 10.0)
    {
        Shooter.bOverspeedMatchLocked = true;
        PushCombatBroadcast(bRed ? 1 : -1, ShooterName,
            TEXT("OVERSPEED >=+10"), 0, TEXT("MATCH LOCKED"), 4.0);
    }
    else if (OverspeedMs >= 5.0)
    {
        Shooter.OverspeedLockTimer = FMath::Max(Shooter.OverspeedLockTimer, 20.0);
        PushBannerEvent(TEXT("OVERSPEED PENALTY — SHOOTER LOCKED 20s"), 3.0);
    }
    else if (OverspeedMs > 1e-4)
    {
        Shooter.OverspeedLockTimer = FMath::Max(Shooter.OverspeedLockTimer, 15.0);
        PushBannerEvent(TEXT("OVERSPEED PENALTY — SHOOTER LOCKED 15s"), 3.0);
    }

    const FVector Forward = MuzzleTransform.GetRotation().GetForwardVector().GetSafeNormal();
    FProjectile Pellet;
    // aim_camera is already on the source muzzle axis, 2 cm ahead of its face.
    Pellet.Position = MuzzleTransform.GetLocation();
    Pellet.Velocity = Forward * LaunchSpeedCmS;
    Pellet.bFromRed = bRed;
    Pellet.ShooterRig = Robot;
    static const bool bTracePhysicalAudio = FParse::Param(FCommandLine::Get(), TEXT("RefereePhysicalAudioTrace"));
    if (bTracePhysicalAudio || (Robot == Rig && IsLocalHumanVehicleSeat()))
    {
        URMUCPhysicalAudio::PlayFeeder(Robot, Pellet.Position);
    }

    auto* Sphere = NewObject<UStaticMeshComponent>(this);
    Sphere->SetupAttachment(RootComponent);
    Sphere->SetMobility(EComponentMobility::Movable);
    Sphere->SetStaticMesh(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Sphere.Sphere")));
    Sphere->SetWorldLocation(Pellet.Position);
    Sphere->SetRelativeScale3D(FVector(2. * PelletRadiusCm / 100.));
    Sphere->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    Sphere->SetCastShadow(false);
    const FLinearColor TeamLight = bRed ? FLinearColor(1.85f, .013f, .070f) : FLinearColor(.019f, .082f, 1.90f);
    if (auto* Mat = RMUCArmorPresentation::MakeEmitter(*this, bRed))
    {
        Mat->SetVectorParameterValue(RMUCArmorPresentation::LampColor, TeamLight);
        Sphere->SetMaterial(0, Mat);
    }
    else if (auto* Base = LoadObject<UMaterialInterface>(
        nullptr, TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"), nullptr, LOAD_NoWarn))
    {
        if (auto* Fallback = Sphere->CreateDynamicMaterialInstance(0, Base))
            Fallback->SetVectorParameterValue(TEXT("Color"), TeamLight);
    }
    AddInstanceComponent(Sphere);
    Sphere->RegisterComponent();
    Pellet.Visual = Sphere;
    Pellet.Light = RMUCArmorPresentation::AddPointLight(*this, *Sphere, FVector::ZeroVector, TeamLight, 25.f, .55f);
    Projectiles.Add(Pellet);
    return TEXT("accepted");
}

ARMUCGameReferee::EProjectileHit ARMUCGameReferee::ApplyProjectileDamage(
    const FProjectile& Pellet, const FHitResult& Hit, double NormalSpeedCmS)
{
    if (GameProgress != ERMUCGameProgress::Running || Pellet.bDamageCredited || !Hit.bBlockingHit ||
        Hit.bStartPenetrating || NormalSpeedCmS <= 1200.) return EProjectileHit::None;

    const FieldTeam Attacker = Pellet.bFromRed ? FieldTeam::Red : FieldTeam::Blue;
    FMatchRobotSlot* ShooterSlot = FindSlot(Pellet.ShooterRig.Get());
    if (auto* Vehicle = Cast<AVehicleRig>(Hit.GetActor()))
    {
        FMatchRobotSlot* TargetSlot = FindSlot(Vehicle);
        if (!TargetSlot || TargetSlot->Team == Attacker) return EProjectileHit::None;
        const int32 ArmorId = ClassifyVehicleArmorHit(Hit, Vehicle);
        if (ArmorId == INDEX_NONE || !ApplyRobotDamage(*TargetSlot, ShooterSlot, ArmorId, 20, ERMUCHpDeductionReason::ArmorHit))
            return EProjectileHit::None;
        return EProjectileHit::Armor;
    }

    bool bTargetRed = false;
    int32 Plate = INDEX_NONE;
    double OffsetCm = 0.;
    if (FieldVisuals.GetRuneTarget(Hit, bTargetRed, Plate, &OffsetCm))
    {
        const int32 Ring = FMath::Clamp(11 - FMath::CeilToInt(OffsetCm / 1.5), 1, 10);
        const bool bTeamMatch = (bTargetRed == Pellet.bFromRed);
        const bool bScored = bTeamMatch && RuneRules.Hit(bTargetRed, Plate, Ring);
        static const bool bTraceRuneScore = FParse::Param(FCommandLine::Get(), TEXT("RefereeProjectileTrace"));
        if (bTraceRuneScore)
        {
            const auto& Face = RuneRules.Get(bTargetRed);
            UE_LOG(LogRMSim, Display, TEXT("RMUC_RUNE_REFEREE_SCORE team=%s plate=%d ring=%d offset_cm=%.2f accepted=%d phase=%d groups=%d hits=%d targets=%d"),
                bTargetRed ? TEXT("red") : TEXT("blue"), Plate, Ring, OffsetCm, bScored ? 1 : 0,
                int32(Face.State), Face.Groups, Face.Hits, Face.Targets);
        }
        if (!bScored) return EProjectileHit::None;
        if (ShooterSlot) RecordSlotHit(*ShooterSlot, 0); else RecordHit(Attacker, 0);
        return EProjectileHit::Rune;
    }

    bool bOutpost = FieldVisuals.GetOutpostTarget(Hit, bTargetRed);
    const bool bBaseArmor = !bOutpost && FieldVisuals.GetBaseTarget(Hit, bTargetRed);
    if (!bOutpost && !bBaseArmor && !ClassifyFieldStructureHit(Hit,
        FieldVisuals.IsBaseArmorReady() ? nullptr : CollisionBaseActor,
        FieldVisuals.OutpostsAreReady() ? nullptr : CollisionCentrePlatform, bTargetRed, bOutpost,
        FieldVisuals.GetCentreVisibilityComponent())) return EProjectileHit::None;

    const FieldTeam Site = bTargetRed ? FieldTeam::Red : FieldTeam::Blue;
    const FieldTeam DefendingTeam = bOutpost ? FieldRules.Get(Site).OutpostOwner : Site;
    const int32 Damage = ComputeStructureHitDamage(Attacker, DefendingTeam, 20, false);
    const int32 Lost = ApplyFieldStructureHit(bTargetRed, bOutpost, Pellet.bFromRed, Damage);
    if (Lost <= 0) return EProjectileHit::None;
    if (ShooterSlot)
    {
        RecordSlotHit(*ShooterSlot, Lost);
        // RMUC 2027 Table 5-14: Outpost +2 XP/dmg, Base +ceil(dmg/2) XP
        if (ShooterSlot->IsInfantry())
        {
            const int32 XpTenths = bOutpost ? (Lost * 20) : (((Lost + 1) / 2) * 10);
            AwardInfantryExperience(*ShooterSlot, XpTenths, true);
        }
    }
    else
    {
        RecordHit(Attacker, Lost);
    }
    return EProjectileHit::Armor;
}

void ARMUCGameReferee::StepProjectiles(double DeltaSeconds)
{
    if (DeltaSeconds <= 0. || !GetWorld()) return;
    const FVector Gravity(0., 0., -GravityCmS2);
    const FCollisionShape Shape = FCollisionShape::MakeSphere(PelletRadiusCm);
    for (int32 Index = Projectiles.Num() - 1; Index >= 0; --Index)
    {
        FProjectile& Pellet = Projectiles[Index];
        bool bAlive = GameProgress == ERMUCGameProgress::Running;
        double Remaining = FMath::Min(DeltaSeconds, MaxLifetimeSeconds - Pellet.Age);
        while (bAlive && Remaining > UE_SMALL_NUMBER)
        {
            const double Step = FMath::Min(Remaining, MaxStepSeconds);
            const FVector End = Pellet.Position + Pellet.Velocity * Step + Gravity * (.5 * Step * Step);
            FCollisionQueryParams Query(SCENE_QUERY_STAT(RMSimRMUCProjectile), true);
            Query.bReturnPhysicalMaterial = true;
            // Let a reflected pellet hit its own vehicle. Ignore the muzzle carrier only just after emission.
            if (Pellet.BounceCount == 0 && Pellet.Age < .02)
            {
                if (AVehicleRig* Ignored = Pellet.ShooterRig.Get())
                    Query.AddIgnoredActor(Ignored);
                else
                    Query.AddIgnoredActor(VehicleFor(Pellet.bFromRed ? FieldTeam::Red : FieldTeam::Blue));
            }
            FHitResult Hit;
            if (!GetWorld()->SweepSingleByChannel(Hit, Pellet.Position, End, FQuat::Identity,
                ProjectileChannel, Shape, Query))
            {
                Pellet.Position = End;
                Pellet.Velocity += Gravity * Step;
                Pellet.Age += Step;
                Remaining -= Step;
                continue;
            }

#if WITH_DEV_AUTOMATION_TESTS
            static const bool bTraceProjectiles = FParse::Param(FCommandLine::Get(), TEXT("RefereeProjectileTrace"));
            if (bTraceProjectiles && Pellet.BounceCount == 0)
                UE_LOG(LogRMSim, Display, TEXT("RMUC_PROJECTILE_SURFACE team=%s actor=%s component=%s start_overlap=%d from=%s impact=%s normal=%s"),
                    Pellet.bFromRed ? TEXT("red") : TEXT("blue"), *GetNameSafe(Hit.GetActor()),
                    *GetNameSafe(Hit.GetComponent()), Hit.bStartPenetrating, *Pellet.Position.ToCompactString(),
                    *Hit.ImpactPoint.ToCompactString(), *Hit.ImpactNormal.ToCompactString());
#endif

            // Do not turn an overlap into a synthetic score or impact sound.
            if (Hit.bStartPenetrating || Hit.ImpactNormal.IsNearlyZero())
            {
                bAlive = false;
                break;
            }
            const double TimeToHit = Step * FMath::Clamp(double(Hit.Time), 0., 1.);
            const FVector Incoming = Pellet.Velocity + Gravity * TimeToHit;
            const FVector Normal = Hit.ImpactNormal.GetSafeNormal();
            const UPrimitiveComponent* Surface = Hit.GetComponent();
            const FVector SurfaceVelocity = Surface ? Surface->GetComponentVelocity() : FVector::ZeroVector;
            const FVector Relative = Incoming - SurfaceVelocity;
            const double ClosingSpeed = -FVector::DotProduct(Relative, Normal);
            if (ClosingSpeed <= 0.)
            {
                bAlive = false;
                break;
            }

            const EProjectileHit Result = ApplyProjectileDamage(Pellet, Hit, ClosingSpeed);
            Pellet.bDamageCredited |= Result != EProjectileHit::None;
            static const bool bTracePhysicalAudio = FParse::Param(FCommandLine::Get(), TEXT("RefereePhysicalAudioTrace"));
            const bool bHumanRelevantImpact = bTracePhysicalAudio ||
                (IsLocalHumanVehicleSeat() && (Pellet.ShooterRig.Get() == Rig || Hit.GetActor() == Rig));
            if (bHumanRelevantImpact)
            {
                URMUCPhysicalAudio::PlayImpact(GetWorld(), Hit, ClosingSpeed, Result == EProjectileHit::Armor);
            }
            // Reflect the normal component and preserve only part of the tangential motion.
            const FVector Tangent = Relative + ClosingSpeed * Normal;
            Pellet.Velocity = SurfaceVelocity + TangentRetention * Tangent + NormalRestitution * ClosingSpeed * Normal;
            Pellet.Position = Hit.Location + ContactSkinCm * Normal;
            // Consume a small interval on a zero-time hit to keep corner contacts bounded.
            const double Consumed = FMath::Max(TimeToHit, .0001);
            Pellet.Age += Consumed;
            Remaining -= Consumed;
            bAlive = ++Pellet.BounceCount <= MaxBounces && Pellet.Velocity.SizeSquared() > FMath::Square(RestSpeedCmS);
        }

        if (!bAlive || Pellet.Age >= MaxLifetimeSeconds - UE_SMALL_NUMBER)
        {
            if (auto* Light = Pellet.Light.Get()) Light->DestroyComponent();
            if (Pellet.Visual) Pellet.Visual->DestroyComponent();
            Projectiles.RemoveAtSwap(Index);
        }
        else if (Pellet.Visual)
        {
            Pellet.Visual->SetWorldLocation(Pellet.Position);
        }
    }
}
