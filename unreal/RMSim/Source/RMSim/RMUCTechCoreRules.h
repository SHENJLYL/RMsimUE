#pragma once

#include <algorithm>
#include <array>
#include <cmath>

// RMUC 2027 V1.0.0 §5.4.3 & Table 5-11 / Table 5-12 / Table 5-16:
// Tech Core energy unit assembly state machine, continuous 10s coin income,
// team robot level-cap progression (5 -> 7 -> 10), permanent defense buff
// (25% at L3, 50% at L4 for ground robots + Outpost + Base), and Heavy 42mm unlock.
class FRMUCTechCoreRules
{
public:
    static constexpr double TimeTolerance = 1e-9;
    static constexpr double PayoutIntervalSeconds = 10.0;
    static constexpr double Level4WindowSeconds = 45.0;
    static constexpr int MaxGoldCap = 9999;

    struct FTeamState
    {
        int MaxCompletedLevel = 0; // 0..4
        std::array<int, 4> CompletedCounts{0, 0, 0, 0}; // L1..L4 completion counts
        int CoinsPer10s = 0;
        double PayoutAccumSeconds = 0.0;
        int ActiveDifficulty = 0; // 0 = idle, 1..4 = assembling
        double AssemblyStartedAt = 0.0;
        double Level4Deadline = 0.0;
        int Level4CoresConfirmed = 0;
        int TotalPayoutCoins = 0;
        bool bManual42mmUnlocked = false;
    };

    enum class EAssemblyResult
    {
        Accepted,
        TimeLocked,
        PrerequisiteNotMet,
        Level4AlreadyCompleted,
        BusyOrBlockedByOpponent,
        Expired,
        InvalidLevel
    };

    void Reset()
    {
        Teams = {};
    }

    static int MaxUnlockedDifficulty(double ElapsedSeconds)
    {
        if (ElapsedSeconds + TimeTolerance >= 180.0) return 4;
        if (ElapsedSeconds + TimeTolerance >= 120.0) return 3;
        if (ElapsedSeconds + TimeTolerance >= 60.0) return 2;
        return 1;
    }

    static int FirstCompletionCoinsPer10s(int Level)
    {
        switch (Level)
        {
        case 1: return 40;
        case 2: return 20;
        case 3: return 20;
        case 4: return 40;
        default: return 0;
        }
    }

    static int RepeatCompletionCoinsPer10s(int Level)
    {
        switch (Level)
        {
        case 1: return 4;
        case 2: return 8;
        case 3: return 12;
        default: return 0; // L4 is once per match
        }
    }

    const FTeamState& Get(int TeamIdx) const { return Teams[TeamIdx == 0 ? 0 : 1]; }
    FTeamState& GetMutable(int TeamIdx) { return Teams[TeamIdx == 0 ? 0 : 1]; }

    EAssemblyResult CheckSelect(int TeamIdx, int Level, double ElapsedSeconds) const
    {
        if (Level < 1 || Level > 4) return EAssemblyResult::InvalidLevel;
        const int OwnIdx = TeamIdx == 0 ? 0 : 1;
        const int OppIdx = 1 - OwnIdx;
        const FTeamState& Own = Teams[OwnIdx];
        const FTeamState& Opp = Teams[OppIdx];

        if (Opp.ActiveDifficulty == 4) return EAssemblyResult::BusyOrBlockedByOpponent;
        if (Level == 4 && Opp.ActiveDifficulty > 0) return EAssemblyResult::BusyOrBlockedByOpponent;
        if (Own.ActiveDifficulty > 0) return EAssemblyResult::BusyOrBlockedByOpponent;
        if (Level == 4 && Own.CompletedCounts[3] > 0) return EAssemblyResult::Level4AlreadyCompleted;
        if (Level > MaxUnlockedDifficulty(ElapsedSeconds)) return EAssemblyResult::TimeLocked;
        if (Level > Own.MaxCompletedLevel + 1) return EAssemblyResult::PrerequisiteNotMet;
        return EAssemblyResult::Accepted;
    }

    EAssemblyResult StartAssembly(int TeamIdx, int Level, double ElapsedSeconds)
    {
        const EAssemblyResult Check = CheckSelect(TeamIdx, Level, ElapsedSeconds);
        if (Check != EAssemblyResult::Accepted) return Check;
        FTeamState& Own = GetMutable(TeamIdx);
        Own.ActiveDifficulty = Level;
        Own.AssemblyStartedAt = ElapsedSeconds;
        Own.Level4Deadline = (Level == 4) ? (ElapsedSeconds + Level4WindowSeconds) : 0.0;
        Own.Level4CoresConfirmed = 0;
        return EAssemblyResult::Accepted;
    }

    void CancelAssembly(int TeamIdx)
    {
        FTeamState& Own = GetMutable(TeamIdx);
        Own.ActiveDifficulty = 0;
        Own.Level4Deadline = 0.0;
        Own.Level4CoresConfirmed = 0;
    }

