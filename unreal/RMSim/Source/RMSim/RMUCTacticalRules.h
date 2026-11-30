#pragma once

#include <algorithm>
#include <array>
#include <cmath>

enum class ERMUCSentryStance
{
    Move = 0,
    Attack = 1,
    Defense = 2
};

struct FRMUCSentryStanceModifiers
{
    double BarrelCoolingPerSec = 10.0;
    double ChassisPowerLimitW = 150.0;
    int DefenceBonusPercent = 0;
    int VulnerabilityBonusPercent = 25;
};

// RoboMaster 2027 Auto Sentry Three-Stance Rules (5.0s switch cooldown)
inline FRMUCSentryStanceModifiers GetRMUCSentryStanceModifiers(ERMUCSentryStance Stance)
{
    switch (Stance)
    {
    case ERMUCSentryStance::Attack:
        // Attack: 100W chassis power, 30/s cooling, 0% defence, +25% vulnerability
        return {30.0, 100.0, 0, 25};
    case ERMUCSentryStance::Defense:
        // Defense: 100W chassis power, 10/s cooling, +25% defence, 0% vulnerability
        return {10.0, 100.0, 25, 0};
    case ERMUCSentryStance::Move:
    default:
        // Move (opening default): 150W chassis power, 10/s cooling, 0% defence, +25% vulnerability
        return {10.0, 150.0, 0, 25};
    }
}

struct FRMUCSentryStanceState
{
    static constexpr double SwitchCooldownSeconds = 5.0;

    ERMUCSentryStance Current = ERMUCSentryStance::Move;
    double CooldownRemainingSec = 0.0;

    void Reset()
    {
        Current = ERMUCSentryStance::Move;
        CooldownRemainingSec = 0.0;
    }

    void Step(double DeltaSeconds)
    {
        if (DeltaSeconds > 0.0)
        {
            CooldownRemainingSec = std::max(0.0, CooldownRemainingSec - DeltaSeconds);
        }
    }

    bool TrySwitch(ERMUCSentryStance Target)
    {
        if (Target == Current)
        {
            return true;
        }
        if (CooldownRemainingSec > 1e-6)
        {
            return false;
        }
        Current = Target;
        CooldownRemainingSec = SwitchCooldownSeconds;
        return true;
    }

    FRMUCSentryStanceModifiers Modifiers() const
    {
        return GetRMUCSentryStanceModifiers(Current);
    }
};

// Official RMUC 10Hz chassis overpower HP deduction (after 60J buffer energy is exhausted):
//   K = (P_r - P_l) / P_l
//   K <= 10%: 10% MaxHP/s | 10% < K <= 20%: 20% MaxHP/s | K > 20%: 40% MaxHP/s
inline double ComputeRMUCOverpowerDamagePerTick(
    double PowerW, double PowerLimitW, double BufferEnergyJ, int MaxHp)
{
    if (MaxHp <= 0 || PowerLimitW <= 0.0 || BufferEnergyJ > 1e-6 || PowerW <= PowerLimitW)
    {
        return 0.0;
    }
    const double Ratio = (PowerW - PowerLimitW) / PowerLimitW;
    const double TierRate = (Ratio <= 0.10) ? 0.10 : ((Ratio <= 0.20) ? 0.20 : 0.40);
    return static_cast<double>(MaxHp) * TierRate * 0.1;
}

