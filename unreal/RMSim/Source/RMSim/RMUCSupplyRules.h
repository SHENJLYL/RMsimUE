#pragma once

#include "RMUCFieldRules.h"
#include <deque>

struct FRMUCPointContacts
{
    std::optional<bool> Supply, Base, Fortress, Outpost, CentralHighland, Vantage, Assembly;
};

using FRMUCFieldPoints = std::array<FRMUCPointContacts, 2>;

// Rule manual §5.6.4.1. Losing the physical reader signal expires the card after
// two seconds. An inactive robot loses all cards immediately.
struct FRMUCFieldContactHold
{
    FRMUCFieldPoints Observe(FRMUCFieldPoints Contacts, double Elapsed, bool bAlive)
    {
        if (!bAlive)
        {
            ValidUntil = {};
            return Contacts;
        }
        constexpr std::array Cards{
            &FRMUCPointContacts::Supply, &FRMUCPointContacts::Base, &FRMUCPointContacts::Fortress,
            &FRMUCPointContacts::Outpost, &FRMUCPointContacts::CentralHighland, &FRMUCPointContacts::Vantage
        };
        for (unsigned Site = 0; Site < Contacts.size(); ++Site)
        {
            for (unsigned Card = 0; Card < Cards.size(); ++Card)
            {
                auto& Contact = Contacts[Site].*Cards[Card];
                auto& Expiry = ValidUntil[Site][Card];
                if (Contact.value_or(false))
                {
                    Expiry = Elapsed + 2.0;
                }
                else if (Contact)
                {
                    Contact = Elapsed + 1e-9 < Expiry;
                }
                else
                {
                    Expiry = 0.0;
                }
            }
        }
        return Contacts;
    }

private:
    std::array<std::array<double, 6>, 2> ValidUntil{};
};

// One independent Central Highland card group on each side. A simultaneous
// first sample is resolved in favor of the side whose card group it is.
struct FRMUCFieldPointLatch
{
    using Team = FRMUCFieldRules::Team;
    std::optional<Team> CentralHighlandOwner;

    FRMUCFieldRules::FSiteActivation Observe(Team Site, const FRMUCFieldRules& Rules, double Elapsed,
        const FRMUCPointContacts& Red, const FRMUCPointContacts& Blue)
    {
        const auto RedFortress = Fortress(Rules, Site, Team::Red, Elapsed, Red.Fortress);
        const auto BlueFortress = Fortress(Rules, Site, Team::Blue, Elapsed, Blue.Fortress);
        const auto Highland = ObserveHighland(Site, Red.CentralHighland, Blue.CentralHighland);
        return {
            Pair(Either(Red.Outpost, ActiveBy(Highland, Team::Red)),
                Either(Blue.Outpost, ActiveBy(Highland, Team::Blue))),
            Pair(Either(Red.Base, RedFortress), Either(Blue.Base, BlueFortress)),
            Site == Team::Red ? BlueFortress : RedFortress
        };
    }

private:
    using FActivation = FRMUCFieldRules::FActivation;

    std::optional<FActivation> ObserveHighland(Team Site, std::optional<bool> Red, std::optional<bool> Blue)
    {
        const auto Contacts = Pair(Red, Blue);
        if (!Contacts)
        {
            return std::nullopt;
        }
        if (!CentralHighlandOwner || !Contacts->By(*CentralHighlandOwner))
        {
            CentralHighlandOwner.reset();
            if (Contacts->By(Site))
            {
                CentralHighlandOwner = Site;
            }
            else if (Contacts->By(FRMUCFieldRules::Other(Site)))
            {
                CentralHighlandOwner = FRMUCFieldRules::Other(Site);
            }
        }
        return FActivation{CentralHighlandOwner == Team::Red, CentralHighlandOwner == Team::Blue};
    }

