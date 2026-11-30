#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

// RMUC 2027 V1.0.0 §§3.2.1, 4.3.2.2, 5.1.1, 7.2.2.3 Autonomous Micro-Aerial System
// - 4 autonomous micro-quadcopters per team stationed on the central Hangar Platform (X=±1.034m, Y=±1.032m, Z=1.600m ROS)
// - 4 Wh battery per drone, automated RTB + hangar battery swap/recharge + multi-sortie relaunch
// - 6-DOF quadcopter thrust/tilt/drag dynamics
// - 200 raw impact damage against enemy Outpost middle armor or unprotected Base armor (NEVER dart detector or rune)
// - R47 (no takeoff pre-match), R48 (out-of-arena red card), R49 (uncontrolled crash red card)

enum class ERMUCAerialState : uint8_t
{
    DockedReady = 0,
    Takeoff = 1,
    OrbitPatrol = 2,
    DiveApproach = 3,
    DiveStrike = 4,
    PullUp = 5,
    ReturningToBase = 6,
    Recharging = 7,
    GroundedR48 = 8,
    GroundedR49 = 9
};

struct FRMUCAerialVec3
{
    double X = 0.0;
    double Y = 0.0;
    double Z = 0.0;

    FRMUCAerialVec3 operator+(const FRMUCAerialVec3& O) const { return { X + O.X, Y + O.Y, Z + O.Z }; }
    FRMUCAerialVec3 operator-(const FRMUCAerialVec3& O) const { return { X - O.X, Y - O.Y, Z - O.Z }; }
    FRMUCAerialVec3 operator*(double S) const { return { X * S, Y * S, Z * S }; }
    double SizeSq() const { return X * X + Y * Y + Z * Z; }
    double Size() const { return std::sqrt(SizeSq()); }
    double Size2D() const { return std::sqrt(X * X + Y * Y); }
};

struct FRMUCAerialImpactEvent
{
    bool bAttackerRed = true;
    int DroneIndex = 0; // 0..3
    bool bHitOutpost = true;
    int RawDamage = 200;
    FRMUCAerialVec3 ImpactPosUeCm{};
};

struct FRMUCAerialPenaltyEvent
{
    bool bTeamRed = true;
    int DroneIndex = 0;
    bool bIsR48OutOfBounds = true; // false => R49 crash/instability
};

struct FRMUCAerialFieldTargets
{
    bool bRedOutpostAlive = true;
    bool bBlueOutpostAlive = true;
    bool bRedBaseProtected = true;
    bool bBlueBaseProtected = true;
    bool bRedBaseAlive = true;
    bool bBlueBaseAlive = true;
    // All target positions in UE centimetres (X forward Red+, Y right Blue/Red mirror, Z up)
    FRMUCAerialVec3 RedOutpostArmorCm{ 309.96, -389.49, 148.0 };
    FRMUCAerialVec3 BlueOutpostArmorCm{ -309.96, 389.49, 148.0 };
    std::array<FRMUCAerialVec3, 3> RedBaseArmorCm{{
        { 1146.24,   0.02, 106.53 },
        { 1164.51,  10.31, 106.94 },
        { 1164.56, -10.42, 106.88 }
    }};
    std::array<FRMUCAerialVec3, 3> BlueBaseArmorCm{{
        { -1146.40,  -0.02, 106.53 },
        { -1164.67, -10.31, 106.94 },
        { -1164.72,  10.42, 106.88 }
    }};
};

struct FRMUCAerialDrone
{
    bool bRed = true;
    int SlotIndex = 0; // 0..3
    ERMUCAerialState State = ERMUCAerialState::DockedReady;

    // 6-DOF kinematics in UE centimetres & metres/second
    FRMUCAerialVec3 PosCm{};
    FRMUCAerialVec3 VelMps{};
    double RollRad = 0.0;
    double PitchRad = 0.0;
    double YawRad = 0.0;
    double Throttle01 = 0.0;
    double RotorRpm01 = 0.0;
    double RotorPhaseRad = 0.0;