// Closed-loop onboard chassis supercap/power governor (mirrors real RM chassis MCU firmware):
//   - Preserves full supercap burst spin/sprint when buffer energy >= 36 J
//   - Smoothly tapers allowable power between 36 J and 20 J to absorb wheel spin-down inertia
//   - Enforces strict recharge + inertial lead below 20 J so buffer energy NEVER burns to 0 J
//   - Prioritizes linear translation (navigation) first and trims gyro spin before scaling speed
inline void ApplyRMUCChassisPowerGovernor(
    double& InOutVxMps,
    double& InOutVyMps,
    double& InOutYawRadS,
    double PowerLimitW,
    double BufferEnergyJ,
    double MeasuredPowerW)
{
    if (PowerLimitW <= 12.0) return;
    constexpr double BaseIdleW = 12.0;
    constexpr double LinearCoeff = 11.5 * 0.35; // 4.025 W / (m/s)^2
    constexpr double YawCoeff = 1.8;            // 1.8 W / (rad/s)^2

    double TargetPowerW = PowerLimitW + 85.0; // Full burst budget when buffer >= 36 J
    if (BufferEnergyJ < 36.0)
    {
        if (BufferEnergyJ >= 20.0)
        {
            const double Alpha = std::clamp((BufferEnergyJ - 20.0) / 16.0, 0.0, 1.0);
            TargetPowerW = (PowerLimitW - 14.0) + Alpha * 69.0; // [Limit-14W .. Limit+55W]
        }
        else
        {
            const double Alpha = std::clamp(BufferEnergyJ / 20.0, 0.0, 1.0);
            const double FloorW = std::max(BaseIdleW + 10.0, PowerLimitW * 0.45);
            TargetPowerW = FloorW + Alpha * ((PowerLimitW - 14.0) - FloorW);
        }
        // Inertial lead compensation: when measured power is still above limit while buffer is low,
        // pull target down proactively so wheel deceleration completes before buffer approaches 0 J.
        if (BufferEnergyJ < 26.0 && MeasuredPowerW > PowerLimitW)
        {
            const double LeadW = 0.45 * (MeasuredPowerW - PowerLimitW);
            TargetPowerW = std::max(BaseIdleW + 6.0, TargetPowerW - LeadW);
        }
    }

    const double SpeedSq = InOutVxMps * InOutVxMps + InOutVyMps * InOutVyMps;
    const double LinearW = LinearCoeff * SpeedSq;
    const double YawW = YawCoeff * InOutYawRadS * InOutYawRadS;
    if (BaseIdleW + LinearW + YawW <= TargetPowerW)
    {
        return;
    }

    const double MechAvailW = std::max(0.0, TargetPowerW - BaseIdleW);
    if (LinearW <= MechAvailW)
    {
        const double MaxYaw = std::sqrt(std::max(0.0, MechAvailW - LinearW) / YawCoeff);
        InOutYawRadS = std::clamp(InOutYawRadS, -MaxYaw, MaxYaw);
    }
    else
    {
        InOutYawRadS = 0.0;
        const double MaxSpeed = std::sqrt(MechAvailW / LinearCoeff);
        const double Speed = std::sqrt(SpeedSq);
        if (Speed > 1e-6 && Speed > MaxSpeed)
        {
            const double Scale = MaxSpeed / Speed;
            InOutVxMps *= Scale;
            InOutVyMps *= Scale;
        }
    }
}

// Official RMUC 10Hz barrel overheat HP deduction while Q1 > Q0:
//   DeltaHP = MaxHP * 0.1 * (Q1 - Q0) / 250
inline double ComputeRMUCOverheatDamagePerTick(double BarrelHeat, double HeatLimit, int MaxHp)
{
    if (MaxHp <= 0 || HeatLimit <= 0.0 || BarrelHeat <= HeatLimit)
    {
        return 0.0;
    }
    return static_cast<double>(MaxHp) * 0.1 * (BarrelHeat - HeatLimit) / 250.0;
}

// Official RMUC immediate severe overheat HP deduction when Q1 >= 2 * Q0:
//   DeltaHP = MaxHP * (Q1 - 2*Q0) / 250 (with Q1 clamped back to 2*Q0)
inline double ComputeRMUCSevereOverheatDamage(double BarrelHeat, double HeatLimit, int MaxHp)
{
    if (MaxHp <= 0 || HeatLimit <= 0.0 || BarrelHeat < 2.0 * HeatLimit)
    {
        return 0.0;
    }
    return static_cast<double>(MaxHp) * (BarrelHeat - 2.0 * HeatLimit) / 250.0;
}

// Official RMUC respawn progress bar duration:
//   round(10 + (420 - remain_sec) / 10 + 20 * buyback_count)
inline double ComputeRMUCRespawnDurationSeconds(double MatchElapsedSeconds, int BuybackCount)
{
    const double Elapsed = std::clamp(MatchElapsedSeconds, 0.0, 420.0);
    const int Buybacks = std::max(0, BuybackCount);
    return std::round(10.0 + (Elapsed + 1e-9) / 10.0 + 20.0 * static_cast<double>(Buybacks));
}

// RMUC 2027 §§5.3.2, 5.4.1 and 5.6.1.
struct FRMUCRespawnRules
{
    static constexpr double NaturalShieldSeconds = 30.0;
    static constexpr double NaturalMinimumShieldSeconds = 10.0;
    static constexpr double PaidProtectionSeconds = 3.0;
    static constexpr double PaidPowerSeconds = 4.0;

