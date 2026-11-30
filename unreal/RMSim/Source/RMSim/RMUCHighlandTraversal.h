#pragma once

#include <algorithm>
#include <array>

enum class ERMUCHighlandCard
{
    None = 0,
    RedLower,
    RedUpper,
    BlueLower,
    BlueUpper,
    Other,
    RedRoadLower,
    RedRoadUpper,
    BlueRoadLower,
    BlueRoadUpper,
    RedTunnel1A,
    RedTunnel1Mid,
    RedTunnel1B,
    RedTunnel2A,
    RedTunnel2Mid,
    RedTunnel2B,
    RedTunnel3A,
    RedTunnel3Mid,
    RedTunnel3B,
    BlueTunnel1A,
    BlueTunnel1Mid,
    BlueTunnel1B,
    BlueTunnel2A,
    BlueTunnel2Mid,
    BlueTunnel2B,
    BlueTunnel3A,
    BlueTunnel3Mid,
    BlueTunnel3B
};

enum class ERMUCTerrainBuffKind : int
{
    Highland = 0,
    Road = 1,
    LeapTunnel = 2,
    ThroughTunnel = 3,
    Count = 4
};

// RMUC 2027 V1.0.0 §5.6.4.5 Terrain Traversal Buffs (Highland, Road, Leap Tunnel,
// Through Tunnel) + cross-type 50% defense stacking upgrade + Table 5-14 first-time XP.
// Consumes raw physical RFID card events (before the 2-second hold used for persistent buffs).
class FRMUCHighlandTraversal
{
public:
    static constexpr int DefencePercent = 25;
    static constexpr int StackedDefencePercent = 50;
    static constexpr double ThroughTunnelCoolingMultiplier = 1.5;
    static constexpr double HighlandWindowSeconds = 5.0;
    static constexpr double RoadWindowSeconds = 3.0;
    static constexpr double TunnelWindowSeconds = 3.0;
    static constexpr double HighlandDurationSeconds = 30.0;
    static constexpr double RoadDurationSeconds = 5.0;
    static constexpr double RoadCooldownSeconds = 15.0;
    static constexpr double LeapTunnelDurationSeconds = 30.0;
    static constexpr double ThroughTunnelDurationSeconds = 120.0;
    static constexpr int FirstTimeXp = 300;
    static constexpr double TimeTolerance = 1e-9;

    void ResetForNewMatch()
    {
        *this = {};
    }

    void Observe(ERMUCHighlandCard Card, double Elapsed, bool bAlive)
    {
        if (!bAlive)
        {
            ClearAllOnDeath();
            return;
        }
        if (Card == PreviousCard) return;
        PreviousCard = Card;
        if (Card == ERMUCHighlandCard::None) return;

        // 1. Check completion of pending Highland or Road sequence
        if (PendingMode == EPendingMode::Highland)
        {
            if (Card == ExpectedCard && Elapsed <= PairDeadline + TimeTolerance)
            {
                GrantBuff(ERMUCTerrainBuffKind::Highland, HighlandDurationSeconds, Elapsed);
                ClearPending();
                return;
            }
            ClearPending();
        }
        else if (PendingMode == EPendingMode::Road)
        {
            if (Card == ExpectedCard && Elapsed <= PairDeadline + TimeTolerance)
            {
                if (Elapsed + TimeTolerance >= RoadCooldownUntil)
                {
                    GrantBuff(ERMUCTerrainBuffKind::Road, RoadDurationSeconds, Elapsed);
                    RoadCooldownUntil = Elapsed + RoadCooldownSeconds;
                }
                ClearPending();
                return;
            }
            ClearPending();
        }
        else if (PendingMode == EPendingMode::Tunnel)
        {
            int TunnelIdx = -1;
            int Role = -1; // 0 = EndA, 1 = Mid, 2 = EndB
            if (DecodeTunnelCard(Card, TunnelIdx, Role) && TunnelIdx == PendingTunnelIdx &&
                Elapsed <= PairDeadline + TimeTolerance)
            {
                if (Role == 1 && !bTunnelSawMid)
                {
                    bTunnelSawMid = true;
                    return;
                }
                if ((PendingTunnelStartRole == 0 && Role == 2) || (PendingTunnelStartRole == 2 && Role == 0))
                {
                    if (bTunnelSawMid)
                    {
                        GrantBuff(ERMUCTerrainBuffKind::ThroughTunnel, ThroughTunnelDurationSeconds, Elapsed);
                    }
                    else
                    {
                        GrantBuff(ERMUCTerrainBuffKind::LeapTunnel, LeapTunnelDurationSeconds, Elapsed);
                    }
                    ClearPending();
                    return;
                }
            }
            ClearPending();
        }

        // 2. Start a new pending sequence if Card is a valid sequence starter
        if (Card == ERMUCHighlandCard::RedLower || Card == ERMUCHighlandCard::BlueLower)
        {
            PendingMode = EPendingMode::Highland;
            ExpectedCard = (Card == ERMUCHighlandCard::RedLower)
                ? ERMUCHighlandCard::RedUpper : ERMUCHighlandCard::BlueUpper;
            PairDeadline = Elapsed + HighlandWindowSeconds;
            return;
        }
        if (Card == ERMUCHighlandCard::RedRoadLower || Card == ERMUCHighlandCard::BlueRoadLower)
        {
            PendingMode = EPendingMode::Road;
            ExpectedCard = (Card == ERMUCHighlandCard::RedRoadLower)
                ? ERMUCHighlandCard::RedRoadUpper : ERMUCHighlandCard::BlueRoadUpper;
            PairDeadline = Elapsed + RoadWindowSeconds;
            return;
        }
        int TunnelIdx = -1;
        int Role = -1;
        if (DecodeTunnelCard(Card, TunnelIdx, Role) && (Role == 0 || Role == 2))
        {
            PendingMode = EPendingMode::Tunnel;
            PendingTunnelIdx = TunnelIdx;
            PendingTunnelStartRole = Role;
            bTunnelSawMid = false;
            PairDeadline = Elapsed + TunnelWindowSeconds;
        }
    }