    static std::optional<bool> Fortress(const FRMUCFieldRules& Rules, Team Site, Team Occupant,
        double Elapsed, std::optional<bool> Contact)
    {
        return Rules.CanActivateFortress(Site, Occupant, Elapsed) ? Contact : std::optional<bool>{false};
    }

    static std::optional<bool> ActiveBy(std::optional<FActivation> State, Team Occupant)
    {
        return State ? std::optional<bool>{State->By(Occupant)} : std::nullopt;
    }

    static std::optional<bool> Either(std::optional<bool> First, std::optional<bool> Second)
    {
        if (First.value_or(false) || Second.value_or(false))
        {
            return true;
        }
        return First && Second ? std::optional<bool>{false} : std::nullopt;
    }

    static std::optional<FActivation> Pair(std::optional<bool> Red, std::optional<bool> Blue)
    {
        return Red && Blue ? std::optional<FActivation>{{*Red, *Blue}} : std::nullopt;
    }
};

struct FRMUCFieldPointEffects
{
    bool bSupply = false;
    bool bBase = false;
    bool bVantage = false;
    bool bFortress = false;
    bool bEnemyFortress = false;
    bool bOutpost = false;
    bool bFullOutpost = false;
    bool bCentralHighland = false;
    int DefencePercent = 0;
    int VulnerabilityPercent = 0;
    int FortressCoolingBonus = 0;
    int FortressReserveCapacity = 0;

    bool CanPurchaseAmmo() const { return bSupply || bBase || bVantage || bFullOutpost; }

    static FRMUCFieldPointEffects Evaluate(const FRMUCFieldRules& Rules, FRMUCFieldRules::Team Team,
        double Elapsed, const FRMUCFieldPoints& Contacts, const std::array<FRMUCFieldPointLatch, 2>& Latches)
    {
        const auto Enemy = FRMUCFieldRules::Other(Team);
        const unsigned OwnIndex = FRMUCFieldRules::Index(Team);
        const unsigned EnemyIndex = FRMUCFieldRules::Index(Enemy);
        const auto& Own = Contacts[OwnIndex];
        const auto& Opposing = Contacts[EnemyIndex];
        FRMUCFieldPointEffects Effects;
        Effects.bSupply = Own.Supply.value_or(false);
        Effects.bBase = Own.Base.value_or(false);
        Effects.bVantage = Own.Vantage.value_or(false);
        Effects.bOutpost = Own.Outpost.value_or(false) || Opposing.Outpost.value_or(false);
        Effects.bFortress = Own.Fortress.value_or(false) && Rules.CanActivateFortress(Team, Team, Elapsed);
        Effects.bEnemyFortress = Opposing.Fortress.value_or(false) && Rules.CanActivateFortress(Enemy, Team, Elapsed);
        const auto& OwnPostControl = Rules.Get(Team).OutpostControl;
        const auto& OpposingPostControl = Rules.Get(Enemy).OutpostControl;
        Effects.bFullOutpost =
            (Own.Outpost.value_or(false) && OwnPostControl.Controller == Team && OwnPostControl.bFull) ||
            (Opposing.Outpost.value_or(false) && OpposingPostControl.Controller == Team && OpposingPostControl.bFull);
        Effects.bCentralHighland =
            (Own.CentralHighland.value_or(false) && Latches[OwnIndex].CentralHighlandOwner == Team) ||
            (Opposing.CentralHighland.value_or(false) && Latches[EnemyIndex].CentralHighlandOwner == Team);
        Effects.DefencePercent = (Effects.bBase || Effects.bFortress || Effects.bVantage) ? 50 :
            (Effects.bCentralHighland ? 25 : 0);
        if (Effects.bEnemyFortress && !Rules.Get(Enemy).bBaseArmorOpen)
        {
            Effects.VulnerabilityPercent = 100;
        }
        if (Effects.bFortress)
        {
            const int LostBaseHp = FRMUCFieldRules::BaseMaxHp - Rules.Get(Team).BaseHp;
            Effects.FortressCoolingBonus = std::min(75, LostBaseHp / 80);
            Effects.FortressReserveCapacity = std::min(500, 100 + LostBaseHp / 15);
        }
        return Effects;
    }
};