    static int SpawnHp(int MaxHp, bool bPaid)
    {
        return bPaid ? MaxHp : std::max(1, static_cast<int>(std::round(MaxHp * 0.10)));
    }

    static int ProgressPerSecond(bool bAtOwnSupply, int OwnBaseHp)
    {
        return (bAtOwnSupply || OwnBaseHp < 4000) ? 4 : 1;
    }

    static double ShieldAfterGainCard(double Remaining, bool bPaid)
    {
        if (bPaid) return Remaining;
        return std::max(0.0, Remaining - (NaturalShieldSeconds - NaturalMinimumShieldSeconds));
    }

    static double PowerLimit(double BaseLimit, double PaidPowerRemaining)
    {
        return PaidPowerRemaining > 0.0 ? std::min(2.0 * BaseLimit, 200.0) : BaseLimit;
    }

    static int PaidCost(double MatchElapsedSeconds, int Level)
    {
        const double Elapsed = std::max(0.0, MatchElapsedSeconds - 1e-9);
        return static_cast<int>(std::ceil(Elapsed / 60.0)) * 80 + Level * 20;
    }
};

// Shared team economy pool (Red = 0, Blue = 1)
struct FRMUCSharedEconomy
{
    std::array<int, 2> Gold{800, 800};

    void Reset(int InitialGold = 800) { Gold = {InitialGold, InitialGold}; }
    int Get(bool bRed) const { return Gold[bRed ? 0 : 1]; }
    void Add(bool bRed, int Amount)
    {
        int& Wallet = Gold[bRed ? 0 : 1];
        Wallet = std::clamp(Wallet + Amount, 0, 9999);
    }
    bool Spend(bool bRed, int Cost)
    {
        int& Wallet = Gold[bRed ? 0 : 1];
        if (Cost < 0 || Wallet < Cost) return false;
        Wallet -= Cost;
        return true;
    }
};

// RMUC 2027 V1.0.0 §5.7.4 Radar marking, vulnerability, double-vulnerability & 3-level EM jammer rules
// (Red = 0, Blue = 1). Note: §5.2 Adaptive Armor is explicitly deferred per roadmap record (2026-11-30).
enum class ERMUCRadarSampleQuality : uint8_t
{
    Miss = 0,         // Occluded / d >= 1.6m / interrupted 0.5s: x = min(0, x) - 0.8
    SemiAccurate = 1, // Far or evasive LOS (0.8m <= d < 1.6m):   x = max(0, x) + 0.5
    Accurate = 2      // Clear close/mid LOS (d < 0.8m):          x = max(0, x) + 1.0
};

struct FRMUCRadarRules
{
    static constexpr double MaxProgress = 150.0;
    static constexpr double FriendlyRevealThreshold = 50.0;
    static constexpr double EnemyMarkThreshold = 100.0;
    static constexpr double EnemyHighVulnThreshold = 120.0;
    static constexpr double MaxPositiveSlope = 5.5;
    static constexpr double MaxNegativeSlope = -9.0;
    static constexpr double DoubleVulnChargeSeconds = 60.0;
    static constexpr double DoubleVulnDurationSeconds = 30.0;
    static constexpr int MaxDoubleVulnCharges = 2;
    static constexpr int MaxJammerLevel = 3;
    static constexpr double JammerUpgradeCooldownSeconds = 15.0;
    static constexpr double CounterFailCooldownSeconds = 10.0;
    static constexpr double CounterProtectionSeconds = 15.0;
    static constexpr int MaxTrackedRobotNumber = 10; // Supports robot numbers 1..10

    struct FRobotTrack
    {
        double Progress = 0.0; // P in [0, 150]
        double Slope = 0.0;    // x
        bool bVisibleLastScan = false;
    };

    struct FTeamRadar
    {
        // Indexed by RobotNumber (0..10): EnemyTracks tracks opposing robots; FriendlyTracks tracks own robots.
        std::array<FRobotTrack, MaxTrackedRobotNumber + 1> EnemyTracks{};
        std::array<FRobotTrack, MaxTrackedRobotNumber + 1> FriendlyTracks{};
        double DoubleVulnAccumSec = 0.0;    // 0..60s cumulative time enemy suffers effective radar vulnerability
        int DoubleVulnCharges = 0;          // Available unspent charges (0..2)
        int TotalDoubleVulnEarned = 0;      // Lifetime earned cap = 2 per match
        int DoubleVulnUsed = 0;             // Lifetime triggered count (0..2)
        double ActiveDoubleVulnSec = 0.0;   // >0 => enemy radar vulnerability doubled (30% / 40%)
        int JammerLevel = 0;                // 0..3 EM interference wave level
        double JammerCooldownSec = 0.0;     // Cooldown between wave launches / after being shattered
        double CounterCooldownSec = 0.0;    // Cooldown after a failed/aborted decryption attempt
    };