    // 4 Wh battery & sortie telemetry
    double BatteryWh = 4.0;
    double StateTimerSec = 0.0;
    double LaunchDelaySec = 2.0;
    double AttackCooldownSec = 0.0;
    double OrbitAngleRad = 0.0;
    double CruiseAltCm = 300.0;
    bool bTargetingOutpost = true;
    int BaseFaceIdx = 0;
    double ImpactFlashSec = 0.0;
    int HitsLanded = 0;
    int StrikeAttempts = 0;
    int SortieCount = 0;

    bool IsGrounded() const
    {
        return State == ERMUCAerialState::GroundedR48 || State == ERMUCAerialState::GroundedR49;
    }

    bool IsAirborne() const
    {
        return State == ERMUCAerialState::Takeoff || State == ERMUCAerialState::OrbitPatrol ||
            State == ERMUCAerialState::DiveApproach || State == ERMUCAerialState::DiveStrike ||
            State == ERMUCAerialState::PullUp || State == ERMUCAerialState::ReturningToBase;
    }

    double BatteryFraction() const { return std::clamp(BatteryWh / 4.0, 0.0, 1.0); }
};

class FRMUCAerialSystemRules
{
public:
    static constexpr int DronesPerTeam = 4;
    static constexpr double BatteryCapacityWh = 4.0;
    static constexpr double RtbBatteryFraction = 0.22;     // Auto-RTB at <= 22% (0.88 Wh)
    static constexpr double RechargeDurationSec = 16.0;    // Automated hangar battery swap / recharge
    static constexpr int ImpactRawDamage = 200;            // RMUC 2027 Table 5-2
    static constexpr double ImpactSuccessProbability = 0.22; // Strict <= 25% armor-trigger impact registration per dive
    static constexpr double HangarYawDeg = 45.0;           // Exact CAD platform rotation (centre_platform.npz)
    static constexpr double CadInnerDeckHalfCm = 18.0;     // 36.0 x 36.0 cm inner flat deck in 45-deg local frame
    static constexpr double CadOuterLipHalfCm = 20.8;      // 41.6 x 41.6 cm outer raised lip in 45-deg local frame
    static constexpr double HangarBaseHalfCm = 17.8;       // 35.6 x 35.6 cm hangar base (edge-to-edge, corner-to-corner inside pad)
    static constexpr double BayOffsetLocalCm = 8.6;        // 2x2 bay centers (±8.6, ±8.6) cm in 45-deg hangar frame
    static constexpr double DroneMaxOuterHalfSpanCm = 6.4; // Scaled micro-quad outer contour (including full shrouds) <= 15.0cm < 18.0cm
    static constexpr double ArenaHalfXCm = 1390.0;         // R48 boundary X
    static constexpr double ArenaHalfYCm = 755.0;          // R48 boundary Y
    static constexpr double ArenaCeilingCm = 480.0;        // R48 ceiling

    // Official CAD Hangar Platform deck centers (measured from centre_platform.npz: ±1.0324m, ±1.0324m, Z=1.6000m ROS)
    // Converted to UE cm (UE_X = ROS_X*100, UE_Y = -ROS_Y*100, UE_Z = ROS_Z*100)
    static FRMUCAerialVec3 HangarCenterCm(bool bRed)
    {
        return bRed ? FRMUCAerialVec3{ 103.24, -103.24, 160.0 } : FRMUCAerialVec3{ -103.24, 103.24, 160.0 };
    }

    // 2x2 Docking Bay pad centers in 45-deg rotated hangar frame (strictly inside CAD inner flat deck ±18.0 cm)
    static FRMUCAerialVec3 BayDockPosCm(bool bRed, int SlotIndex)
    {
        const FRMUCAerialVec3 C = HangarCenterCm(bRed);
        const double LX = (SlotIndex % 2 == 0) ? -BayOffsetLocalCm : BayOffsetLocalCm;
        const double LY = (SlotIndex < 2) ? -BayOffsetLocalCm : BayOffsetLocalCm;
        static constexpr double Cos45 = 0.7071067811865475244;
        static constexpr double Sin45 = 0.7071067811865475244;
        const double WX = LX * Cos45 - LY * Sin45;
        const double WY = LX * Sin45 + LY * Cos45;
        // Hangar deck top at +2.4 cm + drone landing skid clearance +2.4 cm = +4.8 cm above Z=160.0 cm
        return { C.X + WX, C.Y + WY, C.Z + 4.8 };
    }