// RMUC 2027 V1.0.0 sections 5.3.1, 5.4.1, 5.4.2 and 5.6.1.
class FRMUCSupplyRules
{
public:
    static constexpr int InitialAllowance = 300;
    static constexpr int InitialGold = 800;
    static constexpr int PurchasedAmmoLimit = 1000;
    static constexpr int LocalAmmoCost = 10;
    static constexpr int LocalAmmoAmount = 10;
    static constexpr int RemoteAmmoCost = 150;
    static constexpr int RemoteAmmoAmount = 100;
    static constexpr double RemoteAmmoDelaySeconds = 6.0;
    static constexpr int PurchasedAmmo42mmLimit = 100;
    static constexpr int LocalAmmo42mmCost = 10;
    static constexpr int LocalAmmo42mmAmount = 1;
    static constexpr int RemoteAmmo42mmCost = 150;
    static constexpr int RemoteAmmo42mmAmount = 10;
    static constexpr double RemoteAmmo42mmDelaySeconds = 6.0;
    static constexpr double RemoteHealDelaySeconds = 6.0;
    static constexpr double RemoteHealFraction = 0.60;
    enum class EPurchaseMode { Local, Remote };
    enum class EPurchase { Accepted, Unavailable, LimitReached, InsufficientGold };

    void MarkCombat(double Elapsed) { LastCombat = Elapsed; }
    bool IsOutOfCombat(double Elapsed) const { return Elapsed + TimeTolerance >= LastCombat + CombatTimeoutSeconds; }
    bool HasPendingRemoteAmmo() const { return !RemoteAmmoOrders.empty(); }
    bool HasPendingRemoteAmmo42mm() const { return !RemoteAmmo42mmOrders.empty(); }
    bool HasPendingRemoteHeal() const { return !RemoteHealOrders.empty(); }
    double PendingRemoteHealRemaining(double Elapsed) const
    {
        return RemoteHealOrders.empty() ? 0.0 : std::max(0.0, RemoteHealOrders.front() - Elapsed);
    }

    // RMUC 2027 Table 5-7: 50 + ROUNDUP((420 - remain_sec) / 60 * 20)
    static int RemoteHealCost(double ElapsedSeconds)
    {
        const double Clamped = std::clamp(ElapsedSeconds, 0.0, 420.0);
        return 50 + static_cast<int>(std::ceil((Clamped * 20.0) / 60.0 - TimeTolerance));
    }

    double HealPercent(double Elapsed, int OwnBaseHp, const FRMUCFieldPointEffects& Effects) const
    {
        return ZoneHealingFactor(OwnBaseHp, Effects) * (Elapsed + TimeTolerance >= EnhancedHealingAfter() ? 25.0 : 10.0);
    }

    int RecoveryPercent(double Elapsed, int OwnBaseHp, const FRMUCFieldPointEffects& Effects) const
    {
        return static_cast<int>(std::round(HealPercent(Elapsed, OwnBaseHp, Effects)));
    }

    void Step(double Seconds, double Elapsed, int OwnBaseHp, const FRMUCFieldPointEffects& Effects,
        int MaxHp, int& Hp, int& Allowance, bool bIsSentry = true)
    {
        if (Hp <= 0)
        {
            FractionalRecovery = 0.0;
            return;
        }
        if (Effects.bSupply && bIsSentry)
        {
            const int UnlockedMinutes = std::clamp(static_cast<int>((Elapsed + TimeTolerance) / 60.0), 0, 6);
            if (UnlockedMinutes > ClaimedFreeAmmoMinutes)
            {
                Allowance += 100 * (UnlockedMinutes - ClaimedFreeAmmoMinutes);
                ClaimedFreeAmmoMinutes = UnlockedMinutes;
            }
        }
        if (Hp >= MaxHp)
        {
            FractionalRecovery = 0.0;
            return;
        }
        const double Factor = ZoneHealingFactor(OwnBaseHp, Effects);
        if (Factor <= 0.0 || Seconds <= 0.0)
        {
            return;
        }
        const double NormalTime = std::clamp(EnhancedHealingAfter() - (Elapsed - Seconds), 0.0, Seconds);
        FractionalRecovery += MaxHp * Factor * (0.10 * NormalTime + 0.25 * (Seconds - NormalTime));
        const int Recovered = static_cast<int>(std::floor(FractionalRecovery + 0.5 + TimeTolerance));
        Hp = std::min(MaxHp, Hp + Recovered);
        FractionalRecovery = Hp == MaxHp ? 0.0 : FractionalRecovery - Recovered;
    }