    std::array<FTeamRadar, 2> Teams{};

    void Reset() { Teams = {}; }

    static bool IsValidRobotNumber(int RobotNumber)
    {
        return RobotNumber >= 1 && RobotNumber <= MaxTrackedRobotNumber;
    }

    // Record one 0.5s radar sample for either an enemy target (P in [0,150]) or friendly robot (P >= 50 self-tag).
    // Returns true if an enemy robot crossed P >= 100 from below on this sample.
    bool RecordSample(bool bRadarRed, bool bTargetIsEnemy, int RobotNumber, ERMUCRadarSampleQuality Quality)
    {
        if (!IsValidRobotNumber(RobotNumber)) return false;
        FTeamRadar& T = Teams[bRadarRed ? 0 : 1];
        FRobotTrack& Track = bTargetIsEnemy ? T.EnemyTracks[RobotNumber] : T.FriendlyTracks[RobotNumber];
        const double PrevP = Track.Progress;
        if (Quality == ERMUCRadarSampleQuality::Accurate)
        {
            Track.Slope = std::min(MaxPositiveSlope, std::max(0.0, Track.Slope) + 1.0);
            Track.bVisibleLastScan = true;
        }
        else if (Quality == ERMUCRadarSampleQuality::SemiAccurate)
        {
            Track.Slope = std::min(MaxPositiveSlope, std::max(0.0, Track.Slope) + 0.5);
            Track.bVisibleLastScan = true;
        }
        else
        {
            Track.Slope = std::max(MaxNegativeSlope, std::min(0.0, Track.Slope) - 0.8);
            Track.bVisibleLastScan = false;
        }
        Track.Progress = std::clamp(Track.Progress + Track.Slope, 0.0, MaxProgress);
        return bTargetIsEnemy && PrevP < EnemyMarkThreshold && Track.Progress >= EnemyMarkThreshold;
    }

    // RMUC 2027 §5.7.4: On death/respawn, keep progress P unchanged and reset slope x to 0.
    void OnRobotDeathOrRespawn(bool bRobotRed, int RobotNumber)
    {
        if (!IsValidRobotNumber(RobotNumber)) return;
        Teams[bRobotRed ? 1 : 0].EnemyTracks[RobotNumber].Slope = 0.0;
        Teams[bRobotRed ? 0 : 1].FriendlyTracks[RobotNumber].Slope = 0.0;
    }

    // Opponent jammer level strictly higher than attacker suppresses attacker's radar vulnerability & double-vuln charge.
    bool IsRadarSuppressed(bool bAttackerRed) const
    {
        const FTeamRadar& Attacker = Teams[bAttackerRed ? 0 : 1];
        const FTeamRadar& Defender = Teams[bAttackerRed ? 1 : 0];
        return Defender.JammerLevel > Attacker.JammerLevel;
    }

    double EnemyMarkProgress(bool bAttackerRed, int EnemyRobotNumber) const
    {
        if (!IsValidRobotNumber(EnemyRobotNumber)) return 0.0;
        return Teams[bAttackerRed ? 0 : 1].EnemyTracks[EnemyRobotNumber].Progress;
    }

    bool IsEnemyVisibleLastScan(bool bAttackerRed, int EnemyRobotNumber) const
    {
        if (!IsValidRobotNumber(EnemyRobotNumber)) return false;
        return Teams[bAttackerRed ? 0 : 1].EnemyTracks[EnemyRobotNumber].bVisibleLastScan;
    }

    bool IsEnemyMarkedOnMinimap(bool bAttackerRed, int EnemyRobotNumber) const
    {
        return EnemyMarkProgress(bAttackerRed, EnemyRobotNumber) >= EnemyMarkThreshold;
    }