    double Remaining(double Elapsed) const
    {
        double Best = std::max(0.0, StackedDefenceUntil - Elapsed);
        for (double Until : BuffUntil) Best = std::max(Best, std::max(0.0, Until - Elapsed));
        return Best;
    }

    double RemainingOf(ERMUCTerrainBuffKind Kind, double Elapsed) const
    {
        return std::max(0.0, BuffUntil[static_cast<int>(Kind)] - Elapsed);
    }

    double DefenceRemaining(double Elapsed) const
    {
        double Best = std::max(0.0, StackedDefenceUntil - Elapsed);
        Best = std::max(Best, RemainingOf(ERMUCTerrainBuffKind::Highland, Elapsed));
        Best = std::max(Best, RemainingOf(ERMUCTerrainBuffKind::Road, Elapsed));
        Best = std::max(Best, RemainingOf(ERMUCTerrainBuffKind::LeapTunnel, Elapsed));
        return Best;
    }

    double CoolingRemaining(double Elapsed) const
    {
        return RemainingOf(ERMUCTerrainBuffKind::ThroughTunnel, Elapsed);
    }

    bool HasEffect(double Elapsed) const
    {
        return Elapsed >= SuppressedUntil && Remaining(Elapsed) > TimeTolerance;
    }

    bool HasStackedDefence(double Elapsed) const
    {
        return Elapsed >= SuppressedUntil && (StackedDefenceUntil - Elapsed) > TimeTolerance;
    }

    int EffectiveDefencePercent(double Elapsed) const
    {
        if (Elapsed < SuppressedUntil) return 0;
        if (StackedDefenceUntil - Elapsed > TimeTolerance) return StackedDefencePercent;
        if (RemainingOf(ERMUCTerrainBuffKind::Highland, Elapsed) > TimeTolerance ||
            RemainingOf(ERMUCTerrainBuffKind::Road, Elapsed) > TimeTolerance ||
            RemainingOf(ERMUCTerrainBuffKind::LeapTunnel, Elapsed) > TimeTolerance)
        {
            return DefencePercent;
        }
        return 0;
    }

    double EffectiveCoolingMultiplier(double Elapsed) const
    {
        if (Elapsed < SuppressedUntil) return 1.0;
        return CoolingRemaining(Elapsed) > TimeTolerance ? ThroughTunnelCoolingMultiplier : 1.0;
    }

    double RoadCooldownRemaining(double Elapsed) const
    {
        return std::max(0.0, RoadCooldownUntil - Elapsed);
    }

    void SuppressActiveBuff(double Elapsed, double Seconds)
    {
        if (Seconds > 0.0 && Remaining(Elapsed) > TimeTolerance)
        {
            SuppressedUntil = std::max(Elapsed, SuppressedUntil) + Seconds;
        }
    }

    void ClearActiveBuff()
    {
        BuffUntil.fill(0.0);
        StackedDefenceUntil = 0.0;
        SuppressedUntil = 0.0;
    }