    EPurchase CheckAmmoPurchase(const FRMUCFieldPointEffects& Effects, bool bAlive, int Gold,
        int TeamPurchasedAmmo, EPurchaseMode Mode, double Elapsed) const
    {
        const bool bRemote = Mode == EPurchaseMode::Remote;
        if (!bAlive || (bRemote ? !IsOutOfCombat(Elapsed) : !Effects.CanPurchaseAmmo()))
        {
            return EPurchase::Unavailable;
        }
        if (TeamPurchasedAmmo + (bRemote ? RemoteAmmoAmount : LocalAmmoAmount) > PurchasedAmmoLimit)
        {
            return EPurchase::LimitReached;
        }
        if (Gold < (bRemote ? RemoteAmmoCost : LocalAmmoCost))
        {
            return EPurchase::InsufficientGold;
        }
        return EPurchase::Accepted;
    }

    EPurchase PurchaseAmmo(const FRMUCFieldPointEffects& Effects, bool bAlive, int& Gold,
        int& TeamPurchasedAmmo, int& Allowance, EPurchaseMode Mode = EPurchaseMode::Local, double Elapsed = 0.0)
    {
        const auto Result = CheckAmmoPurchase(Effects, bAlive, Gold, TeamPurchasedAmmo, Mode, Elapsed);
        if (Result != EPurchase::Accepted) return Result;
        if (Mode == EPurchaseMode::Remote)
        {
            RemoteAmmoOrders.push_back(Elapsed + RemoteAmmoDelaySeconds);
            Gold -= RemoteAmmoCost;
            TeamPurchasedAmmo += RemoteAmmoAmount;
        }
        else
        {
            Gold -= LocalAmmoCost;
            TeamPurchasedAmmo += LocalAmmoAmount;
            Allowance += LocalAmmoAmount;
        }
        return Result;
    }

    int DeliverRemoteAmmo(double Elapsed, int& Allowance)
    {
        int Delivered = 0;
        while (HasPendingRemoteAmmo() && Elapsed + TimeTolerance >= RemoteAmmoOrders.front())
        {
            RemoteAmmoOrders.pop_front();
            Delivered += RemoteAmmoAmount;
        }
        Allowance += Delivered;
        return Delivered;
    }

    // RMUC 2027 §5.3.1 & Table 5-7: Remote Heal (+60% MaxHp after 6s, cancelled with NO refund on death)
    EPurchase CheckRemoteHeal(bool bAlive, int Gold, double Elapsed) const
    {
        if (!bAlive || !IsOutOfCombat(Elapsed))
        {
            return EPurchase::Unavailable;
        }
        if (Gold < RemoteHealCost(Elapsed))
        {
            return EPurchase::InsufficientGold;
        }
        return EPurchase::Accepted;
    }

    EPurchase PurchaseRemoteHeal(bool bAlive, int& Gold, double Elapsed)
    {
        const auto Result = CheckRemoteHeal(bAlive, Gold, Elapsed);
        if (Result != EPurchase::Accepted) return Result;
        Gold -= RemoteHealCost(Elapsed);
        RemoteHealOrders.push_back(Elapsed + RemoteHealDelaySeconds);
        return Result;
    }