    bool IsFriendlyTaggedOnMinimap(bool bTeamRed, int FriendlyRobotNumber) const
    {
        if (!IsValidRobotNumber(FriendlyRobotNumber)) return false;
        return Teams[bTeamRed ? 0 : 1].FriendlyTracks[FriendlyRobotNumber].Progress >= FriendlyRevealThreshold;
    }

    // Base radar vulnerability (0 / 15 / 20) from mark progress alone, before double-vuln and jammer suppression.
    int RawEnemyVulnerabilityPercent(bool bAttackerRed, int EnemyRobotNumber) const
    {
        const double P = EnemyMarkProgress(bAttackerRed, EnemyRobotNumber);
        if (P >= EnemyHighVulnThreshold) return 20;
        if (P >= EnemyMarkThreshold) return 15;
        return 0;
    }

    // Effective vulnerability applied to target robot (0 / 15 / 20 / 30 / 40), honoring jammer suppression & double-vuln.
    int EffectiveVulnerabilityOnRobot(bool bTargetRed, int TargetRobotNumber) const
    {
        const bool bAttackerRed = !bTargetRed;
        if (IsRadarSuppressed(bAttackerRed)) return 0;
        const int Base = RawEnemyVulnerabilityPercent(bAttackerRed, TargetRobotNumber);
        if (Base <= 0) return 0;
        return Teams[bAttackerRed ? 0 : 1].ActiveDoubleVulnSec > 0.0 ? Base * 2 : Base;
    }

    bool TriggerDoubleVulnerability(bool bRed, double DurationSec = DoubleVulnDurationSeconds)
    {
        FTeamRadar& T = Teams[bRed ? 0 : 1];
        if (T.DoubleVulnCharges <= 0 || T.ActiveDoubleVulnSec > 0.0) return false;
        --T.DoubleVulnCharges;
        ++T.DoubleVulnUsed;
        T.ActiveDoubleVulnSec = DurationSec;
        return true;
    }

    bool IsDoubleVulnExhausted(bool bRed) const
    {
        const FTeamRadar& T = Teams[bRed ? 0 : 1];
        return T.DoubleVulnUsed >= MaxDoubleVulnCharges && T.ActiveDoubleVulnSec <= 0.0;
    }

    bool UpgradeJammerLevel(bool bRed)
    {
        FTeamRadar& T = Teams[bRed ? 0 : 1];
        if (T.JammerLevel >= MaxJammerLevel || T.JammerCooldownSec > 0.0) return false;
        ++T.JammerLevel;
        T.JammerCooldownSec = JammerUpgradeCooldownSeconds;
        return true;
    }

    // Winning a timed EM decryption puzzle shatters opponent's wave and immediately flips suppression advantage!
    void ApplyCounterDecryptionSuccess(bool bCounterRed)
    {
        FTeamRadar& Own = Teams[bCounterRed ? 0 : 1];
        FTeamRadar& Opp = Teams[bCounterRed ? 1 : 0];
        Opp.JammerLevel = std::max(0, Opp.JammerLevel - 1);
        Own.JammerLevel = std::min(MaxJammerLevel, std::max(Own.JammerLevel + 1, Opp.JammerLevel + 1));
        Opp.JammerCooldownSec = std::max(Opp.JammerCooldownSec, CounterProtectionSeconds);
        Own.CounterCooldownSec = 0.0;
    }

    void ApplyCounterDecryptionFailure(bool bCounterRed)
    {
        Teams[bCounterRed ? 0 : 1].CounterCooldownSec = CounterFailCooldownSeconds;
    }

    void SetJammerLevelForTest(bool bRed, int Level)
    {
        Teams[bRed ? 0 : 1].JammerLevel = std::clamp(Level, 0, MaxJammerLevel);
    }