    // Completes an active assembly (or atomically validates + completes when ActiveDifficulty == 0,
    // which allows referee commands and test harnesses to drive L1-L4 directly).
    EAssemblyResult CompleteAssembly(int TeamIdx, int Level, double ElapsedSeconds)
    {
        if (Level < 1 || Level > 4) return EAssemblyResult::InvalidLevel;
        FTeamState& Own = GetMutable(TeamIdx);
        if (Own.ActiveDifficulty != 0)
        {
            if (Own.ActiveDifficulty != Level) return EAssemblyResult::BusyOrBlockedByOpponent;
            if (Level == 4 && ElapsedSeconds > Own.Level4Deadline + TimeTolerance)
            {
                CancelAssembly(TeamIdx);
                return EAssemblyResult::Expired;
            }
        }
        else
        {
            const EAssemblyResult Check = CheckSelect(TeamIdx, Level, ElapsedSeconds);
            if (Check != EAssemblyResult::Accepted) return Check;
        }

        const int Idx = Level - 1;
        const bool bFirst = (Own.CompletedCounts[Idx] == 0);
        if (Level == 4 && !bFirst)
        {
            CancelAssembly(TeamIdx);
            return EAssemblyResult::Level4AlreadyCompleted;
        }
        ++Own.CompletedCounts[Idx];
        Own.MaxCompletedLevel = std::max(Own.MaxCompletedLevel, Level);
        Own.CoinsPer10s += bFirst ? FirstCompletionCoinsPer10s(Level) : RepeatCompletionCoinsPer10s(Level);
        Own.ActiveDifficulty = 0;
        Own.Level4Deadline = 0.0;
        Own.Level4CoresConfirmed = 0;
        return EAssemblyResult::Accepted;
    }

    // Advances L4 timeout and 10-second continuous coin payout.
    // Returns coins paid out during this step for {Red, Blue}.
    std::array<int, 2> Step(double DeltaSeconds, double ElapsedSeconds, std::array<int, 2>& TeamGold)
    {
        std::array<int, 2> Paid{0, 0};
        if (DeltaSeconds <= 0.0) return Paid;
        for (int T = 0; T < 2; ++T)
        {
            FTeamState& S = Teams[T];
            if (S.ActiveDifficulty == 4 && ElapsedSeconds > S.Level4Deadline + TimeTolerance)
            {
                CancelAssembly(T);
            }
            if (S.CoinsPer10s <= 0) continue;
            S.PayoutAccumSeconds += DeltaSeconds;
            while (S.PayoutAccumSeconds + TimeTolerance >= PayoutIntervalSeconds)
            {
                S.PayoutAccumSeconds = std::max(0.0, S.PayoutAccumSeconds - PayoutIntervalSeconds);
                const int Before = TeamGold[T];
                TeamGold[T] = std::min(MaxGoldCap, TeamGold[T] + S.CoinsPer10s);
                const int Delta = TeamGold[T] - Before;
                Paid[T] += S.CoinsPer10s;
                S.TotalPayoutCoins += Delta;
            }
        }
        return Paid;
    }

    int TeamLevelCap(int TeamIdx) const
    {
        const FTeamState& S = Get(TeamIdx);
        if (S.CompletedCounts[2] > 0) return 10; // L3 completed
        if (S.CompletedCounts[1] > 0) return 7;  // L2 completed
        return 5;
    }

    int PermanentDefencePercent(int TeamIdx) const
    {
        const FTeamState& S = Get(TeamIdx);
        if (S.CompletedCounts[3] > 0) return 50; // L4 completed
        if (S.CompletedCounts[2] > 0) return 25; // L3 completed
        return 0;
    }

    int HeavyLevel(int TeamIdx) const
    {
        const FTeamState& S = Get(TeamIdx);
        if (S.CompletedCounts[2] > 0) return 10;
        if (S.CompletedCounts[1] > 0) return 7;
        if (S.CompletedCounts[0] > 0) return 5;
        return 1;
    }

    int HeavyMaxHp(int TeamIdx, bool b42mmInstalled = false) const
    {
        const FTeamState& S = Get(TeamIdx);
        if (S.CompletedCounts[2] > 0 || b42mmInstalled) return 600;
        if (S.CompletedCounts[1] > 0) return 500;
        if (S.CompletedCounts[0] > 0) return 450;
        return 400;
    }

    // RMUC 2027 Heavy 42mm unlock: completed L3 OR fallback timer (300 - M/50 - 2N/3) seconds.
    static double Fallback42mmUnlockSeconds(int EnemyDamageToOwn, int Enemy42mmShots)
    {
        return std::max(0.0, 300.0 - static_cast<double>(std::max(0, EnemyDamageToOwn)) / 50.0
            - (2.0 * static_cast<double>(std::max(0, Enemy42mmShots))) / 3.0);
    }

    bool Is42mmUnlocked(int TeamIdx, double ElapsedSeconds, int EnemyDamageToOwn = 0, int Enemy42mmShots = 0) const
    {
        const FTeamState& S = Get(TeamIdx);
        if (S.CompletedCounts[2] > 0 || S.bManual42mmUnlocked) return true;
        return ElapsedSeconds + TimeTolerance >= Fallback42mmUnlockSeconds(EnemyDamageToOwn, Enemy42mmShots);
    }

    double Level4RemainingSeconds(int TeamIdx, double ElapsedSeconds) const
    {
        const FTeamState& S = Get(TeamIdx);
        if (S.ActiveDifficulty != 4) return 0.0;
        return std::max(0.0, S.Level4Deadline - ElapsedSeconds);
    }

private:
    std::array<FTeamState, 2> Teams{};
};