    int DeliverRemoteHeal(double Elapsed, bool bAlive, int MaxHp, int& Hp)
    {
        if (!bAlive || Hp <= 0)
        {
            // Death within 6s cancels all pending remote heal orders with NO gold refund.
            RemoteHealOrders.clear();
            return 0;
        }
        int TotalRestored = 0;
        while (HasPendingRemoteHeal() && Elapsed + TimeTolerance >= RemoteHealOrders.front())
        {
            RemoteHealOrders.pop_front();
            const int Before = Hp;
            const int Gain = static_cast<int>(std::round(static_cast<double>(MaxHp) * RemoteHealFraction));
            Hp = std::min(MaxHp, Hp + Gain);
            TotalRestored += (Hp - Before);
        }
        return TotalRestored;
    }

    // RMUC 2027 §5.4.2 & Table 5-7: 42mm Ammo Ledger (10g/1 local, 150g/10 remote 6s, 100/team cap)
    EPurchase CheckAmmo42mmPurchase(const FRMUCFieldPointEffects& Effects, bool bAlive, int Gold,
        int TeamPurchasedAmmo42mm, EPurchaseMode Mode, double Elapsed) const
    {
        const bool bRemote = Mode == EPurchaseMode::Remote;
        if (!bAlive || (bRemote ? !IsOutOfCombat(Elapsed) : !Effects.CanPurchaseAmmo()))
        {
            return EPurchase::Unavailable;
        }
        if (TeamPurchasedAmmo42mm + (bRemote ? RemoteAmmo42mmAmount : LocalAmmo42mmAmount) > PurchasedAmmo42mmLimit)
        {
            return EPurchase::LimitReached;
        }
        if (Gold < (bRemote ? RemoteAmmo42mmCost : LocalAmmo42mmCost))
        {
            return EPurchase::InsufficientGold;
        }
        return EPurchase::Accepted;
    }

    EPurchase PurchaseAmmo42mm(const FRMUCFieldPointEffects& Effects, bool bAlive, int& Gold,
        int& TeamPurchasedAmmo42mm, int& Allowance42mm, EPurchaseMode Mode = EPurchaseMode::Local, double Elapsed = 0.0)
    {
        const auto Result = CheckAmmo42mmPurchase(Effects, bAlive, Gold, TeamPurchasedAmmo42mm, Mode, Elapsed);
        if (Result != EPurchase::Accepted) return Result;
        if (Mode == EPurchaseMode::Remote)
        {
            RemoteAmmo42mmOrders.push_back(Elapsed + RemoteAmmo42mmDelaySeconds);
            Gold -= RemoteAmmo42mmCost;
            TeamPurchasedAmmo42mm += RemoteAmmo42mmAmount;
        }
        else
        {
            Gold -= LocalAmmo42mmCost;
            TeamPurchasedAmmo42mm += LocalAmmo42mmAmount;
            Allowance42mm += LocalAmmo42mmAmount;
        }
        return Result;
    }

    int DeliverRemoteAmmo42mm(double Elapsed, int& Allowance42mm)
    {
        int Delivered = 0;
        while (HasPendingRemoteAmmo42mm() && Elapsed + TimeTolerance >= RemoteAmmo42mmOrders.front())
        {
            RemoteAmmo42mmOrders.pop_front();
            Delivered += RemoteAmmo42mmAmount;
        }
        Allowance42mm += Delivered;
        return Delivered;
    }

    int FortressReserve(const FRMUCFieldPointEffects& Effects) const
    {
        return std::max(0, Effects.FortressReserveCapacity - FortressAmmoSpent);
    }