    struct FTeamAerial
    {
        std::array<FRMUCAerialDrone, DronesPerTeam> Drones{};
    };

    std::array<FTeamAerial, 2> Teams{};
    uint64_t StrikeRngState = 0x9E3779B97F4A7C15ULL;

    bool RollImpactSuccess()
    {
        uint64_t Z = (StrikeRngState += 0x9E3779B97F4A7C15ULL);
        Z = (Z ^ (Z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        Z = (Z ^ (Z >> 27)) * 0x94D049BB133111EBULL;
        Z ^= (Z >> 31);
        const double U01 = static_cast<double>(Z >> 11) * (1.0 / 9007199254740992.0);
        return U01 < ImpactSuccessProbability;
    }

    void Reset(uint64_t RngSeed = 0x2027A31A5EED1234ULL)
    {
        StrikeRngState = (RngSeed != 0) ? RngSeed : 0x9E3779B97F4A7C15ULL;
        static constexpr double DockYawRadRed = -2.356194490192345; // -135 deg (aligned with 45-deg hangar edges)
        static constexpr double DockYawRadBlue = 0.7853981633974483; // +45 deg
        for (int T = 0; T < 2; ++T)
        {
            const bool bRed = (T == 0);
            for (int I = 0; I < DronesPerTeam; ++I)
            {
                FRMUCAerialDrone& D = Teams[T].Drones[I];
                D = {};
                D.bRed = bRed;
                D.SlotIndex = I;
                D.State = ERMUCAerialState::DockedReady;
                D.PosCm = BayDockPosCm(bRed, I);
                D.YawRad = bRed ? DockYawRadRed : DockYawRadBlue;
                D.BatteryWh = BatteryCapacityWh;
                // Staggered autonomous launch schedule after 07:00 match start (balanced pace)
                static constexpr double StaggerSec[DronesPerTeam] = { 2.5, 8.0, 14.0, 21.0 };
                D.LaunchDelaySec = StaggerSec[I];
                D.CruiseAltCm = 275.0 + I * 32.0; // Distinct altitude bands 2.75m..3.71m
                D.OrbitAngleRad = (bRed ? 0.0 : 3.141592653589793) + I * 1.5707963;
                D.BaseFaceIdx = I % 3;
            }
        }
    }

    // Direct test / safety red-card injection helpers
    void EnforceR48IfOutOfBounds(FRMUCAerialDrone& D, std::array<FRMUCAerialPenaltyEvent, 8>& OutPenalties, int& OutPenaltyCount)
    {
        if (!D.IsAirborne()) return;
        if (std::abs(D.PosCm.X) > ArenaHalfXCm || std::abs(D.PosCm.Y) > ArenaHalfYCm || D.PosCm.Z > ArenaCeilingCm)
        {
            D.State = ERMUCAerialState::GroundedR48;
            D.VelMps = {};
            D.Throttle01 = 0.0;
            D.RotorRpm01 = 0.0;
            if (OutPenaltyCount < 8)
            {
                OutPenalties[OutPenaltyCount++] = { D.bRed, D.SlotIndex, true };
            }
        }
    }

    void EnforceR49IfCrashed(FRMUCAerialDrone& D, std::array<FRMUCAerialPenaltyEvent, 8>& OutPenalties, int& OutPenaltyCount)
    {
        if (!D.IsAirborne()) return;
        const bool bExtremeTilt = std::abs(D.RollRad) > 1.32 || std::abs(D.PitchRad) > 1.32;
        const bool bGroundCrash = D.PosCm.Z < 12.0 && D.State != ERMUCAerialState::ReturningToBase;
        if (bExtremeTilt || bGroundCrash)
        {
            D.State = ERMUCAerialState::GroundedR49;
            D.VelMps = {};
            D.Throttle01 = 0.0;
            D.RotorRpm01 = 0.0;
            if (OutPenaltyCount < 8)
            {
                OutPenalties[OutPenaltyCount++] = { D.bRed, D.SlotIndex, false };
            }
        }
    }

    void Step(double DeltaSeconds, bool bMatchRunning, const FRMUCAerialFieldTargets& Targets,
        std::array<FRMUCAerialImpactEvent, 8>& OutImpacts, int& OutImpactCount,
        std::array<FRMUCAerialPenaltyEvent, 8>& OutPenalties, int& OutPenaltyCount)
    {
        OutImpactCount = 0;
        OutPenaltyCount = 0;
        if (DeltaSeconds <= 0.0) return;

        // R47: No rotor spin or takeoff before 07:00 match start
        if (!bMatchRunning)
        {
            for (auto& Team : Teams)
            {
                for (FRMUCAerialDrone& D : Team.Drones)
                {
                    if (!D.IsGrounded())
                    {
                        D.Throttle01 = 0.0;
                        D.RotorRpm01 = std::max(0.0, D.RotorRpm01 - DeltaSeconds * 2.5);
                        D.RollRad *= std::exp(-6.0 * DeltaSeconds);
                        D.PitchRad *= std::exp(-6.0 * DeltaSeconds);
                    }
                }
            }
            return;
        }

        for (int T = 0; T < 2; ++T)
        {
            const bool bRed = (T == 0);
            FTeamAerial& Team = Teams[T];
            const bool bEnemyOutpostAlive = bRed ? Targets.bBlueOutpostAlive : Targets.bRedOutpostAlive;
            const bool bEnemyBaseProtected = bRed ? Targets.bBlueBaseProtected : Targets.bRedBaseProtected;
            const bool bEnemyBaseAlive = bRed ? Targets.bBlueBaseAlive : Targets.bRedBaseAlive;
            const FRMUCAerialVec3& EnemyOutpostCm = bRed ? Targets.BlueOutpostArmorCm : Targets.RedOutpostArmorCm;
            const auto& EnemyBaseFaces = bRed ? Targets.BlueBaseArmorCm : Targets.RedBaseArmorCm;

            for (int I = 0; I < DronesPerTeam; ++I)
            {
                FRMUCAerialDrone& D = Team.Drones[I];
                D.StateTimerSec += DeltaSeconds;
                D.AttackCooldownSec = std::max(0.0, D.AttackCooldownSec - DeltaSeconds);
                D.ImpactFlashSec = std::max(0.0, D.ImpactFlashSec - DeltaSeconds);

                if (D.IsGrounded())
                {
                    D.RotorRpm01 = std::max(0.0, D.RotorRpm01 - DeltaSeconds * 4.0);
                    D.Throttle01 = 0.0;
                    continue;
                }

                const FRMUCAerialVec3 DockCm = BayDockPosCm(bRed, I);

                // Docked / Recharging state transitions
                if (D.State == ERMUCAerialState::DockedReady)
                {
                    D.PosCm = DockCm;
                    D.VelMps = {};
                    D.RollRad = 0.0;
                    D.PitchRad = 0.0;
                    D.Throttle01 = 0.0;
                    D.RotorRpm01 = std::max(0.0, D.RotorRpm01 - DeltaSeconds * 2.5);
                    if (D.StateTimerSec >= D.LaunchDelaySec)
                    {
                        D.State = ERMUCAerialState::Takeoff;
                        D.StateTimerSec = 0.0;
                        D.AttackCooldownSec = 7.0 + I * 2.5;
                        ++D.SortieCount;
                    }
                    continue;
                }

                if (D.State == ERMUCAerialState::Recharging)
                {
                    D.PosCm = DockCm;
                    D.VelMps = {};
                    D.RollRad = 0.0;
                    D.PitchRad = 0.0;
                    D.YawRad = bRed ? -2.356194490192345 : 0.7853981633974483;
                    D.Throttle01 = 0.0;
                    D.RotorRpm01 = std::max(0.0, D.RotorRpm01 - DeltaSeconds * 3.0);
                    D.BatteryWh = std::min(BatteryCapacityWh, D.BatteryWh + (BatteryCapacityWh / RechargeDurationSec) * DeltaSeconds);
                    if (D.BatteryWh >= BatteryCapacityWh - 1e-4)
                    {
                        D.BatteryWh = BatteryCapacityWh;
                        D.State = ERMUCAerialState::DockedReady;
                        D.StateTimerSec = 0.0;
                        D.LaunchDelaySec = 3.0;
                    }
                    continue;
                }

                // Airborne: 4 Wh battery consumption scaled by flight regime
                // Hover/patrol ~185W-eq gameplay drain (~65-75s active sortie per 4Wh pack), dive ~280W-eq
                const double PowerScaleW = (D.State == ERMUCAerialState::DiveStrike || D.State == ERMUCAerialState::PullUp)
                    ? 280.0 : (175.0 + 70.0 * D.Throttle01);
                D.BatteryWh = std::max(0.0, D.BatteryWh - (PowerScaleW * DeltaSeconds) / 3600.0);

                // Trigger autonomous RTB strictly on low battery (<= 22%); no operator recall toggle
                if (D.BatteryFraction() <= RtbBatteryFraction &&
                    D.State != ERMUCAerialState::ReturningToBase)
                {
                    D.State = ERMUCAerialState::ReturningToBase;
                    D.StateTimerSec = 0.0;
                }

                // Emergency depleted battery -> forced gentle descent / R49 if away from hangar
                if (D.BatteryWh <= 1e-5)
                {
                    const double DistHangarCm = (D.PosCm - DockCm).Size2D();
                    if (DistHangarCm < 120.0)
                    {
                        D.State = ERMUCAerialState::Recharging;
                        D.PosCm = DockCm;
                        D.VelMps = {};
                        D.StateTimerSec = 0.0;
                        continue;
                    }
                    D.State = ERMUCAerialState::GroundedR49;
                    D.VelMps = {};
                    D.Throttle01 = 0.0;
                    D.RotorRpm01 = 0.0;
                    if (OutPenaltyCount < 8) OutPenalties[OutPenaltyCount++] = { bRed, I, false };
                    continue;
                }

                // Select target waypoint & speed profile by flight state
                FRMUCAerialVec3 GoalCm = D.PosCm;
                double MaxSpeedMps = 4.2;
                double KpPos = 1.8;

                const bool bHasLegalTarget = bEnemyOutpostAlive || (!bEnemyBaseProtected && bEnemyBaseAlive);
                auto ComputeStrikeTarget = [&]() -> FRMUCAerialVec3
                {
                    if (D.bTargetingOutpost && bEnemyOutpostAlive) return EnemyOutpostCm;
                    if (!bEnemyBaseProtected && bEnemyBaseAlive) return EnemyBaseFaces[D.BaseFaceIdx % 3];
                    return EnemyOutpostCm;
                };

                if (D.State == ERMUCAerialState::Takeoff)
                {
                    GoalCm = { DockCm.X + (bRed ? -35.0 : 35.0), DockCm.Y, D.CruiseAltCm };
                    MaxSpeedMps = 2.6;
                    if (D.PosCm.Z >= D.CruiseAltCm - 18.0 && D.StateTimerSec >= 1.2)
                    {
                        D.State = ERMUCAerialState::OrbitPatrol;
                        D.StateTimerSec = 0.0;
                    }
                }
                else if (D.State == ERMUCAerialState::OrbitPatrol)
                {
                    // Graceful figure-8 / wide orbital patrol over battlefield
                    D.OrbitAngleRad += DeltaSeconds * (0.48 + 0.06 * I);
                    const double SideBiasX = bRed ? -260.0 : 260.0; // Bias toward enemy half
                    const double OrbitRx = 520.0 + I * 75.0;
                    const double OrbitRy = 340.0 + (I % 2) * 110.0;
                    GoalCm = {
                        std::clamp(SideBiasX + std::cos(D.OrbitAngleRad) * OrbitRx, -1120.0, 1120.0),
                        std::clamp(std::sin(D.OrbitAngleRad * 1.5) * OrbitRy, -560.0, 560.0),
                        D.CruiseAltCm + 18.0 * std::sin(D.OrbitAngleRad * 2.0)
                    };
                    MaxSpeedMps = 4.6;

                    // Transition to attack dive when cooldown ready and a legal armor target exists
                    if (bHasLegalTarget && D.AttackCooldownSec <= 0.0 && D.BatteryFraction() > 0.34)
                    {
                        D.bTargetingOutpost = bEnemyOutpostAlive;
                        D.BaseFaceIdx = (D.BaseFaceIdx + 1) % 3;
                        D.State = ERMUCAerialState::DiveApproach;
                        D.StateTimerSec = 0.0;
                    }
                }
                else if (D.State == ERMUCAerialState::DiveApproach)
                {
                    if ((D.bTargetingOutpost && !bEnemyOutpostAlive) ||
                        (!D.bTargetingOutpost && (bEnemyBaseProtected || !bEnemyBaseAlive)))
                    {
                        D.State = ERMUCAerialState::OrbitPatrol;
                        D.StateTimerSec = 0.0;
                    }
                    else
                    {
                        const FRMUCAerialVec3 StrikePt = ComputeStrikeTarget();
                        // Line up 2.4m standoff & +1.6m above target armor before committing to dive
                        const double ApproachSignX = D.bTargetingOutpost ? (bRed ? 1.0 : -1.0) : (bRed ? 1.0 : -1.0);
                        const double OffsetY = (I % 2 == 0) ? -90.0 : 90.0;
                        GoalCm = {
                            std::clamp(StrikePt.X + ApproachSignX * 220.0, -1180.0, 1180.0),
                            std::clamp(StrikePt.Y + OffsetY, -580.0, 580.0),
                            StrikePt.Z + 175.0
                        };
                        MaxSpeedMps = 5.4;
                        if ((D.PosCm - GoalCm).Size() < 85.0 || D.StateTimerSec > 5.5)
                        {
                            D.State = ERMUCAerialState::DiveStrike;
                            D.StateTimerSec = 0.0;
                        }
                    }
                }
                else if (D.State == ERMUCAerialState::DiveStrike)
                {
                    const bool bTargetValid = D.bTargetingOutpost ? bEnemyOutpostAlive : (!bEnemyBaseProtected && bEnemyBaseAlive);
                    if (!bTargetValid || D.StateTimerSec > 4.0)
                    {
                        D.State = ERMUCAerialState::PullUp;
                        D.StateTimerSec = 0.0;
                    }
                    else
                    {
                        const FRMUCAerialVec3 StrikePt = ComputeStrikeTarget();
                        GoalCm = StrikePt;
                        MaxSpeedMps = 5.8;
                        KpPos = 3.0;
                        const double DistToArmorCm = (D.PosCm - StrikePt).Size();
                        // RMUC 2027 Table 5-1/5-2: Contact + impulse threshold check + <=25% impact registration probability
                        if (DistToArmorCm <= 46.0)
                        {
                            const double ImpactSpeedMps = D.VelMps.Size();
                            if (ImpactSpeedMps >= 3.0)
                            {
                                ++D.StrikeAttempts;
                                if (RollImpactSuccess() && OutImpactCount < 8)
                                {
                                    OutImpacts[OutImpactCount++] = { bRed, I, D.bTargetingOutpost, ImpactRawDamage, StrikePt };
                                    ++D.HitsLanded;
                                    D.ImpactFlashSec = 0.65;
                                }
                            }
                            // Physical rebound & immediate climb-out with reduced attack cadence
                            const FRMUCAerialVec3 Away = (D.PosCm - StrikePt);
                            const double AwayLen = std::max(1.0, Away.Size());
                            D.VelMps = { (Away.X / AwayLen) * 2.2, (Away.Y / AwayLen) * 2.2, 3.6 };
                            D.State = ERMUCAerialState::PullUp;
                            D.StateTimerSec = 0.0;
                            D.AttackCooldownSec = 16.0 + I * 2.5;
                        }
                    }
                }
                else if (D.State == ERMUCAerialState::PullUp)
                {
                    GoalCm = {
                        std::clamp(D.PosCm.X + (bRed ? 160.0 : -160.0), -1140.0, 1140.0),
                        std::clamp(D.PosCm.Y, -560.0, 560.0),
                        D.CruiseAltCm + 30.0
                    };
                    MaxSpeedMps = 5.0;
                    if (D.PosCm.Z >= D.CruiseAltCm - 25.0 || D.StateTimerSec >= 2.2)
                    {
                        D.State = ERMUCAerialState::OrbitPatrol;
                        D.StateTimerSec = 0.0;
                    }
                }
                else if (D.State == ERMUCAerialState::ReturningToBase)
                {
                    const double HorizDistCm = (D.PosCm - DockCm).Size2D();
                    if (HorizDistCm > 38.0)
                    {
                        // Cruise back above hangar bay at safe altitude first
                        GoalCm = { DockCm.X, DockCm.Y, std::max(D.CruiseAltCm - 40.0, DockCm.Z + 85.0) };
                        MaxSpeedMps = 5.2;
                    }
                    else
                    {
                        // Smooth vertical flare & precision descent into docking bay
                        GoalCm = DockCm;
                        MaxSpeedMps = 1.6;
                        KpPos = 2.6;
                        if ((D.PosCm - DockCm).Size() <= 14.0)
                        {
                            D.PosCm = DockCm;
                            D.VelMps = {};
                            D.YawRad = bRed ? -2.356194490192345 : 0.7853981633974483;
                            D.State = (D.BatteryFraction() < 0.92) ? ERMUCAerialState::Recharging : ERMUCAerialState::DockedReady;
                            D.StateTimerSec = 0.0;
                            D.LaunchDelaySec = 3.0;
                            continue;
                        }
                    }
                }

                // 6-DOF Quadcopter Control + Inter-Drone Repulsion + Central Rune Pillar Avoidance
                FRMUCAerialVec3 ErrM = (GoalCm - D.PosCm) * 0.01;
                FRMUCAerialVec3 DesVelMps = ErrM * KpPos;
                if (D.State == ERMUCAerialState::DiveStrike)
                {
                    // Commit straight through the armor plane without P-braking before contact
                    const double ErrLen = ErrM.Size();
                    DesVelMps = (ErrLen > 1e-4) ? (ErrM * (MaxSpeedMps / ErrLen)) : FRMUCAerialVec3{};
                }
                const double DesSpeed = DesVelMps.Size();
                if (DesSpeed > MaxSpeedMps) DesVelMps = DesVelMps * (MaxSpeedMps / DesSpeed);

                // Central Energy Rune pillar avoidance (never hit the rune! §5.1.1)
                const double DistRune2D = std::hypot(D.PosCm.X, D.PosCm.Y) * 0.01;
                if (DistRune2D < 1.35 && D.PosCm.Z > 150.0 && D.PosCm.Z < 365.0 &&
                    D.State != ERMUCAerialState::ReturningToBase && D.State != ERMUCAerialState::Takeoff)
                {
                    const double InvR = 1.0 / std::max(0.15, DistRune2D);
                    const double Push = (1.35 - DistRune2D) * 3.5;
                    DesVelMps.X += (D.PosCm.X * 0.01 * InvR) * Push;
                    DesVelMps.Y += (D.PosCm.Y * 0.01 * InvR) * Push;
                }

                // Soft inter-drone separation across all airborne drones
                for (int OT = 0; OT < 2; ++OT)
                {
                    for (int OI = 0; OI < DronesPerTeam; ++OI)
                    {
                        if (OT == T && OI == I) continue;
                        const FRMUCAerialDrone& Other = Teams[OT].Drones[OI];
                        if (!Other.IsAirborne()) continue;
                        const FRMUCAerialVec3 SepM = (D.PosCm - Other.PosCm) * 0.01;
                        const double SepD = SepM.Size();
                        if (SepD < 0.95 && SepD > 1e-3)
                        {
                            const double Push = (0.95 - SepD) * 2.8 / SepD;
                            DesVelMps.X += SepM.X * Push;
                            DesVelMps.Y += SepM.Y * Push;
                            DesVelMps.Z += SepM.Z * Push * 0.5;
                        }
                    }
                }

                // Cascaded acceleration with quadratic aerodynamic drag
                FRMUCAerialVec3 AccelMps2 = (DesVelMps - D.VelMps) * 4.2;
                const double SpeedNow = D.VelMps.Size();
                AccelMps2 = AccelMps2 - D.VelMps * (0.08 * SpeedNow);
                const double MaxAccel = (D.State == ERMUCAerialState::DiveStrike) ? 14.0 : 9.5;
                const double AccMag = AccelMps2.Size();
                if (AccMag > MaxAccel) AccelMps2 = AccelMps2 * (MaxAccel / AccMag);

                D.VelMps = D.VelMps + AccelMps2 * DeltaSeconds;
                D.PosCm = D.PosCm + D.VelMps * (DeltaSeconds * 100.0);

                // Keep autonomous flight safely inside arena soft margins (manual/external tests can still trip R48)
                D.PosCm.Z = std::max(D.PosCm.Z, 45.0);

                // Check R48/R49 before attitude controller attempts to recover an already-flipped/out-of-bounds airframe
                EnforceR48IfOutOfBounds(D, OutPenalties, OutPenaltyCount);
                EnforceR49IfCrashed(D, OutPenalties, OutPenaltyCount);
                if (D.IsGrounded()) continue;

                // Realistic 6-DOF yaw & tilt attitude from thrust vector (nose pitches into velocity/accel!)
                const double HorizSpd = D.VelMps.Size2D();
                if (HorizSpd > 0.35)
                {
                    const double TargetYaw = std::atan2(D.VelMps.Y, D.VelMps.X);
                    double DeltaYaw = TargetYaw - D.YawRad;
                    while (DeltaYaw > 3.141592653589793) DeltaYaw -= 6.283185307179586;
                    while (DeltaYaw < -3.141592653589793) DeltaYaw += 6.283185307179586;
                    D.YawRad += DeltaYaw * std::min(1.0, DeltaSeconds * 6.5);
                }
                const double Cy = std::cos(D.YawRad), Sy = std::sin(D.YawRad);
                const double FwdAcc = AccelMps2.X * Cy + AccelMps2.Y * Sy;
                const double RightAcc = -AccelMps2.X * Sy + AccelMps2.Y * Cy;
                const double FwdVel = D.VelMps.X * Cy + D.VelMps.Y * Sy;
                const double DesPitch = std::clamp(-(FwdAcc * 0.048 + FwdVel * 0.036), -0.52, 0.42);
                const double DesRoll  = std::clamp(RightAcc * 0.055, -0.45, 0.45);
                const double AttAlpha = 1.0 - std::exp(-9.0 * DeltaSeconds);
                D.PitchRad += (DesPitch - D.PitchRad) * AttAlpha;
                D.RollRad  += (DesRoll  - D.RollRad)  * AttAlpha;

                const double ThrustG = std::hypot(AccelMps2.X, AccelMps2.Y, AccelMps2.Z + 9.81) / 9.81;
                D.Throttle01 = std::clamp(ThrustG * 0.48, 0.25, 1.0);
                D.RotorRpm01 = std::min(1.0, D.RotorRpm01 + DeltaSeconds * 4.5);
                D.RotorPhaseRad = std::fmod(D.RotorPhaseRad + DeltaSeconds * (42.0 + 38.0 * D.Throttle01), 6.283185307179586);

                EnforceR48IfOutOfBounds(D, OutPenalties, OutPenaltyCount);
                EnforceR49IfCrashed(D, OutPenalties, OutPenaltyCount);
            }
        }
    }
};