    // Advance timers and double-vulnerability charge progress.
    // bRedEnemyHasEffectiveVuln = at least one living Blue robot currently takes >0% Red radar vulnerability.
    // Multi-robot simultaneous vulnerability does NOT stack accumulation speed (§5.7.4).
    void Step(double DeltaSeconds, bool bRedEnemyHasEffectiveVuln = false, bool bBlueEnemyHasEffectiveVuln = false)
    {
        if (DeltaSeconds <= 0.0) return;
        const bool HasVuln[2] = { bRedEnemyHasEffectiveVuln, bBlueEnemyHasEffectiveVuln };
        for (int Idx = 0; Idx < 2; ++Idx)
        {
            FTeamRadar& T = Teams[Idx];
            const bool bRed = (Idx == 0);
            T.ActiveDoubleVulnSec = std::max(0.0, T.ActiveDoubleVulnSec - DeltaSeconds);
            T.JammerCooldownSec = std::max(0.0, T.JammerCooldownSec - DeltaSeconds);
            T.CounterCooldownSec = std::max(0.0, T.CounterCooldownSec - DeltaSeconds);
            if (HasVuln[Idx] && !IsRadarSuppressed(bRed) && T.TotalDoubleVulnEarned < MaxDoubleVulnCharges)
            {
                T.DoubleVulnAccumSec += DeltaSeconds;
                while (T.DoubleVulnAccumSec >= DoubleVulnChargeSeconds && T.TotalDoubleVulnEarned < MaxDoubleVulnCharges)
                {
                    T.DoubleVulnAccumSec -= DoubleVulnChargeSeconds;
                    ++T.DoubleVulnCharges;
                    ++T.TotalDoubleVulnEarned;
                }
            }
        }
    }
};

// =============================================================================
// RMUC 2027 Game-ified EM Counter-Jamming Decryption Engine
// 3 Escalating Stages (Lv.1 / Lv.2 / Lv.3) x 3 Distinct Puzzle Types = 9 Modes
// =============================================================================
enum class ERMUCDecryptMode : uint8_t
{
    CipherSeq = 0,  // Vector key sequence (Stage 2/3 introduce crimson inverted-direction traps)
    PhaseSync = 1,  // Oscilloscope resonance phase lock (2/3/4 layers, narrower window, faster sweep)
    FreqMatrix = 2  // 3-4 channel spectrum tuning (Stage 2/3 add inverted channels + Space confirm)
};

enum class ERMUCDecryptDir : uint8_t
{
    Up = 0,
    Right = 1,
    Down = 2,
    Left = 3
};

enum class ERMUCDecryptOutcome : uint8_t
{
    None = 0,
    InProgress = 1,
    Solved = 2,
    FailedTimeout = 3,
    FailedAborted = 4
};

struct FRMUCRadarDecryptionPuzzle
{
    bool bActive = false;
    bool bTeamRed = true;
    int Stage = 1; // 1..3
    ERMUCDecryptMode Mode = ERMUCDecryptMode::CipherSeq;
    double TimeLimitSec = 10.0;
    double TimeRemainSec = 0.0;
    double ErrorFlashSec = 0.0;
    uint32_t RngState = 0x5A17C321u;

    // Mode 0: CipherSeq (up to 6 arrows, with optional crimson inverted-direction traps)
    static constexpr int MaxSeqLen = 6;
    int SeqLen = 4;
    int SeqIndex = 0;
    std::array<uint8_t, MaxSeqLen> SeqArrows{};    // Displayed arrow (0=Up,1=Right,2=Down,3=Left)
    std::array<bool, MaxSeqLen> SeqInverted{};     // True => crimson trap: must input opposite arrow!

    // Mode 1: PhaseSync (oscillating cursor 0..1 vs glowing target window)
    int PhaseLayersNeeded = 2;
    int PhaseLayersLocked = 0;
    double PhaseCursor = 0.0;      // 0..1 triangle wave
    double PhaseDir = 1.0;         // +1 or -1
    double PhaseSpeed = 0.85;      // half-cycles per second
    double PhaseWindowCenter = 0.5;
    double PhaseWindowWidth = 0.26;

    // Mode 2: FreqMatrix (3 or 4 spectrum channels tuned to target bars)
    static constexpr int MaxFreqChannels = 4;
    int FreqCount = 3;
    int FreqMaxLevel = 5;
    int FreqSelected = 0;
    bool bFreqRequiresConfirm = false;
    std::array<int, MaxFreqChannels> FreqCurrent{};
    std::array<int, MaxFreqChannels> FreqTarget{};
    std::array<bool, MaxFreqChannels> FreqInverted{}; // True => Up lowers, Down raises

    uint32_t NextRand()
    {
        RngState = RngState * 1664525u + 1013904223u;
        return RngState;
    }

    static ERMUCDecryptDir OppositeDir(ERMUCDecryptDir D)
    {
        return static_cast<ERMUCDecryptDir>((static_cast<uint8_t>(D) + 2) % 4);
    }

    void Reset()
    {
        bActive = false;
        TimeRemainSec = 0.0;
        ErrorFlashSec = 0.0;
    }