    bool ConsumeFortressRound(const FRMUCFieldPointEffects& Effects, int Cost = 1)
    {
        if (Cost <= 0 || FortressReserve(Effects) < Cost)
        {
            return false;
        }
        FortressAmmoSpent += Cost;
        return true;
    }

private:
    static constexpr double TimeTolerance = 1e-9;
    static constexpr double CombatTimeoutSeconds = 6.0;
    double LastCombat = -CombatTimeoutSeconds;
    double FractionalRecovery = 0.0;
    int ClaimedFreeAmmoMinutes = 0;
    int FortressAmmoSpent = 0;
    std::deque<double> RemoteAmmoOrders;
    std::deque<double> RemoteAmmo42mmOrders;
    std::deque<double> RemoteHealOrders;

    double EnhancedHealingAfter() const { return std::max(240.0, LastCombat + CombatTimeoutSeconds); }

    static double ZoneHealingFactor(int OwnBaseHp, const FRMUCFieldPointEffects& Effects)
    {
        return FRMUCFieldRules::LogisticsFactor(OwnBaseHp) * (Effects.bSupply ? 1.0 : (Effects.bFullOutpost ? 0.5 : 0.0));
    }
};

// RMUC 2027 V1.0.0 §5.4.2 & §5.1.1:
// 42mm projectile damage masking on enemy robots, Outpost, and Base.
class FRMUC42mmDamageMask
{
public:
    static constexpr double TimeTolerance = 1e-9;
    static constexpr double DeadOfflineGraceSeconds = 3.0;
    static constexpr double IdleNoFireMaskSeconds = 4.0;
    static constexpr double MaxAllowedPacketLossRate = 0.05;

    void Reset() { *this = {}; }

    void Step(double Elapsed, bool bHeavyAlive, bool bHeavyOnline, int Allowance42mm, double PacketLossRate = 0.0)
    {
        LastPacketLossRate = PacketLossRate;
        if (PacketLossRate + TimeTolerance >= MaxAllowedPacketLossRate)
        {
            bHardMasked = true;
        }
        if (!bHeavyAlive || !bHeavyOnline)
        {
            if (DeadOrOfflineSince < 0.0) DeadOrOfflineSince = Elapsed;
            if (Elapsed - DeadOrOfflineSince + TimeTolerance >= DeadOfflineGraceSeconds)
            {
                bHardMasked = true;
            }
        }
        else
        {
            DeadOrOfflineSince = -1.0;
            PostDeathShots = 0;
            // Clears when Heavy is alive, online, allowance > 0, and comm packet loss < 5%
            if (Allowance42mm > 0 && PacketLossRate + TimeTolerance < MaxAllowedPacketLossRate)
            {
                bHardMasked = false;
            }
        }
    }

    // Call whenever a 42mm shot is fired by this team's Heavy robot.
    void RecordShot(double Elapsed, bool bHeavyAlive, int AllowanceBeforeShot)
    {
        LastShotAt = Elapsed;
        bHasFiredAtLeastOnce = true;
        if (AllowanceBeforeShot <= 0)
        {
            bHardMasked = true; // Over-fire at 0 allowance
        }
        if (!bHeavyAlive)
        {
            ++PostDeathShots;
            if (PostDeathShots >= 3)
            {
                bHardMasked = true; // 3rd 42mm shot after death
            }
        }
    }

    // Optional §5.1.1 / §5.4.2 4s continuous idle check (true when armed & >= 4s since last 42mm fire).
    bool IsIdleMasked(double Elapsed) const
    {
        return bHasFiredAtLeastOnce && (Elapsed - LastShotAt + TimeTolerance >= IdleNoFireMaskSeconds);
    }

    bool IsMasked(double Elapsed, bool bIncludeIdleCheck = false) const
    {
        return bHardMasked || (bIncludeIdleCheck && IsIdleMasked(Elapsed));
    }

    bool IsHardMasked() const { return bHardMasked; }
    int GetPostDeathShots() const { return PostDeathShots; }

private:
    bool bHardMasked = false;
    bool bHasFiredAtLeastOnce = false;
    double DeadOrOfflineSince = -1.0;
    double LastShotAt = -10.0;
    double LastPacketLossRate = 0.0;
    int PostDeathShots = 0;
};
