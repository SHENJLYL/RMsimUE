#include "RMUCGameReferee.h"
#include "VehicleRig.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"

void ARMUCGameReferee::StepEconomyTraversalProof()
{
    static const bool bEnabled = FParse::Param(FCommandLine::Get(), TEXT("RefereeEconomyTraversalProof"));
    if (!bEnabled) return;
    static bool bFinished = false;
    if (bFinished || GameProgress != ERMUCGameProgress::Running || MatchElapsedSeconds < 0.2) return;
    bFinished = true;

    bool bPassed = true;
    int32 PassedCount = 0;
    int32 TotalCount = 0;
    auto Check = [&](bool bOk, const TCHAR* Name)
    {
        ++TotalCount;
        if (bOk) ++PassedCount;
        else UE_LOG(LogTemp, Error, TEXT("RMUC_ECONOMY_TRAVERSAL_FAIL %s"), Name);
        UE_LOG(LogTemp, Display, TEXT("RMUC_ECONOMY_TRAVERSAL_CHECK %s=%d"), Name, bOk ? 1 : 0);
        bPassed &= bOk;
    };

    // =========================================================================
    // 1. Tech Core 1-4 Assembly, 10s Coin Income (Rulebook p.84 example), Level Cap & Defense
    // =========================================================================
    {
        FRMUCTechCoreRules TC;
        using Res = FRMUCTechCoreRules::EAssemblyResult;
        Check(TC.CompleteAssembly(0, 2, 30.0) == Res::TimeLocked, TEXT("tc_l2_time_locked_at_30s"));
        Check(TC.CompleteAssembly(0, 2, 60.0) == Res::PrerequisiteNotMet, TEXT("tc_l2_prereq_before_l1"));
        Check(TC.CompleteAssembly(0, 1, 10.0) == Res::Accepted, TEXT("tc_l1_first_ok"));
        Check(TC.Get(0).CoinsPer10s == 40 && TC.HeavyLevel(0) == 5 && TC.HeavyMaxHp(0) == 450 && TC.TeamLevelCap(0) == 5,
            TEXT("tc_l1_rewards"));
        Check(TC.CompleteAssembly(0, 2, 65.0) == Res::Accepted, TEXT("tc_l2_first_ok"));
        Check(TC.Get(0).CoinsPer10s == 60 && TC.HeavyLevel(0) == 7 && TC.HeavyMaxHp(0) == 500 && TC.TeamLevelCap(0) == 7,
            TEXT("tc_l2_rewards_cap7"));
        Check(TC.CompleteAssembly(0, 3, 119.0) == Res::TimeLocked, TEXT("tc_l3_time_locked_at_119s"));
        Check(TC.CompleteAssembly(0, 3, 125.0) == Res::Accepted, TEXT("tc_l3_first_ok"));
        Check(TC.Get(0).CoinsPer10s == 80 && TC.HeavyLevel(0) == 10 && TC.HeavyMaxHp(0) == 600 &&
            TC.TeamLevelCap(0) == 10 && TC.PermanentDefencePercent(0) == 25 && TC.Is42mmUnlocked(0, 125.0),
            TEXT("tc_l3_rewards_cap10_def25_42mm"));

        // Rulebook p.84 exact example: L1(+40) + L2(+20) + L3(+20) + L2 repeat(+8) + L1 repeat(+4) = 92 G / 10s
        Check(TC.CompleteAssembly(0, 2, 130.0) == Res::Accepted, TEXT("tc_l2_repeat_ok"));
        Check(TC.CompleteAssembly(0, 1, 135.0) == Res::Accepted, TEXT("tc_l1_repeat_ok"));
        Check(TC.Get(0).CoinsPer10s == 92, TEXT("tc_rulebook_example_92_per_10s"));

        std::array<int, 2> Gold{800, 800};
        const auto Paid = TC.Step(10.0, 145.0, Gold);
        Check(Paid[0] == 92 && Gold[0] == 892 && Paid[1] == 0 && Gold[1] == 800, TEXT("tc_10s_payout_exact"));

        // L4 time lock, mutual exclusion, 45s timeout, once-only, permanent 50% defense
        Check(TC.StartAssembly(0, 4, 179.0) == Res::TimeLocked, TEXT("tc_l4_time_locked_at_179s"));
        Check(TC.StartAssembly(0, 4, 185.0) == Res::Accepted, TEXT("tc_l4_start_ok"));
        Check(TC.StartAssembly(1, 1, 190.0) == Res::BusyOrBlockedByOpponent, TEXT("tc_l4_blocks_opponent"));
        Check(TC.CompleteAssembly(0, 4, 231.0) == Res::Expired, TEXT("tc_l4_45s_timeout"));
        Check(TC.StartAssembly(0, 4, 232.0) == Res::Accepted && TC.CompleteAssembly(0, 4, 250.0) == Res::Accepted,
            TEXT("tc_l4_complete_ok"));
        Check(TC.PermanentDefencePercent(0) == 50 && TC.Get(0).CoinsPer10s == 132, TEXT("tc_l4_def50_plus40"));
        Check(TC.StartAssembly(0, 4, 260.0) == Res::Level4AlreadyCompleted, TEXT("tc_l4_once_only"));

        // Fallback 42mm unlock formula: 300 - M/50 - 2N/3
        Check(FMath::IsNearlyEqual(FRMUCTechCoreRules::Fallback42mmUnlockSeconds(1500, 30), 250.0, 1e-6),
            TEXT("tc_42mm_fallback_formula"));
        Check(!TC.Is42mmUnlocked(1, 249.0, 1500, 30) && TC.Is42mmUnlocked(1, 250.0, 1500, 30),
            TEXT("tc_42mm_fallback_boundary"));
    }

    // =========================================================================
    // 2. Remote Heal (§5.3.1 & Table 5-7)
    // =========================================================================
    {
        Check(FRMUCSupplyRules::RemoteHealCost(0.0) == 50, TEXT("remote_heal_cost_t0"));
        Check(FRMUCSupplyRules::RemoteHealCost(1.0) == 51, TEXT("remote_heal_cost_t1"));
        Check(FRMUCSupplyRules::RemoteHealCost(60.0) == 70, TEXT("remote_heal_cost_t60"));
        Check(FRMUCSupplyRules::RemoteHealCost(180.0) == 110, TEXT("remote_heal_cost_t180"));
        Check(FRMUCSupplyRules::RemoteHealCost(420.0) == 190, TEXT("remote_heal_cost_t420"));

        FRMUCSupplyRules Supply;
        int Gold = 500;
        int Hp = 100;
        const int MaxHp = 400;
        Supply.MarkCombat(10.0);
        Check(Supply.PurchaseRemoteHeal(true, Gold, 15.0) == FRMUCSupplyRules::EPurchase::Unavailable,
            TEXT("remote_heal_blocked_in_combat"));
        Check(Supply.PurchaseRemoteHeal(true, Gold, 16.0) == FRMUCSupplyRules::EPurchase::Accepted,
            TEXT("remote_heal_accepted_out_of_combat"));
        const int ExpectedCost = FRMUCSupplyRules::RemoteHealCost(16.0); // 50 + ceil(5.333) = 56
        Check(Gold == 500 - ExpectedCost && Supply.HasPendingRemoteHeal(), TEXT("remote_heal_gold_deducted"));
        Check(Supply.DeliverRemoteHeal(21.9, true, MaxHp, Hp) == 0 && Hp == 100, TEXT("remote_heal_waits_6s"));
        const int Restored = Supply.DeliverRemoteHeal(22.0, true, MaxHp, Hp);
        Check(Restored == 240 && Hp == 340 && !Supply.HasPendingRemoteHeal(), TEXT("remote_heal_restores_60pct"));

        // Death inside 6s window cancels remote heal with NO gold refund
        const int GoldBefore2 = Gold;
        Check(Supply.PurchaseRemoteHeal(true, Gold, 60.0) == FRMUCSupplyRules::EPurchase::Accepted, TEXT("remote_heal_order2"));
        Check(Gold == GoldBefore2 - 70, TEXT("remote_heal_order2_deducted"));
        int DeadHp = 0;
        Check(Supply.DeliverRemoteHeal(63.0, false, MaxHp, DeadHp) == 0 && !Supply.HasPendingRemoteHeal(),
            TEXT("remote_heal_cancelled_on_death"));
        Check(Gold == GoldBefore2 - 70, TEXT("remote_heal_no_refund_on_death"));
    }

    // =========================================================================
    // 3. 42mm Ammo Ledger & Damage Masking (§5.4.2 & Table 5-7)
    // =========================================================================
    {
        FRMUCSupplyRules Supply;
        FRMUCFieldPointEffects AtSupply;
        AtSupply.bSupply = true;
        int Gold = 2000;
        int Purchased42 = 0;
        int Allow42 = 0;
        Check(Supply.PurchaseAmmo42mm(AtSupply, true, Gold, Purchased42, Allow42, FRMUCSupplyRules::EPurchaseMode::Local, 10.0)
            == FRMUCSupplyRules::EPurchase::Accepted && Gold == 1990 && Purchased42 == 1 && Allow42 == 1,
            TEXT("ammo42_local_10g_1rd"));
        Check(Supply.PurchaseAmmo42mm({}, true, Gold, Purchased42, Allow42, FRMUCSupplyRules::EPurchaseMode::Remote, 10.0)
            == FRMUCSupplyRules::EPurchase::Accepted && Gold == 1840 && Purchased42 == 11 && Allow42 == 1,
            TEXT("ammo42_remote_150g_10rd_pending"));
        Check(Supply.DeliverRemoteAmmo42mm(15.9, Allow42) == 0 && Allow42 == 1, TEXT("ammo42_remote_waits_6s"));
        Check(Supply.DeliverRemoteAmmo42mm(16.0, Allow42) == 10 && Allow42 == 11, TEXT("ammo42_remote_delivered"));
        Purchased42 = 95;
        Check(Supply.PurchaseAmmo42mm({}, true, Gold, Purchased42, Allow42, FRMUCSupplyRules::EPurchaseMode::Remote, 20.0)
            == FRMUCSupplyRules::EPurchase::LimitReached, TEXT("ammo42_100_team_cap"));

        FRMUC42mmDamageMask Mask;
        Mask.Step(10.0, true, true, 5, 0.0);
        Check(!Mask.IsMasked(10.0), TEXT("mask42_clear_initial"));
        // Dead > 3s masks
        Mask.Step(20.0, false, true, 5, 0.0);
        Check(!Mask.IsMasked(20.0), TEXT("mask42_dead_0s_not_yet"));
        Mask.Step(23.0, false, true, 5, 0.0);
        Check(Mask.IsMasked(23.0), TEXT("mask42_dead_3s_masked"));
        // Revive with allowance > 0 clears
        Mask.Step(25.0, true, true, 5, 0.0);
        Check(!Mask.IsMasked(25.0), TEXT("mask42_revive_clears"));
        // Over-fire at 0 allowance masks
        Mask.RecordShot(26.0, true, 0);
        Check(Mask.IsMasked(26.0), TEXT("mask42_overfire_masks"));
        Mask.Step(27.0, true, true, 0, 0.0);
        Check(Mask.IsMasked(27.0), TEXT("mask42_stays_masked_zero_allow"));
        Mask.Step(28.0, true, true, 2, 0.0);
        Check(!Mask.IsMasked(28.0), TEXT("mask42_clears_with_allow"));
        // 3rd shot after death masks
        Mask.RecordShot(30.0, false, 2);
        Mask.RecordShot(30.5, false, 1);
        Check(!Mask.IsMasked(30.5), TEXT("mask42_2_post_death_shots_ok"));
        Mask.RecordShot(31.0, false, 1);
        Check(Mask.IsMasked(31.0), TEXT("mask42_3rd_post_death_shot_masks"));
        // 4s idle check + 5% comm packet loss
        Mask.Step(32.0, true, true, 2, 0.0);
        Check(!Mask.IsMasked(32.0, true) && Mask.IsMasked(35.0, true), TEXT("mask42_4s_idle_check"));
        Mask.Step(36.0, true, true, 2, 0.05);
        Check(Mask.IsMasked(36.0), TEXT("mask42_comm_loss_5pct_masks"));
    }

    // =========================================================================
    // 4. Full RMUC 2027 Terrain Traversal Buffs & Official 24 CAD Zones (§5.6.4.5)
    // =========================================================================
    {
        using Card = ERMUCHighlandCard;
        Check(FieldZones.GetTraversalZones().Num() == 24, TEXT("cad_24_traversal_zones_loaded"));
        int32 CadRefHits = 0;
        for (const FRMUCFieldZone& Z : FieldZones.GetTraversalZones())
        {
            const FRMUCFieldZone* Found = FieldZones.FindTraversalZoneAt(Z.ReferenceM);
            if (Found && Found->Id == Z.Id) ++CadRefHits;
        }
        Check(CadRefHits == 24, TEXT("cad_24_traversal_zones_hit_tested"));

        FRMUCHighlandTraversal Tr;
        // 4A. Road (X=3s, 25% def / 5s, 15s CD, +300 first-time XP)
        Tr.Observe(Card::RedRoadLower, 10.0, true);
        Tr.Observe(Card::None, 11.0, true);
        Tr.Observe(Card::RedRoadUpper, 12.5, true);
        Check(Tr.EffectiveDefencePercent(12.5) == 25 && FMath::IsNearlyEqual(Tr.DefenceRemaining(12.5), 5.0, 1e-6) &&
            Tr.ConsumePendingFirstTimeXp() == 300, TEXT("trav_road_25pct_5s_300xp"));
        // Road 15s cooldown blocks re-trigger at t=20s, allows at t=28s
        Tr.Observe(Card::None, 19.0, true);
        Tr.Observe(Card::RedRoadLower, 19.5, true);
        Tr.Observe(Card::RedRoadUpper, 20.5, true);
        Check(Tr.EffectiveDefencePercent(20.5) == 0 && Tr.ConsumePendingFirstTimeXp() == 0, TEXT("trav_road_15s_cooldown_blocks"));
        Tr.Observe(Card::None, 27.0, true);
        Tr.Observe(Card::RedRoadLower, 27.5, true);
        Tr.Observe(Card::RedRoadUpper, 28.5, true);
        Check(Tr.EffectiveDefencePercent(28.5) == 25 && Tr.ConsumePendingFirstTimeXp() == 0, TEXT("trav_road_after_cd_no_dup_xp"));

        // 4B. Interruption cancels sequence
        Tr.Observe(Card::None, 40.0, true);
        Tr.Observe(Card::RedTunnel1A, 41.0, true);
        Tr.Observe(Card::Other, 41.5, true);
        Tr.Observe(Card::RedTunnel1B, 42.0, true);
        Check(Tr.EffectiveDefencePercent(42.0) == 0, TEXT("trav_interruption_cancels"));

        // 4C. ThroughTunnel (A -> Mid -> B within 3s => 1.5x cooling / 120s + 300 first-time tunnel XP)
        Tr.Observe(Card::None, 50.0, true);
        Tr.Observe(Card::RedTunnel2B, 51.0, true);
        Tr.Observe(Card::RedTunnel2Mid, 52.0, true);
        Tr.Observe(Card::RedTunnel2A, 53.5, true);
        Check(FMath::IsNearlyEqual(Tr.EffectiveCoolingMultiplier(53.5), 1.5, 1e-6) &&
            FMath::IsNearlyEqual(Tr.CoolingRemaining(53.5), 120.0, 1e-6) &&
            Tr.EffectiveDefencePercent(53.5) == 0 &&
            Tr.ConsumePendingFirstTimeXp() == 300, TEXT("trav_through_tunnel_1_5x_120s_300xp"));

        // 4D. Cross-type stacking upgrade: holding ThroughTunnel (118s rem) + LeapTunnel (30s init) => 50% def for max(118,30)=118s!
        Tr.Observe(Card::None, 54.0, true);
        Tr.Observe(Card::RedTunnel1A, 54.5, true);
        Tr.Observe(Card::None, 55.0, true);
        Tr.Observe(Card::RedTunnel1B, 55.5, true);
        Check(Tr.HasStackedDefence(55.5) && Tr.EffectiveDefencePercent(55.5) == 50 &&
            FMath::IsNearlyEqual(Tr.DefenceRemaining(55.5), 118.0, 1e-6) &&
            FMath::IsNearlyEqual(Tr.EffectiveCoolingMultiplier(55.5), 1.5, 1e-6) &&
            Tr.ConsumePendingFirstTimeXp() == 0, TEXT("trav_cross_type_stack_50pct_max_dur"));

        // 4E. Death clears active buffs while preserving first-time XP flags
        Tr.Observe(Card::None, 60.0, false);
        Check(Tr.EffectiveDefencePercent(60.0) == 0 && FMath::IsNearlyEqual(Tr.EffectiveCoolingMultiplier(60.0), 1.0, 1e-6) &&
            Tr.HasClaimedFirstRoad() && Tr.HasClaimedFirstTunnel(), TEXT("trav_death_clears_keeps_first_xp"));

        // 4F. Highland (X=5s, 25% def / 30s + 300 XP) + Road => 50% stacked def for max(28, 5) = 28s
        Tr.Observe(Card::BlueLower, 70.0, true);
        Tr.Observe(Card::BlueUpper, 74.5, true);
        Check(Tr.EffectiveDefencePercent(74.5) == 25 && FMath::IsNearlyEqual(Tr.DefenceRemaining(74.5), 30.0, 1e-6) &&
            Tr.ConsumePendingFirstTimeXp() == 300, TEXT("trav_highland_5s_25pct_30s_300xp"));
        Tr.Observe(Card::BlueRoadLower, 75.5, true);
        Tr.Observe(Card::BlueRoadUpper, 76.5, true);
        Check(Tr.HasStackedDefence(76.5) && Tr.EffectiveDefencePercent(76.5) == 50 &&
            FMath::IsNearlyEqual(Tr.DefenceRemaining(76.5), 28.0, 1e-6), TEXT("trav_highland_plus_road_50pct_28s"));
    }

    // =========================================================================
    // 5. Referee Live Integration: Level Cap Freeze, Tech Core Structure Defense, Sentry Seat Isolation
    // =========================================================================
    {
        // Tech Core structure defense (non-dart reduced by 25%/50%, dart bypasses defense!)
        TechCoreRules.Reset();
        MatchElapsedSeconds = 200.0;
        Check(ComputeStructureHitDamage(FieldTeam::Blue, FieldTeam::Red, 20, false) == 20, TEXT("struct_dmg_base_20"));
        Check(RequestTechCoreAssembly(true, 1) && RequestTechCoreAssembly(true, 2) && RequestTechCoreAssembly(true, 3),
            TEXT("ref_tc_l1_l2_l3_live"));
        Check(ComputeStructureHitDamage(FieldTeam::Blue, FieldTeam::Red, 20, false) == 15, TEXT("struct_dmg_l3_def25_is_15"));
        Check(ComputeStructureHitDamage(FieldTeam::Blue, FieldTeam::Red, 1000, true) == 1000, TEXT("struct_dmg_dart_bypasses_tc"));
        Check(RequestTechCoreAssembly(true, 4), TEXT("ref_tc_l4_live"));
        Check(ComputeStructureHitDamage(FieldTeam::Blue, FieldTeam::Red, 20, false) == 10, TEXT("struct_dmg_l4_def50_is_10"));

        // Infantry XP cap freeze (Lv 5 before L2, unlocks Lv 7 after L2, Lv 10 after L3)
        TechCoreRules.Reset();
        FMatchRobotSlot TestInfantry;
        TestInfantry.Team = FieldTeam::Red;
        TestInfantry.RobotNumber = 3;
        TestInfantry.State.Hp = 200;
        TestInfantry.TeamLevelCap = 5;
        AwardInfantryExperience(TestInfantry, 40000, false); // Try to jump straight to Lv 9
        Check(TestInfantry.Level() == 5 && TestInfantry.State.ExperienceTenths == 22000, TEXT("xp_frozen_at_cap_lv5"));
        AwardInfantryExperience(TestInfantry, 5000, false); // Still at cap -> no XP gained
        Check(TestInfantry.State.ExperienceTenths == 22000, TEXT("xp_no_gain_while_at_cap"));
        Check(RequestTechCoreAssembly(true, 1) && RequestTechCoreAssembly(true, 2), TEXT("xp_unlock_cap_lv7"));
        AwardInfantryExperience(TestInfantry, 50000, false);
        Check(TestInfantry.Level() == 7 && TestInfantry.State.ExperienceTenths == 33000, TEXT("xp_frozen_at_cap_lv7"));
        Check(RequestTechCoreAssembly(true, 3), TEXT("xp_unlock_cap_lv10"));
        AwardInfantryExperience(TestInfantry, 50000, false);
        Check(TestInfantry.Level() == 10 && TestInfantry.State.ExperienceTenths == 50000, TEXT("xp_reaches_lv10"));

        // Sentry seat isolation check: Commander mode & ROS sentry seat must NOT count as local human vehicle seat
        const bool bPrevCmd = bCommanderSeatActive;
        bCommanderSeatActive = true;
        Check(!IsLocalHumanVehicleSeat(), TEXT("seat_isolation_commander_blocks_sentry_audio_buffs"));
        bCommanderSeatActive = bPrevCmd;
    }

    // =========================================================================
    // 6. Closed-Loop Chassis Supercap Governor: Preserve Burst Spin + Zero Overpower HP Loss
    // =========================================================================
    {
        auto RunChassisGovernorSim = [](double InitLimitW, double SwitchLimitW, double SwitchAtS,
            double CmdVx, double CmdYaw, double DurationS, double& OutPeakYaw, double& OutMinBufJ, double& OutOverpowerDmg)
        {
            double ActualVx = CmdVx > 0.1 ? CmdVx : 0.0;
            double ActualYaw = 0.0;
            double BufJ = 60.0;
            double RefAccum = 0.0;
            OutPeakYaw = 0.0;
            OutMinBufJ = 60.0;
            OutOverpowerDmg = 0.0;
            constexpr double Dt = 0.02;       // 50 Hz physics / command loop
            constexpr double InertiaTau = 0.25; // Realistic swerve wheel spin-down lag
            const double LagAlpha = 1.0 - FMath::Exp(-Dt / InertiaTau);
            for (double T = 0.0; T < DurationS; T += Dt)
            {
                const double LimitW = (SwitchAtS > 0.0 && T >= SwitchAtS) ? SwitchLimitW : InitLimitW;
                const double MeasuredW = 12.0 + 4.025 * ActualVx * ActualVx + 1.8 * ActualYaw * ActualYaw;
                double GovVx = CmdVx, GovVy = 0.0, GovYaw = CmdYaw;
                ApplyRMUCChassisPowerGovernor(GovVx, GovVy, GovYaw, LimitW, BufJ, MeasuredW);
                ActualVx = FMath::Lerp(ActualVx, GovVx, LagAlpha);
                ActualYaw = FMath::Lerp(ActualYaw, GovYaw, LagAlpha);
                OutPeakYaw = FMath::Max(OutPeakYaw, FMath::Abs(ActualYaw));
                RefAccum += Dt;
                if (RefAccum >= 0.1 - 1e-9)
                {
                    RefAccum -= 0.1;
                    const double PowW = 12.0 + 4.025 * ActualVx * ActualVx + 1.8 * ActualYaw * ActualYaw;
                    const double NetW = PowW - LimitW;
                    if (NetW > 0.0)
                    {
                        BufJ = FMath::Max(0.0, BufJ - NetW * 0.1);
                        if (BufJ <= 1e-6)
                            OutOverpowerDmg += ComputeRMUCOverpowerDamagePerTick(PowW, LimitW, BufJ, 400);
                    }
                    else
                    {
                        BufJ = FMath::Min(60.0, BufJ + (-NetW) * 0.1);
                    }
                    OutMinBufJ = FMath::Min(OutMinBufJ, BufJ);
                }
            }
        };

        double PeakYaw = 0.0, MinBuf = 0.0, Dmg = 0.0;
        // 100W ATTACK stationary burst (9.5 rad/s requested): must reach >8.5 rad/s burst AND never burn buffer!
        RunChassisGovernorSim(100.0, 100.0, -1.0, 0.0, 9.5, 12.0, PeakYaw, MinBuf, Dmg);
        Check(PeakYaw >= 8.5 && MinBuf >= 10.0 && Dmg == 0.0, TEXT("gov_100w_burst_spin_zero_overpower"));
        // 150W MOVE stationary burst (10.5 rad/s requested): must reach >9.5 rad/s burst AND never burn buffer!
        RunChassisGovernorSim(150.0, 150.0, -1.0, 0.0, 10.5, 12.0, PeakYaw, MinBuf, Dmg);
        Check(PeakYaw >= 9.5 && MinBuf >= 10.0 && Dmg == 0.0, TEXT("gov_150w_burst_spin_zero_overpower"));
        // 100W sprint + spin (4.5 m/s + 2.5 rad/s): zero overpower!
        RunChassisGovernorSim(100.0, 100.0, -1.0, 4.5, 2.5, 12.0, PeakYaw, MinBuf, Dmg);
        Check(MinBuf >= 10.0 && Dmg == 0.0, TEXT("gov_100w_sprint_spin_zero_overpower"));
        // Sudden MOVE(150W) -> ATTACK(100W) mid-sprint (4.5 m/s + 3.8 rad/s): zero overpower!
        RunChassisGovernorSim(150.0, 100.0, 2.0, 4.5, 3.8, 12.0, PeakYaw, MinBuf, Dmg);
        Check(MinBuf >= 10.0 && Dmg == 0.0, TEXT("gov_stance_drop_150_to_100_zero_overpower"));
    }

    // =========================================================================
    // 7. RMUC 2027 §5.7.4 Game-ified Radar Marking, Vulnerability, Double Vuln (2/2) & 3x3 EM Decryption
    // =========================================================================
    {
        FRMUCRadarRules R;
        // 7a. Realistic slower Accurate LOS progression (MaxPositiveSlope=5.5): crosses P >= 100 in 21 ticks (10.5s)
        bool bCrossed100 = false;
        for (int32 Tick = 0; Tick < 21; ++Tick)
        {
            if (R.RecordSample(true, true, 7, ERMUCRadarSampleQuality::Accurate)) bCrossed100 = true;
        }
        Check(bCrossed100 && R.EnemyMarkProgress(true, 7) >= 100.0 && R.EnemyMarkProgress(true, 7) < 120.0,
            TEXT("radar_p_crosses_100_tier"));
        Check(R.IsEnemyMarkedOnMinimap(true, 7), TEXT("radar_minimap_fog_unlocks_at_100"));
        Check(!R.IsEnemyMarkedOnMinimap(true, 3), TEXT("radar_unmarked_enemy_stays_hidden"));
        Check(R.EffectiveVulnerabilityOnRobot(false, 7) == 15, TEXT("radar_vuln_15pct_in_100_120"));

        // 4 more Accurate samples push P >= 120 -> 20% vuln
        for (int32 Tick = 0; Tick < 4; ++Tick) R.RecordSample(true, true, 7, ERMUCRadarSampleQuality::Accurate);
        Check(R.EnemyMarkProgress(true, 7) >= 120.0 && R.EffectiveVulnerabilityOnRobot(false, 7) == 20,
            TEXT("radar_vuln_20pct_above_120"));

        // 7b. Friendly self-tag threshold P >= 50
        for (int32 Tick = 0; Tick < 12; ++Tick) R.RecordSample(true, false, 3, ERMUCRadarSampleQuality::Accurate);
        Check(R.IsFriendlyTaggedOnMinimap(true, 3), TEXT("radar_friendly_tagged_at_50"));

        // 7c. Death/respawn preserves P and resets slope x = 0 (§5.7.4)
        const double SavedP = R.EnemyMarkProgress(true, 7);
        R.OnRobotDeathOrRespawn(false, 7);
        Check(FMath::IsNearlyEqual(R.EnemyMarkProgress(true, 7), SavedP, 1e-6) &&
            FMath::IsNearlyEqual(R.Teams[0].EnemyTracks[7].Slope, 0.0, 1e-6),
            TEXT("radar_respawn_keeps_p_resets_slope"));

        // 7d. Double Vulnerability: 60s cumulative charge (max 2 per match) -> 20% -> 40%, then exhausted (2/2)
        R.Step(30.0, true, false);
        Check(R.Teams[0].DoubleVulnCharges == 0 && FMath::IsNearlyEqual(R.Teams[0].DoubleVulnAccumSec, 30.0, 1e-6),
            TEXT("radar_double_vuln_accum_30s"));
        R.Step(30.0, true, false);
        Check(R.Teams[0].DoubleVulnCharges == 1, TEXT("radar_double_vuln_charge_earned_at_60s"));
        Check(R.TriggerDoubleVulnerability(true), TEXT("radar_double_vuln_trigger_ok"));
        Check(R.Teams[0].DoubleVulnUsed == 1 && !R.IsDoubleVulnExhausted(true), TEXT("radar_double_vuln_used_1_of_2"));
        Check(R.EffectiveVulnerabilityOnRobot(false, 7) == 40, TEXT("radar_double_vuln_doubles_20_to_40"));
        Check(!R.TriggerDoubleVulnerability(true), TEXT("radar_double_vuln_no_overlap"));

        // 7e. 3-level EM Jammer suppression blocks enemy vulnerability AND halts double-vuln accumulation
        Check(R.UpgradeJammerLevel(false), TEXT("radar_blue_jammer_lv1"));
        Check(R.IsRadarSuppressed(true) && R.EffectiveVulnerabilityOnRobot(false, 7) == 0,
            TEXT("radar_jammer_suppresses_vuln_to_0"));
        const double AccumBeforeJam = R.Teams[0].DoubleVulnAccumSec;
        R.Step(10.0, true, false);
        Check(FMath::IsNearlyEqual(R.Teams[0].DoubleVulnAccumSec, AccumBeforeJam, 1e-6),
            TEXT("radar_jammer_halts_double_vuln_accum"));

        // 7f. Counter-Decryption flip even from a 2-level deficit (Blue Lv.2 vs Red Lv.0 -> Red flips to Lv.2 vs Blue Lv.1!)
        R.SetJammerLevelForTest(false, 2);
        R.SetJammerLevelForTest(true, 0);
        Check(R.IsRadarSuppressed(true), TEXT("radar_suppressed_under_2lv_deficit"));
        R.ApplyCounterDecryptionSuccess(true);
        Check(!R.IsRadarSuppressed(true) && R.IsRadarSuppressed(false) &&
            R.Teams[0].JammerLevel == 2 && R.Teams[1].JammerLevel == 1 &&
            R.EffectiveVulnerabilityOnRobot(false, 7) == 40,
            TEXT("radar_counter_decryption_flips_2lv_deficit"));

        // Earn and burn 2nd Double Vulnerability charge -> strictly exhausted (2/2)
        R.Step(60.0, true, false);
        Check(R.TriggerDoubleVulnerability(true) && R.Teams[0].DoubleVulnUsed == 2,
            TEXT("radar_double_vuln_used_2_of_2"));
        R.Step(90.0, true, false);
        Check(R.IsDoubleVulnExhausted(true) && R.Teams[0].DoubleVulnCharges == 0 && !R.TriggerDoubleVulnerability(true),
            TEXT("radar_double_vuln_exhausted_cap_2"));

        // 7g. Occlusion blind-spot decay drops P below 100 and re-hides enemy on minimap
        for (int32 Tick = 0; Tick < 18; ++Tick) R.RecordSample(true, true, 7, ERMUCRadarSampleQuality::Miss);
        Check(!R.IsEnemyMarkedOnMinimap(true, 7) && R.EffectiveVulnerabilityOnRobot(false, 7) == 0,
            TEXT("radar_occlusion_clears_mark_and_vuln"));

        // 7h. All 9 EM Decryption Puzzle Variants (3 Stages x 3 Modes) + Stage 3 penalties + Timeout/Abort
        for (int32 Stage = 1; Stage <= 3; ++Stage)
        {
            // Mode 0: CipherSeq
            FRMUCRadarDecryptionPuzzle P0;
            P0.Begin(true, Stage, ERMUCDecryptMode::CipherSeq, 100u + Stage);
            int32 InvCount = 0;
            for (int32 K = 0; K < P0.SeqLen; ++K) if (P0.SeqInverted[K]) ++InvCount;
            Check(P0.SeqLen == 3 + Stage && InvCount == Stage - 1,
                *FString::Printf(TEXT("decrypt_cipher_stage%d_params"), Stage));
            if (Stage == 3)
            {
                Check(P0.InputDir(P0.ExpectedCipherDir(0)) == ERMUCDecryptOutcome::InProgress && P0.SeqIndex == 1,
                    TEXT("decrypt_cipher_s3_step1"));
                const auto WrongDir = FRMUCRadarDecryptionPuzzle::OppositeDir(P0.ExpectedCipherDir(1));
                Check(P0.InputDir(WrongDir) == ERMUCDecryptOutcome::InProgress && P0.SeqIndex == 0,
                    TEXT("decrypt_cipher_s3_wrong_resets_seq"));
            }
            ERMUCDecryptOutcome Res0 = ERMUCDecryptOutcome::InProgress;
            for (int32 K = 0; K < P0.SeqLen; ++K) Res0 = P0.InputDir(P0.ExpectedCipherDir(K));
            Check(Res0 == ERMUCDecryptOutcome::Solved && !P0.bActive,
                *FString::Printf(TEXT("decrypt_cipher_stage%d_solved"), Stage));

            // Mode 1: PhaseSync
            FRMUCRadarDecryptionPuzzle P1;
            P1.Begin(true, Stage, ERMUCDecryptMode::PhaseSync, 200u + Stage);
            Check(P1.PhaseLayersNeeded == Stage + 1,
                *FString::Printf(TEXT("decrypt_phase_stage%d_params"), Stage));
            if (Stage == 3)
            {
                P1.PhaseCursor = P1.PhaseWindowCenter;
                Check(P1.InputConfirm() == ERMUCDecryptOutcome::InProgress && P1.PhaseLayersLocked == 1,
                    TEXT("decrypt_phase_s3_lock1"));
                P1.PhaseCursor = P1.PhaseWindowCenter > 0.5 ? 0.01 : 0.99;
                Check(P1.InputConfirm() == ERMUCDecryptOutcome::InProgress && P1.PhaseLayersLocked == 0,
                    TEXT("decrypt_phase_s3_miss_rollback"));
            }
            ERMUCDecryptOutcome Res1 = ERMUCDecryptOutcome::InProgress;
            for (int32 L = 0; L < P1.PhaseLayersNeeded; ++L)
            {
                P1.PhaseCursor = P1.PhaseWindowCenter;
                Res1 = P1.InputConfirm();
            }
            Check(Res1 == ERMUCDecryptOutcome::Solved && !P1.bActive,
                *FString::Printf(TEXT("decrypt_phase_stage%d_solved"), Stage));

            // Mode 2: FreqMatrix
            FRMUCRadarDecryptionPuzzle P2;
            P2.Begin(true, Stage, ERMUCDecryptMode::FreqMatrix, 300u + Stage);
            ERMUCDecryptOutcome Res2 = ERMUCDecryptOutcome::InProgress;
            for (int32 C = 0; C < P2.FreqCount && Res2 == ERMUCDecryptOutcome::InProgress; ++C)
            {
                while (P2.FreqSelected != C) P2.InputDir(ERMUCDecryptDir::Right);
                int32 Guard = 0;
                while (P2.FreqCurrent[C] != P2.FreqTarget[C] && Guard++ < 16 && Res2 == ERMUCDecryptOutcome::InProgress)
                {
                    const bool bNeedUp = P2.FreqCurrent[C] < P2.FreqTarget[C];
                    const bool bPressUp = P2.FreqInverted[C] ? !bNeedUp : bNeedUp;
                    Res2 = P2.InputDir(bPressUp ? ERMUCDecryptDir::Up : ERMUCDecryptDir::Down);
                }
            }
            if (P2.bFreqRequiresConfirm && Res2 == ERMUCDecryptOutcome::InProgress)
            {
                Check(P2.AreAllFreqAligned(), TEXT("decrypt_freq_s3_aligned_before_confirm"));
                Res2 = P2.InputConfirm();
            }
            Check(Res2 == ERMUCDecryptOutcome::Solved && !P2.bActive,
                *FString::Printf(TEXT("decrypt_freq_stage%d_solved"), Stage));
        }

        // Timeout & Abort paths
        {
            FRMUCRadarDecryptionPuzzle PT;
            PT.Begin(true, 2, ERMUCDecryptMode::PhaseSync, 404u);
            Check(PT.Step(20.0) == ERMUCDecryptOutcome::FailedTimeout && !PT.bActive, TEXT("decrypt_timeout_fails"));
            PT.Begin(true, 1, ERMUCDecryptMode::CipherSeq, 405u);
            Check(PT.Abort() == ERMUCDecryptOutcome::FailedAborted && !PT.bActive, TEXT("decrypt_abort_fails"));
        }

        // 7i. End-to-end Referee damage math integration with RadarRules (100 raw -> 115 / 140 / 100 when jammed)
        const ERMUCGameProgress SavedProg = GameProgress;
        GameProgress = ERMUCGameProgress::Running;
        RadarRules.Reset();
        for (int32 Tick = 0; Tick < 21; ++Tick) RadarRules.RecordSample(true, true, 4, ERMUCRadarSampleQuality::Accurate);
        FMatchRobotSlot Victim;
        Victim.Team = FieldTeam::Blue;
        Victim.RobotNumber = 4;
        Victim.State.Hp = 400;
        StepRfidAndBuffsSlot(Victim, 0.02);
        Check(Victim.State.RadarVulnerabilityPercent == 15 && Victim.State.BuffVulnerability == 15,
            TEXT("referee_applies_15pct_radar_vuln"));
        ApplyRobotDamage(Victim, nullptr, 0, 100, ERMUCHpDeductionReason::ArmorHit);
        Check(Victim.State.Hp == 285, TEXT("referee_damage_100_becomes_115_under_15pct_radar"));

        // Elevate to P >= 120 + Double Vuln (40%) -> 100 raw becomes 140 damage
        for (int32 Tick = 0; Tick < 4; ++Tick) RadarRules.RecordSample(true, true, 4, ERMUCRadarSampleQuality::Accurate);
        RadarRules.Step(60.0, true, false);
        Check(RequestRadarDoubleVulnerability(true), TEXT("referee_request_double_vuln_ok"));
        StepRfidAndBuffsSlot(Victim, 0.02);
        Check(Victim.State.RadarVulnerabilityPercent == 40, TEXT("referee_applies_40pct_double_vuln"));
        Victim.State.Hp = 400;
        ApplyRobotDamage(Victim, nullptr, 0, 100, ERMUCHpDeductionReason::ArmorHit);
        Check(Victim.State.Hp == 260, TEXT("referee_damage_100_becomes_140_under_40pct_double_vuln"));

        // Blue raises jammer Lv.1 -> radar vuln drops to 0% -> 100 raw becomes 100 damage
        Check(RequestRadarJammerUpgrade(false), TEXT("referee_request_jammer_ok"));
        StepRfidAndBuffsSlot(Victim, 0.02);
        Check(Victim.State.RadarVulnerabilityPercent == 0, TEXT("referee_jammer_zeroes_radar_vuln"));
        Victim.State.Hp = 400;
        ApplyRobotDamage(Victim, nullptr, 0, 100, ERMUCHpDeductionReason::ArmorHit);
        Check(Victim.State.Hp == 300, TEXT("referee_damage_100_returns_to_100_when_jammed"));

        // 7j. AI Commander jammer fallback climb & proactive escalation (never stalls after failed counter-decryption)
        RadarRules.Reset();
        const double SavedElapsed = MatchElapsedSeconds;
        const bool SavedCmd = bCommanderSeatActive;
        const bool SavedDartOnly = bDartOnlyTestMode;
        bCommanderSeatActive = true;
        bDartOnlyTestMode = false;
        bFriendlyRed = true;
        RadarRules.SetJammerLevelForTest(true, 2); // Red Commander ahead Lv.2 vs Blue AI Lv.0
        RadarRules.ApplyCounterDecryptionFailure(false); // Simulate Blue AI just failed decryption
        StepRadarAutoCommander();
        Check(RadarRules.Teams[1].JammerLevel == 1, TEXT("radar_ai_climbs_jammer_after_decrypt_fail"));
        RadarRules.Reset();
        MatchElapsedSeconds = 160.0; // Late-match pacing -> Blue AI proactively climbs Lv.0 -> 1 -> 2 -> 3
        for (int32 StepIdx = 0; StepIdx < 3; ++StepIdx)
        {
            RadarRules.Step(20.0, false, false);
            StepRadarAutoCommander();
        }
        Check(RadarRules.Teams[1].JammerLevel == 3, TEXT("radar_ai_proactively_escalates_to_lv3"));
        MatchElapsedSeconds = SavedElapsed;
        bCommanderSeatActive = SavedCmd;
        bDartOnlyTestMode = SavedDartOnly;

        RadarRules.Reset();
        CommanderDecryptPuzzle.Reset();
        GameProgress = SavedProg;
    }

    // =========================================================================
    // 8. RMUC 2027 §§3.2.1/4.3.2.2/5.1.1/7.2.2.3 Autonomous Micro-Aerial System
    // =========================================================================
    {
        FRMUCAerialSystemRules Air;
        Air.Reset();
        FRMUCAerialFieldTargets Targets;
        std::array<FRMUCAerialImpactEvent, 8> Impacts{};
        std::array<FRMUCAerialPenaltyEvent, 8> Penalties{};
        int32 ImpactCount = 0, PenaltyCount = 0;

        // 8a. R47: No rotor spin or takeoff before 07:00 match start
        for (int32 S = 0; S < 200; ++S) Air.Step(0.05, false, Targets, Impacts, ImpactCount, Penalties, PenaltyCount);
        Check(Air.Teams[0].Drones[0].State == ERMUCAerialState::DockedReady &&
            Air.Teams[0].Drones[0].RotorRpm01 == 0.0, TEXT("aerial_r47_no_takeoff_prematch"));

        // 8a2. Hangar 45-deg edge-aligned footprint & all 4 docked drones' outer silhouettes strictly inside CAD pad (±18.0 cm)
        bool bAllInsideCadPad = (FRMUCAerialSystemRules::HangarBaseHalfCm <= FRMUCAerialSystemRules::CadInnerDeckHalfCm);
        for (bool bRedSide : { true, false })
        {
            const FRMUCAerialVec3 HC = FRMUCAerialSystemRules::HangarCenterCm(bRedSide);
            for (int32 Slot = 0; Slot < FRMUCAerialSystemRules::DronesPerTeam; ++Slot)
            {
                const FRMUCAerialVec3 BP = FRMUCAerialSystemRules::BayDockPosCm(bRedSide, Slot);
                const double DX = BP.X - HC.X;
                const double DY = BP.Y - HC.Y;
                // Rotate back by -45 deg into CAD Hangar Platform local frame
                const double Cos45 = 0.7071067811865475244;
                const double LocalU =  DX * Cos45 + DY * Cos45;
                const double LocalV = -DX * Cos45 + DY * Cos45;
                const double MaxExtent = FMath::Max(FMath::Abs(LocalU), FMath::Abs(LocalV)) +
                    FRMUCAerialSystemRules::DroneMaxOuterHalfSpanCm;
                if (MaxExtent > FRMUCAerialSystemRules::CadInnerDeckHalfCm) bAllInsideCadPad = false;
            }
        }
        Check(bAllInsideCadPad, TEXT("aerial_hangar_and_4_drones_strictly_inside_cad_pad"));

        // 8a3. Impact hit success rate strictly <= 25% (verify 400 deterministic strike rolls)
        {
            FRMUCAerialSystemRules StatAir;
            StatAir.Reset(0x2027C0FFEE123456ULL);
            int32 StatHits = 0;
            constexpr int32 StatTrials = 400;
            for (int32 K = 0; K < StatTrials; ++K)
            {
                if (StatAir.RollImpactSuccess()) ++StatHits;
            }
            Check(FRMUCAerialSystemRules::ImpactSuccessProbability <= 0.25 &&
                StatHits > 0 && StatHits * 100 <= 25 * StatTrials,
                TEXT("aerial_impact_success_rate_le_25pct"));
        }

        // 8b. Autonomous launch, patrol, and 200-dmg strike against enemy Outpost middle armor (reduced cadence + <=25% hit prob)
        bool bHitOutpost200 = false;
        bool bSawAirborneTilt = false;
        for (int32 S = 0; S < 4000; ++S) // Up to 200s simulated
        {
            Air.Step(0.05, true, Targets, Impacts, ImpactCount, Penalties, PenaltyCount);
            if (Air.Teams[0].Drones[0].IsAirborne() && FMath::Abs(Air.Teams[0].Drones[0].PitchRad) > 0.05)
                bSawAirborneTilt = true;
            for (int32 K = 0; K < ImpactCount; ++K)
            {
                if (Impacts[K].bAttackerRed && Impacts[K].bHitOutpost && Impacts[K].RawDamage == 200)
                    bHitOutpost200 = true;
            }
            if (bHitOutpost200 && bSawAirborneTilt) break;
        }
        Check(bSawAirborneTilt, TEXT("aerial_6dof_takeoff_and_tilt"));
        Check(bHitOutpost200, TEXT("aerial_outpost_middle_armor_200_strike"));

        // 8c. Once enemy Outpost falls and Base protection drops, drones dive onto Base upper armor for 200 dmg
        Targets.bBlueOutpostAlive = false;
        Targets.bBlueBaseProtected = false;
        bool bHitBase200 = false;
        for (int32 S = 0; S < 4000 && !bHitBase200; ++S)
        {
            Air.Step(0.05, true, Targets, Impacts, ImpactCount, Penalties, PenaltyCount);
            for (int32 K = 0; K < ImpactCount; ++K)
            {
                if (Impacts[K].bAttackerRed && !Impacts[K].bHitOutpost && Impacts[K].RawDamage == 200)
                    bHitBase200 = true;
            }
        }
        Check(bHitBase200, TEXT("aerial_unprotected_base_armor_200_strike"));

        // 8d. Referee structure hit integration (200 damage applied to enemy Outpost & Base)
        const ERMUCGameProgress SavedProg2 = GameProgress;
        GameProgress = ERMUCGameProgress::Running;
        FieldRules.Reset(false);
        const int32 OutpostBefore = FieldRules.Get(FieldTeam::Blue).OutpostHp;
        const int32 AppliedOutpost = ApplyFieldStructureHit(false, true, true, 200, false);
        Check(AppliedOutpost == 200 && FieldRules.Get(FieldTeam::Blue).OutpostHp == OutpostBefore - 200,
            TEXT("aerial_referee_outpost_minus_200hp"));
        GameProgress = SavedProg2;

        // 8e. 4Wh low-battery automatic RTB -> Hangar Recharging -> 2nd sortie relaunch
        FRMUCAerialDrone& D0 = Air.Teams[0].Drones[0];
        D0.State = ERMUCAerialState::OrbitPatrol;
        D0.PosCm = { 260.0, -180.0, 290.0 };
        D0.BatteryWh = 0.80; // 20% <= 22% RTB threshold
        bool bEnteredRtb = false, bEnteredRecharge = false, bRelaunched = false;
        const int32 PrevSortie = D0.SortieCount;
        for (int32 S = 0; S < 700; ++S)
        {
            Air.Step(0.05, true, Targets, Impacts, ImpactCount, Penalties, PenaltyCount);
            if (D0.State == ERMUCAerialState::ReturningToBase) bEnteredRtb = true;
            if (D0.State == ERMUCAerialState::Recharging) bEnteredRecharge = true;
            if (bEnteredRecharge && D0.SortieCount > PrevSortie && D0.IsAirborne())
            {
                bRelaunched = true;
                break;
            }
        }
        Check(bEnteredRtb && bEnteredRecharge && bRelaunched, TEXT("aerial_4wh_rtb_recharge_relaunch"));

        // 8f. R48 out-of-bounds red-card grounding & R49 crash grounding
        FRMUCAerialDrone& D1 = Air.Teams[0].Drones[1];
        D1.State = ERMUCAerialState::OrbitPatrol;
        D1.PosCm = { 1450.0, 0.0, 280.0 }; // Outside 1390cm boundary -> R48!
        Air.Step(0.05, true, Targets, Impacts, ImpactCount, Penalties, PenaltyCount);
        Check(D1.State == ERMUCAerialState::GroundedR48 && PenaltyCount >= 1 && Penalties[0].bIsR48OutOfBounds,
            TEXT("aerial_r48_out_of_bounds_grounded"));

        FRMUCAerialDrone& D2 = Air.Teams[0].Drones[2];
        D2.State = ERMUCAerialState::OrbitPatrol;
        D2.PosCm = { 200.0, 0.0, 260.0 };
        D2.RollRad = 1.45; // Extreme attitude instability -> R49!
        Air.Step(0.05, true, Targets, Impacts, ImpactCount, Penalties, PenaltyCount);
        Check(D2.State == ERMUCAerialState::GroundedR49 && PenaltyCount >= 1 && !Penalties[0].bIsR48OutOfBounds,
            TEXT("aerial_r49_instability_grounded"));

        // 8g. Procedural 3D hangar + 8 micro-quadcopter visual spawn & sync sanity check
        Check(GetWorld() && AerialVisuals.Spawn(*GetWorld()), TEXT("aerial_3d_visuals_spawn_ok"));
        AerialVisuals.Sync(Air, 10.0);
        AerialRules.Reset();
        AerialVisuals.Sync(AerialRules, 0.0);

        // 8h. Red Commander GetFriendlyRobots canonical [7, 3, 4] ordering check
        {
            const TArray<FMatchRobotSlot> SavedRobots = MatchRobots;
            const bool bSavedFriendly = bFriendlyRed;
            bFriendlyRed = true;
            MatchRobots.Reset();
            auto PushSlot = [&](FieldTeam T, int32 Num)
            {
                FMatchRobotSlot S;
                S.Vehicle = Rig;
                S.Team = T;
                S.RobotNumber = Num;
                MatchRobots.Add(S);
            };
            PushSlot(FieldTeam::Red, 4);
            PushSlot(FieldTeam::Blue, 7);
            PushSlot(FieldTeam::Red, 7);
            PushSlot(FieldTeam::Red, 3);
            TArray<AVehicleRig*> RedVehs;
            TArray<int32> RedNums;
            GetFriendlyRobots(RedVehs, RedNums);
            Check(RedVehs.Num() == 3 && RedNums.Num() == 3 &&
                RedNums[0] == 7 && RedNums[1] == 3 && RedNums[2] == 4,
                TEXT("red_commander_spectate_all_3_friendly_robots"));
            MatchRobots = SavedRobots;
            bFriendlyRed = bSavedFriendly;
        }
    }

    UE_LOG(LogTemp, Display, TEXT("RMUC_ECONOMY_TRAVERSAL_PROOF passed=%d checks=%d/%d"),
        bPassed ? 1 : 0, PassedCount, TotalCount);
    FPlatformMisc::RequestExitWithStatus(false, bPassed ? 0 : 2);
}
#endif