    void RandomizePhaseWindow()
    {
        const double Half = PhaseWindowWidth * 0.5;
        const double MinC = Half + 0.08;
        const double MaxC = 1.0 - Half - 0.08;
        const double U = double(NextRand() & 0xFFFFu) / 65535.0;
        PhaseWindowCenter = MinC + U * std::max(0.02, MaxC - MinC);
    }

    void Begin(bool bForRed, int InStage, ERMUCDecryptMode InMode, uint32_t Seed)
    {
        bActive = true;
        bTeamRed = bForRed;
        Stage = std::clamp(InStage, 1, 3);
        Mode = InMode;
        ErrorFlashSec = 0.0;
        RngState = (Seed == 0u) ? 0x5A17C321u : Seed;

        if (Mode == ERMUCDecryptMode::CipherSeq)
        {
            SeqLen = (Stage == 1) ? 4 : (Stage == 2 ? 5 : 6);
            TimeLimitSec = (Stage == 1) ? 10.0 : (Stage == 2 ? 10.5 : 11.0);
            SeqIndex = 0;
            SeqInverted.fill(false);
            for (int I = 0; I < SeqLen; ++I)
            {
                SeqArrows[I] = static_cast<uint8_t>(NextRand() % 4u);
            }
            const int Traps = (Stage == 1) ? 0 : (Stage == 2 ? 1 : 2);
            for (int T = 0; T < Traps; ++T)
            {
                int Pos = static_cast<int>(1 + (NextRand() % static_cast<uint32_t>(SeqLen - 1)));
                if (SeqInverted[Pos]) Pos = (Pos + 1) % SeqLen;
                SeqInverted[Pos] = true;
            }
        }
        else if (Mode == ERMUCDecryptMode::PhaseSync)
        {
            PhaseLayersNeeded = (Stage == 1) ? 2 : (Stage == 2 ? 3 : 4);
            PhaseLayersLocked = 0;
            PhaseWindowWidth = (Stage == 1) ? 0.26 : (Stage == 2 ? 0.18 : 0.13);
            PhaseSpeed = (Stage == 1) ? 0.85 : (Stage == 2 ? 1.20 : 1.55);
            TimeLimitSec = (Stage == 1) ? 10.0 : (Stage == 2 ? 11.0 : 12.0);
            PhaseCursor = 0.05;
            PhaseDir = 1.0;
            RandomizePhaseWindow();
        }
        else // FreqMatrix
        {
            FreqCount = (Stage == 1) ? 3 : 4;
            FreqMaxLevel = (Stage == 1) ? 5 : (Stage == 2 ? 6 : 7);
            TimeLimitSec = (Stage == 1) ? 11.0 : (Stage == 2 ? 12.0 : 13.0);
            bFreqRequiresConfirm = (Stage >= 3);
            FreqSelected = 0;
            FreqInverted.fill(false);
            for (int I = 0; I < FreqCount; ++I)
            {
                FreqTarget[I] = 1 + static_cast<int>(NextRand() % static_cast<uint32_t>(FreqMaxLevel));
                int Offset = 1 + static_cast<int>(NextRand() % 2u);
                if ((NextRand() & 1u) != 0u) Offset = -Offset;
                int InitVal = std::clamp(FreqTarget[I] + Offset, 1, FreqMaxLevel);
                if (InitVal == FreqTarget[I])
                {
                    InitVal = (FreqTarget[I] < FreqMaxLevel) ? (FreqTarget[I] + 1) : (FreqTarget[I] - 1);
                }
                FreqCurrent[I] = InitVal;
            }
            if (Stage == 2)
            {
                FreqInverted[1 + static_cast<int>(NextRand() % 2u)] = true;
            }
            else if (Stage == 3)
            {
                FreqInverted[1] = true;
                FreqInverted[3] = true;
            }
        }
        TimeRemainSec = TimeLimitSec;
    }

    bool AreAllFreqAligned() const
    {
        for (int I = 0; I < FreqCount; ++I)
        {
            if (FreqCurrent[I] != FreqTarget[I]) return false;
        }
        return true;
    }

    ERMUCDecryptDir ExpectedCipherDir(int Index) const
    {
        const auto Shown = static_cast<ERMUCDecryptDir>(SeqArrows[std::clamp(Index, 0, SeqLen - 1)]);
        return SeqInverted[std::clamp(Index, 0, SeqLen - 1)] ? OppositeDir(Shown) : Shown;
    }