    void ClearAllOnDeath()
    {
        PreviousCard = ERMUCHighlandCard::None;
        ClearPending();
        ClearActiveBuff();
        RoadCooldownUntil = 0.0;
        // Preserve bFirstHighland / bFirstRoad / bFirstTunnel per-match XP flags!
    }

    int ConsumePendingFirstTimeXp()
    {
        const int Xp = PendingFirstTimeXp;
        PendingFirstTimeXp = 0;
        return Xp;
    }

    ERMUCHighlandCard ObservedCard() const { return PreviousCard; }
    bool HasClaimedFirstHighland() const { return bFirstHighland; }
    bool HasClaimedFirstRoad() const { return bFirstRoad; }
    bool HasClaimedFirstTunnel() const { return bFirstTunnel; }

private:
    enum class EPendingMode { None, Highland, Road, Tunnel };

    static bool DecodeTunnelCard(ERMUCHighlandCard Card, int& OutTunnelIdx, int& OutRole)
    {
        const int Raw = static_cast<int>(Card);
        const int Base = static_cast<int>(ERMUCHighlandCard::RedTunnel1A);
        const int Last = static_cast<int>(ERMUCHighlandCard::BlueTunnel3B);
        if (Raw < Base || Raw > Last) return false;
        const int Offset = Raw - Base;
        OutTunnelIdx = Offset / 3; // 0..5
        OutRole = Offset % 3;      // 0 = A, 1 = Mid, 2 = B
        return true;
    }

    void ClearPending()
    {
        PendingMode = EPendingMode::None;
        ExpectedCard = ERMUCHighlandCard::None;
        PendingTunnelIdx = -1;
        PendingTunnelStartRole = -1;
        bTunnelSawMid = false;
        PairDeadline = 0.0;
    }

    void GrantBuff(ERMUCTerrainBuffKind Kind, double InitialDuration, double Elapsed)
    {
        const int NewIdx = static_cast<int>(Kind);
        // Check if robot already holds ANY DIFFERENT terrain traversal buff -> cross-type 50% defense upgrade!
        double CurrentHeldMaxRemaining = std::max(0.0, StackedDefenceUntil - Elapsed);
        bool bHasDifferentActive = false;
        for (int I = 0; I < static_cast<int>(ERMUCTerrainBuffKind::Count); ++I)
        {
            const double Rem = std::max(0.0, BuffUntil[I] - Elapsed);
            CurrentHeldMaxRemaining = std::max(CurrentHeldMaxRemaining, Rem);
            if (I != NewIdx && Rem > TimeTolerance)
            {
                bHasDifferentActive = true;
            }
        }
        if (bHasDifferentActive)
        {
            const double UpgradedDuration = std::max(CurrentHeldMaxRemaining, InitialDuration);
            StackedDefenceUntil = std::max(StackedDefenceUntil, Elapsed + UpgradedDuration);
        }

        BuffUntil[NewIdx] = std::max(BuffUntil[NewIdx], Elapsed + InitialDuration);
        SuppressedUntil = 0.0;

        // Table 5-14 first-time terrain traversal XP (+300 XP each for Road, Highland, Tunnel)
        if (Kind == ERMUCTerrainBuffKind::Highland && !bFirstHighland)
        {
            bFirstHighland = true;
            PendingFirstTimeXp += FirstTimeXp;
        }
        else if (Kind == ERMUCTerrainBuffKind::Road && !bFirstRoad)
        {
            bFirstRoad = true;
            PendingFirstTimeXp += FirstTimeXp;
        }
        else if ((Kind == ERMUCTerrainBuffKind::LeapTunnel || Kind == ERMUCTerrainBuffKind::ThroughTunnel) && !bFirstTunnel)
        {
            bFirstTunnel = true;
            PendingFirstTimeXp += FirstTimeXp;
        }
    }

    ERMUCHighlandCard PreviousCard = ERMUCHighlandCard::None;
    EPendingMode PendingMode = EPendingMode::None;
    ERMUCHighlandCard ExpectedCard = ERMUCHighlandCard::None;
    int PendingTunnelIdx = -1;
    int PendingTunnelStartRole = -1;
    bool bTunnelSawMid = false;
    double PairDeadline = 0.0;
    std::array<double, 4> BuffUntil{};
    double StackedDefenceUntil = 0.0;
    double SuppressedUntil = 0.0;
    double RoadCooldownUntil = 0.0;
    bool bFirstHighland = false;
    bool bFirstRoad = false;
    bool bFirstTunnel = false;
    int PendingFirstTimeXp = 0;
};