    ERMUCDecryptOutcome Step(double DeltaSeconds)
    {
        if (!bActive) return ERMUCDecryptOutcome::None;
        if (DeltaSeconds <= 0.0) return ERMUCDecryptOutcome::InProgress;
        ErrorFlashSec = std::max(0.0, ErrorFlashSec - DeltaSeconds);
        TimeRemainSec -= DeltaSeconds;
        if (TimeRemainSec <= 0.0)
        {
            TimeRemainSec = 0.0;
            bActive = false;
            return ERMUCDecryptOutcome::FailedTimeout;
        }
        if (Mode == ERMUCDecryptMode::PhaseSync)
        {
            PhaseCursor += PhaseDir * PhaseSpeed * DeltaSeconds;
            if (PhaseCursor >= 1.0)
            {
                PhaseCursor = 1.0 - (PhaseCursor - 1.0);
                PhaseDir = -1.0;
            }
            else if (PhaseCursor <= 0.0)
            {
                PhaseCursor = -PhaseCursor;
                PhaseDir = 1.0;
            }
            PhaseCursor = std::clamp(PhaseCursor, 0.0, 1.0);
        }
        return ERMUCDecryptOutcome::InProgress;
    }

    ERMUCDecryptOutcome InputDir(ERMUCDecryptDir Dir)
    {
        if (!bActive) return ERMUCDecryptOutcome::None;
        if (Mode == ERMUCDecryptMode::CipherSeq)
        {
            if (Dir == ExpectedCipherDir(SeqIndex))
            {
                ++SeqIndex;
                if (SeqIndex >= SeqLen)
                {
                    bActive = false;
                    return ERMUCDecryptOutcome::Solved;
                }
            }
            else
            {
                ErrorFlashSec = 0.45;
                if (Stage >= 3) SeqIndex = 0; // High-pressure Stage 3 resets sequence on mistake
                else SeqIndex = std::max(0, SeqIndex - 1);
            }
            return ERMUCDecryptOutcome::InProgress;
        }
        if (Mode == ERMUCDecryptMode::FreqMatrix)
        {
            if (Dir == ERMUCDecryptDir::Left)
            {
                FreqSelected = (FreqSelected + FreqCount - 1) % FreqCount;
            }
            else if (Dir == ERMUCDecryptDir::Right)
            {
                FreqSelected = (FreqSelected + 1) % FreqCount;
            }
            else
            {
                int Delta = (Dir == ERMUCDecryptDir::Up) ? 1 : -1;
                if (FreqInverted[FreqSelected]) Delta = -Delta;
                FreqCurrent[FreqSelected] = std::clamp(FreqCurrent[FreqSelected] + Delta, 1, FreqMaxLevel);
                if (!bFreqRequiresConfirm && AreAllFreqAligned())
                {
                    bActive = false;
                    return ERMUCDecryptOutcome::Solved;
                }
            }
            return ERMUCDecryptOutcome::InProgress;
        }
        return ERMUCDecryptOutcome::InProgress;
    }

    ERMUCDecryptOutcome InputConfirm()
    {
        if (!bActive) return ERMUCDecryptOutcome::None;
        if (Mode == ERMUCDecryptMode::PhaseSync)
        {
            const double Dist = std::abs(PhaseCursor - PhaseWindowCenter);
            if (Dist <= PhaseWindowWidth * 0.5)
            {
                ++PhaseLayersLocked;
                if (PhaseLayersLocked >= PhaseLayersNeeded)
                {
                    bActive = false;
                    return ERMUCDecryptOutcome::Solved;
                }
                RandomizePhaseWindow();
            }
            else
            {
                ErrorFlashSec = 0.45;
                if (Stage >= 3 && PhaseLayersLocked > 0) --PhaseLayersLocked;
            }
            return ERMUCDecryptOutcome::InProgress;
        }
        if (Mode == ERMUCDecryptMode::FreqMatrix)
        {
            if (AreAllFreqAligned())
            {
                bActive = false;
                return ERMUCDecryptOutcome::Solved;
            }
            ErrorFlashSec = 0.45;
            return ERMUCDecryptOutcome::InProgress;
        }
        return ERMUCDecryptOutcome::InProgress;
    }

    ERMUCDecryptOutcome Abort()
    {
        if (!bActive) return ERMUCDecryptOutcome::None;
        bActive = false;
        return ERMUCDecryptOutcome::FailedAborted;
    }
};
