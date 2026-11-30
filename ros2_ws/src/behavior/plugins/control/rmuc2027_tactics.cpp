#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "behaviortree_cpp/decorator_node.h"
#include "behaviortree_ros2/plugins.hpp"
#include "dji_referee_protocol/msg/allowed_shoot.hpp"
#include "dji_referee_protocol/msg/constants.hpp"
#include "dji_referee_protocol/msg/damage_state.hpp"
#include "dji_referee_protocol/msg/field_event.hpp"
#include "dji_referee_protocol/msg/game_status.hpp"
#include "dji_referee_protocol/msg/rfid_status.hpp"
#include "dji_referee_protocol/msg/robot_heat.hpp"
#include "dji_referee_protocol/msg/robot_hp.hpp"
#include "dji_referee_protocol/msg/robot_performance.hpp"
#include "dji_referee_protocol/msg/robot_position.hpp"
#include "dji_referee_protocol/msg/self_color.hpp"
#include "dji_referee_protocol/msg/sentry_decision_sync.hpp"
#include "example_interfaces/msg/float32.hpp"
#include "geometry_msgs/msg/twist.hpp"
#include "nav_msgs/msg/occupancy_grid.hpp"
#include "nlohmann/json.hpp"
#include "pb_rm_interfaces/msg/gimbal_cmd.hpp"
#include "std_msgs/msg/int32.hpp"
#include "std_msgs/msg/string.hpp"
#include "std_msgs/msg/u_int32.hpp"

namespace
{
using Json = nlohmann::json;
using WallClock = std::chrono::steady_clock;

constexpr double kPi = 3.14159265358979323846;
// Enemy home supply safety boundary (meters in map frame).
// Allow advancing up to +/-8.0m to engage AFK/overheated/overpowered enemies across the enemy half,
// while staying clear of the deep enemy base/supply corner (>9.5m).
constexpr double kEnemyRampBoundaryX = 9.5;
constexpr double kChaseClampX = 8.0;
constexpr double kChaseClampY = 5.0;
constexpr double kChaseHoldDistM = 3.2;
constexpr double kChaseStandoffM = 2.4;

// Official RMUC 2027 outpost armor center in ROS map frame (m)
constexpr double kRedOutpostX = 3.10;
constexpr double kRedOutpostY = 3.89;
constexpr double kOutpostArmorZ = 1.49;
constexpr double kHighlandMuzzleZ = 0.72;  // highland z=0.30 + sentry muzzle height ~0.42
constexpr double kRedBaseX = 11.50;
constexpr double kRedBaseY = 0.0;

// Enemy memory extrapolation parameters
constexpr double kMemoryExpireSec = 18.0;
constexpr double kMemoryScanSec = 12.0;
constexpr double kMemoryDecayTauSec = 2.5;

double WrapAngle(double a)
{
  return std::atan2(std::sin(a), std::cos(a));
}

enum class Mode : std::size_t
{
  RefereeUnavailable, Wait, Inactive, NavigationUnavailable, Patrol, OwnOutpostHeal, OwnBaseSupply,
  OwnOutpostAttack, OwnOutpostRebuild, EnemyOutpostAttack, EnemyOutpostCapture, EnemyFortress,
  EnemyBaseAttack, OwnFortress, OwnRune, ChaseEnemy, LocalAmmoExchange
};

constexpr std::array ModeNames{
  "referee_unavailable", "wait", "inactive", "navigation_unavailable", "patrol",
  "own_outpost_heal", "own_base_supply",
  "own_outpost_attack", "own_outpost_rebuild", "enemy_outpost_attack", "enemy_outpost_capture",
  "enemy_fortress", "enemy_base_attack", "own_fortress", "own_rune", "chase_enemy", "local_ammo_exchange"
};
constexpr auto Index(Mode mode) { return static_cast<std::size_t>(mode); }
constexpr bool HasRoute(Mode mode)
{
  return Index(mode) >= Index(Mode::Patrol) && mode != Mode::LocalAmmoExchange;
}
constexpr bool HasStaticPort(Mode mode)
{
  return HasRoute(mode) && mode != Mode::ChaseEnemy;
}
constexpr bool IsOutpostAttack(Mode mode)
{
  return mode == Mode::OwnOutpostAttack || mode == Mode::EnemyOutpostAttack;
}
constexpr bool CanEngageHold(Mode mode)
{
  return mode == Mode::Patrol || IsOutpostAttack(mode) ||
    mode == Mode::EnemyBaseAttack || mode == Mode::ChaseEnemy;
}

struct Referee
{
  int progress;
  int hp;
  int max_hp;
  int armor_id;
  int hp_deduction_reason;
  bool is_hp_deduced;
  double body_yaw_rad;
  int ammo;
  int heat;
  int heat_limit;
  std::string stance;
  double stance_cooldown_s;
  double power_limit_w;
  double buffer_energy_j;
  int opponent_hp;
  std::array<bool, 6> enemy_alive;
  int own_base_hp;
  int own_outpost_hp;
  int enemy_base_hp;
  int enemy_outpost_hp;
  bool shooter_locked;
  bool own_outpost_available;
  bool own_outpost_active;
  bool own_outpost_card;
  bool enemy_outpost_card;
  bool own_outpost_controlled;
  bool own_outpost_enemy_owned;
  bool own_outpost_enemy_controlled;
  bool enemy_outpost_hostile;
  bool enemy_base_protected;
  bool enemy_base_open;
  bool own_fortress_available;
  bool own_fortress_active;
  bool enemy_fortress_available;
  bool enemy_fortress_active;
  double enemy_fortress_progress_s;
  double enemy_fortress_required_s;
  bool supply_active;
  bool local_ammo_available;
  bool remote_ammo_available;
  bool remote_ammo_pending;
  bool own_outpost_enemy_temp_ctrl = false;
  bool captured_outpost_enemy_temp_ctrl = false;
  bool own_outpost_parked = false;
  bool enemy_outpost_parked = false;
  bool simulator = false;
  bool local_ammo_exchange_active = false;
  int stage_remain_time = 420;
  bool own_central_highland_card = false;
  bool rune_vision_ready = false;
  std::string rune_phase = "idle";
  int rune_chances = 0;
  bool rune_large = false;
  double rune_effective_buff_s = 0.0;
  bool rune_teammate_active = false;

  static Referee Decode(const Json & data, bool red)
  {
    const auto & game = data.at("game_status");
    const auto & robot = data.at("robot_status");
    const auto & sites = data.at("field_devices");
    const auto & own = sites.at(red ? "red" : "blue");
    const auto & enemy = sites.at(red ? "blue" : "red");
    const auto & rfid = data.at("rfid_status");
    const char * outpost_card = red ? "outpost_card_red_occupied" : "outpost_card_blue_occupied";
    const char * highland_card = red ? "central_highland_card_red_occupied" : "central_highland_card_blue_occupied";
    const int own_post_hp = own.at("outpost_hp");
    const bool own_outpost_enemy_owned = own.at("outpost_owner_red") != red;
    const bool full_outpost_control = own.at("outpost_control_full");
    const bool own_outpost_controlled =
      own.at("outpost_controller_red") == red && full_outpost_control;
    const std::string stance = data.value("sentry_stance", std::string("MOVE"));
    const double stance_cooldown_s = data.value("stance_cooldown_seconds", 0.0);
    const double default_power = (stance == "MOVE") ? 150.0 : 100.0;
    const double power_limit = data.value("chassis_power_limit_w", default_power);
    const auto & all_hp = data.at("all_robot_hp");
    const std::string ep = red ? "blue_" : "red_";
    const std::array<bool, 6> enemy_alive{
      all_hp.value(ep + "1_robot_hp", 0) > 0,
      all_hp.value(ep + "2_robot_hp", 0) > 0,
      all_hp.value(ep + "3_robot_hp", 0) > 0,
      all_hp.value(ep + "4_robot_hp", 0) > 0,
      all_hp.value(ep + "5_robot_hp", 0) > 0,
      all_hp.value(ep + "7_robot_hp", 0) > 0
    };
    const char * enemy_ctrl_key = red ? "outpost_control_blue_active" : "outpost_control_red_active";
    const bool enemy_post_hostile = enemy.at("outpost_owner_red") != red;
    const bool own_enemy_temp_ctrl =
      (!full_outpost_control && own.at("outpost_controller_red") != red) ||
      own.value(enemy_ctrl_key, false);
    const bool captured_enemy_temp_ctrl = !enemy_post_hostile && (
      (!enemy.value("outpost_control_full", true) && enemy.value("outpost_controller_red", !red) != red) ||
      enemy.value(enemy_ctrl_key, false));
    return {
      game.at("game_progress"), robot.at("current_hp"), robot.at("maximum_hp"),
      robot.value("armor_id", 0), robot.value("hp_deduction_reason", 0), robot.value("is_hp_deduced", false),
      robot.value("yaw_rad", 0.0),
      robot.at("projectile_allowance_17mm"), robot.at("shooter_17mm_1_barrel_heat"),
      robot.at("shooter_barrel_heat_limit"),
      stance,
      stance_cooldown_s,
      power_limit,
      data.value("chassis_buffer_energy_j", 60.0),
      all_hp.at(red ? "blue_7_robot_hp" : "red_7_robot_hp"),
      enemy_alive,
      own.at("base_hp"), own_post_hp, enemy.at("base_hp"), enemy.at("outpost_hp"),
      data.value("shooter_locked", true),
      own_post_hp > 0 && !own_outpost_enemy_owned && own_outpost_controlled &&
        own.value("can_heal_at_own_outpost", true),
      rfid.at("friendly_outpost_gain_point"),
      own.value(outpost_card, false), enemy.value(outpost_card, false),
      own_outpost_controlled,
      own_outpost_enemy_owned, full_outpost_control && !own_outpost_controlled,
      enemy_post_hostile, enemy.at("base_protected"), enemy.at("base_armor_open"),
      own.value("own_fortress_available", false), own.value("fortress_active", false),
      own.value("enemy_fortress_available", false), own.value("enemy_fortress_active", false),
      own.value("enemy_fortress_armor_progress_s", 0.0), own.value("enemy_fortress_armor_required_s", 10.0),
      own.at("supply_active"), own.at("local_ammo_purchase_available"),
      own.value("remote_ammo_purchase_available", false), own.value("remote_ammo_purchase_pending", false),
      own_enemy_temp_ctrl, captured_enemy_temp_ctrl,
      own.value("outpost_rotor_parked", false), enemy.value("outpost_rotor_parked", false), true,
      own.value("local_ammo_exchange_active", own.at("supply_active").get<bool>()),
      game.value("stage_remain_time", 420),
      own.value(highland_card, false),
      data.value("rune_vision_ready", false) && sites.value("rune_mesh_bound", false),
      own.value("rune_phase", std::string("idle")),
      own.value("rune_chances", 0),
      own.value("rune_large", false),
      own.value("rune_effective_buff_seconds", 0.0),
      own.value("rune_teammate_active", false)
    };
  }
};

struct EnemyMemorySlot
{
  bool valid = false;
  double last_x = 0.0;
  double last_y = 0.0;
  double vx = 0.0;
  double vy = 0.0;
  WallClock::time_point last_seen{};

  std::pair<double, double> Predict(double age_sec) const
  {
    const double t = std::max(0.0, age_sec);
    // Damped constant-velocity extrapolation: predicts direction of motion while saturating cleanly
    const double eff_dt = kMemoryDecayTauSec * (1.0 - std::exp(-t / kMemoryDecayTauSec));
    const double px = std::clamp(last_x + vx * eff_dt, -12.5, 12.5);
    const double py = std::clamp(last_y + vy * eff_dt, -6.5, 6.5);
    return {px, py};
  }
};

struct MemoryPrediction
{
  bool valid = false;
  int label = -1;
  double pred_x = 0.0;
  double pred_y = 0.0;
  double age_sec = 999.0;
};

struct VisionInfo
{
  bool enemy_visible = false;
  bool has_enemy_xy = false;
  double enemy_x = 0.0;
  double enemy_y = 0.0;
  double distance_m = 99.0;
  bool has_self_xy = false;
  double self_x = 0.0;
  double self_y = 0.0;
  MemoryPrediction memory{};
  nav_msgs::msg::OccupancyGrid::ConstSharedPtr navigation_map;
};

std::optional<bool> CardContact(Mode mode, const Referee & ref)
{
  switch (mode) {
    case Mode::OwnOutpostHeal: return ref.own_outpost_active;
    case Mode::OwnOutpostRebuild: return ref.own_outpost_card;
    case Mode::OwnBaseSupply: return ref.supply_active;
    case Mode::EnemyOutpostCapture: return ref.enemy_outpost_card;
    case Mode::OwnFortress: return ref.own_fortress_active;
    case Mode::EnemyFortress: return ref.enemy_fortress_active;
    case Mode::OwnRune: return ref.own_central_highland_card;
    default: return std::nullopt;
  }
}

struct Inputs
{
  std::mutex mutex;
  bool side_auto = true;
  bool side_red = true;
  bool side_known = false;
  // Primary native dji_referee_protocol state (works identically in simulator AND real robot!)
  bool dji_referee_seen = false;
  WallClock::time_point dji_referee_received{};
  Referee dji_referee{
    0, 400, 400, 0, 0, false, 0.0, 300, 0, 260, "MOVE", 0.0, 150.0, 60.0, 400,
    {true, true, true, true, true, true},
    10000, 1000, 10000, 1000, false, true, false, false, false, true, false, false,
    true, true, false, false, false, false, false, 0.0, 10.0, false, false, false, false
  };
  bool dji_damage_pending = false;
  int dji_gold = 800;
  // Optional simulator-only enrichment overlay (/rmsim/referee/state)
  std::optional<Referee> sim_referee;
  WallClock::time_point referee_received{};
  bool nav_topic_seen = false;
  bool nav_ready = false;
  WallClock::time_point nav_received{};
  bool enemy_vehicle_visible = false;
  int observed_vehicle_label = -1;
  std::int64_t observed_vehicle_track = -1;
  std::int64_t observed_vehicle_stamp = -1;
  int distinct_vehicle_observations = 0;
  WallClock::time_point enemy_vehicle_seen{};
  bool has_enemy_xy = false;
  double enemy_x = 0.0;
  double enemy_y = 0.0;
  double enemy_distance_m = 99.0;
  bool has_self_xy = false;
  double self_x = 0.0;
  double self_y = 0.0;
  std::array<EnemyMemorySlot, 6> enemy_memory{};
  nav_msgs::msg::OccupancyGrid::ConstSharedPtr navigation_map;
};

class Tactics : public BT::DecoratorNode
{
public:
  Tactics(const std::string & name, const BT::NodeConfig & config, const BT::RosNodeParams & params)
  : BT::DecoratorNode(name, config), node_(params.nh.lock())
  {
    if (!node_) {
      throw BT::RuntimeError("RMUC2027Tactics needs the runner ROS node");
    }
    const auto side = getInput<std::string>("side");
    if (side && (*side == "red" || *side == "blue")) {
      is_red_ = (*side == "red");
      side_auto_ = false;
      inputs_->side_auto = false;
      inputs_->side_red = is_red_;
      inputs_->side_known = true;
    } else {
      is_red_ = true;
      side_auto_ = true;
      inputs_->side_auto = true;
      inputs_->side_red = true;
      inputs_->side_known = false;
    }
    LoadRoutesForSide(is_red_, true);

    const auto qos = rclcpp::QoS(1).reliable();
    const auto dji_qos = rclcpp::QoS(5).reliable();
    navigation_map_ = node_->create_subscription<nav_msgs::msg::OccupancyGrid>(
      "/map", rclcpp::QoS(1).reliable().transient_local(),
      [inputs = inputs_](nav_msgs::msg::OccupancyGrid::ConstSharedPtr map) {
        std::lock_guard<std::mutex> lock(inputs->mutex);
        inputs->navigation_map = std::move(map);
      });

    // 1. Native dji_referee_protocol subscriptions (EXACT same topics in simulator and real robot!)
    dji_color_ = node_->create_subscription<dji_referee_protocol::msg::SelfColor>(
      "/referee/parsed/common/self_color", dji_qos,
      [inputs = inputs_](const dji_referee_protocol::msg::SelfColor & msg) {
        if (msg.color != dji_referee_protocol::msg::Constants::COLOR_RED &&
            msg.color != dji_referee_protocol::msg::Constants::COLOR_BLUE) {
          return;
        }
        std::lock_guard<std::mutex> lock(inputs->mutex);
        if (inputs->side_auto) {
          inputs->side_red = (msg.color == dji_referee_protocol::msg::Constants::COLOR_RED);
          inputs->side_known = true;
        }
      });
    dji_game_ = node_->create_subscription<dji_referee_protocol::msg::GameStatus>(
      "/referee/common/game_status", dji_qos,
      [inputs = inputs_](const dji_referee_protocol::msg::GameStatus & msg) {
        std::lock_guard<std::mutex> lock(inputs->mutex);
        inputs->dji_referee_seen = true;
        inputs->dji_referee_received = WallClock::now();
        inputs->dji_referee.progress = static_cast<int>(msg.game_progress);
        inputs->dji_referee.stage_remain_time = static_cast<int>(msg.stage_remain_time);
      });
    dji_perf_ = node_->create_subscription<dji_referee_protocol::msg::RobotPerformance>(
      "/referee/common/robot_performance", dji_qos,
      [inputs = inputs_](const dji_referee_protocol::msg::RobotPerformance & msg) {
        std::lock_guard<std::mutex> lock(inputs->mutex);
        inputs->dji_referee_seen = true;
        inputs->dji_referee_received = WallClock::now();
        if (inputs->side_auto && msg.robot_id > 0) {
          inputs->side_red = (msg.robot_id < 100);
          inputs->side_known = true;
        }
        inputs->dji_referee.hp = static_cast<int>(msg.current_hp);
        inputs->dji_referee.max_hp = std::max(1, static_cast<int>(msg.maximum_hp));
        inputs->dji_referee.heat_limit = static_cast<int>(msg.shooter_barrel_heat_limit);
        if (msg.chassis_power_limit > 0) {
          inputs->dji_referee.power_limit_w = static_cast<double>(msg.chassis_power_limit);
        }
        inputs->dji_referee.shooter_locked =
          (msg.current_hp == 0) || (!msg.power_management_shooter_output);
      });
    dji_hp_ = node_->create_subscription<dji_referee_protocol::msg::RobotHP>(
      "/referee/common/robot_hp", dji_qos,
      [inputs = inputs_](const dji_referee_protocol::msg::RobotHP & msg) {
        std::lock_guard<std::mutex> lock(inputs->mutex);
        inputs->dji_referee_seen = true;
        inputs->dji_referee_received = WallClock::now();
        const bool red = inputs->side_red;
        inputs->dji_referee.enemy_alive = {
          (red ? msg.blue_1_robot_hp : msg.red_1_robot_hp) > 0,
          (red ? msg.blue_2_robot_hp : msg.red_2_robot_hp) > 0,
          (red ? msg.blue_3_robot_hp : msg.red_3_robot_hp) > 0,
          (red ? msg.blue_4_robot_hp : msg.red_4_robot_hp) > 0,
          true,  // 2026 RobotHP omits robot 5; keep 5-armor tracking enabled
          (red ? msg.blue_7_robot_hp : msg.red_7_robot_hp) > 0
        };
        inputs->dji_referee.opponent_hp = static_cast<int>(red ? msg.blue_7_robot_hp : msg.red_7_robot_hp);
        inputs->dji_referee.own_base_hp = static_cast<int>(red ? msg.red_base_hp : msg.blue_base_hp);
        inputs->dji_referee.own_outpost_hp = static_cast<int>(red ? msg.red_outpost_hp : msg.blue_outpost_hp);
        inputs->dji_referee.enemy_base_hp = static_cast<int>(red ? msg.blue_base_hp : msg.red_base_hp);
        inputs->dji_referee.enemy_outpost_hp = static_cast<int>(red ? msg.blue_outpost_hp : msg.red_outpost_hp);
        inputs->dji_referee.own_outpost_available = (inputs->dji_referee.own_outpost_hp > 0);
        inputs->dji_referee.own_outpost_controlled = (inputs->dji_referee.own_outpost_hp > 0);
        inputs->dji_referee.enemy_outpost_hostile = (inputs->dji_referee.enemy_outpost_hp > 0);
        inputs->dji_referee.enemy_base_protected = (inputs->dji_referee.enemy_outpost_hp > 0);
        inputs->dji_referee.own_fortress_available = (inputs->dji_referee.own_outpost_hp == 0);
        for (std::size_t idx = 0; idx < 6; ++idx) {
          if (!inputs->dji_referee.enemy_alive[idx]) {
            inputs->enemy_memory[idx].valid = false;
          }
        }
      });
    dji_heat_ = node_->create_subscription<dji_referee_protocol::msg::RobotHeat>(
      "/referee/common/robot_heat", dji_qos,
      [inputs = inputs_](const dji_referee_protocol::msg::RobotHeat & msg) {
        std::lock_guard<std::mutex> lock(inputs->mutex);
        inputs->dji_referee_seen = true;
        inputs->dji_referee_received = WallClock::now();
        inputs->dji_referee.heat = static_cast<int>(msg.shooter_17mm_barrel_heat);
        inputs->dji_referee.buffer_energy_j = static_cast<double>(msg.buffer_energy);
      });
    dji_ammo_ = node_->create_subscription<dji_referee_protocol::msg::AllowedShoot>(
      "/referee/common/allowed_shoot", dji_qos,
      [inputs = inputs_](const dji_referee_protocol::msg::AllowedShoot & msg) {
        std::lock_guard<std::mutex> lock(inputs->mutex);
        inputs->dji_referee_seen = true;
        inputs->dji_referee_received = WallClock::now();
        inputs->dji_referee.ammo = static_cast<int>(msg.projectile_allowance_17mm);
        inputs->dji_gold = static_cast<int>(msg.remaining_gold_coin);
        inputs->dji_referee.local_ammo_available = (inputs->dji_gold >= 10);
      });
    dji_rfid_ = node_->create_subscription<dji_referee_protocol::msg::RFIDStatus>(
      "/referee/common/rfid_status", dji_qos,
      [inputs = inputs_](const dji_referee_protocol::msg::RFIDStatus & msg) {
        std::lock_guard<std::mutex> lock(inputs->mutex);
        inputs->dji_referee_seen = true;
        inputs->dji_referee_received = WallClock::now();
        const uint32_t bits = msg.detected_rfid_bits_low;
        inputs->dji_referee.own_fortress_active = ((bits & (1u << 17)) != 0u);
        inputs->dji_referee.own_outpost_active = ((bits & (1u << 18)) != 0u);
        inputs->dji_referee.own_outpost_card = inputs->dji_referee.own_outpost_active;
        inputs->dji_referee.supply_active = ((bits & ((1u << 19) | (1u << 20))) != 0u);
      });
    dji_field_ = node_->create_subscription<dji_referee_protocol::msg::FieldEvent>(
      "/referee/common/field_event", dji_qos,
      [inputs = inputs_](const dji_referee_protocol::msg::FieldEvent & msg) {
        std::lock_guard<std::mutex> lock(inputs->mutex);
        inputs->dji_referee_seen = true;
        inputs->dji_referee_received = WallClock::now();
        if (msg.supply_area_1) inputs->dji_referee.supply_active = true;
        if (msg.fortress_buff_point != 0) inputs->dji_referee.own_fortress_active = true;
        if (msg.outpost_buff_point != 0) inputs->dji_referee.own_outpost_active = true;
      });
    dji_damage_ = node_->create_subscription<dji_referee_protocol::msg::DamageState>(
      "/referee/common/damage_state", dji_qos,
      [inputs = inputs_](const dji_referee_protocol::msg::DamageState & msg) {
        std::lock_guard<std::mutex> lock(inputs->mutex);
        inputs->dji_referee_seen = true;
        inputs->dji_referee_received = WallClock::now();
        inputs->dji_referee.armor_id = static_cast<int>(msg.armor_id);
        inputs->dji_referee.hp_deduction_reason = static_cast<int>(msg.damage_type);
        inputs->dji_damage_pending = true;
      });
    dji_pos_ = node_->create_subscription<dji_referee_protocol::msg::RobotPosition>(
      "/referee/common/robot_position", dji_qos,
      [inputs = inputs_](const dji_referee_protocol::msg::RobotPosition & msg) {
        std::lock_guard<std::mutex> lock(inputs->mutex);
        inputs->dji_referee_seen = true;
        inputs->dji_referee_received = WallClock::now();
        inputs->dji_referee.body_yaw_rad = WrapAngle((90.0 - static_cast<double>(msg.angle)) * kPi / 180.0);
      });
    dji_sentry_sync_ = node_->create_subscription<dji_referee_protocol::msg::SentryDecisionSync>(
      "/referee/common/sentry_decision_sync", dji_qos,
      [inputs = inputs_](const dji_referee_protocol::msg::SentryDecisionSync & msg) {
        std::lock_guard<std::mutex> lock(inputs->mutex);
        inputs->dji_referee_seen = true;
        inputs->dji_referee_received = WallClock::now();
        if (msg.sentry_posture == dji_referee_protocol::msg::Constants::SENTRY_POSTURE_ATTACK) {
          inputs->dji_referee.stance = "ATTACK";
        } else if (msg.sentry_posture == dji_referee_protocol::msg::Constants::SENTRY_POSTURE_DEFENSE) {
          inputs->dji_referee.stance = "DEFENSE";
        } else if (msg.sentry_posture == dji_referee_protocol::msg::Constants::SENTRY_POSTURE_MOVE) {
          inputs->dji_referee.stance = "MOVE";
        }
        inputs->dji_referee.remote_ammo_available =
          msg.in_disengage && (msg.remaining_ammo_exchange >= 100) && (inputs->dji_gold >= 150);
      });

    // 2. Optional simulator-only enrichment overlay (/rmsim/referee/state) for RMUC2027 outpost-capture extras
    referee_ = node_->create_subscription<std_msgs::msg::String>(
      "/rmsim/referee/state", qos,
      [inputs = inputs_](const std_msgs::msg::String & msg) {
        try {
          const auto data = Json::parse(msg.data);
          std::lock_guard<std::mutex> lock(inputs->mutex);
          const bool msg_red = data.at("friendly_red").get<bool>();
          if (inputs->side_auto) {
            inputs->side_red = msg_red;
            inputs->side_known = true;
          } else if (msg_red != inputs->side_red) {
            return;
          }
          if (data.at("available") == true) {
            inputs->sim_referee = Referee::Decode(data, inputs->side_red);
            inputs->referee_received = WallClock::now();
            for (std::size_t idx = 0; idx < 6; ++idx) {
              if (!inputs->sim_referee->enemy_alive[idx]) {
                inputs->enemy_memory[idx].valid = false;
              }
            }
          } else {
            inputs->sim_referee.reset();
          }
        } catch (const Json::exception &) {
          std::lock_guard<std::mutex> lock(inputs->mutex);
          inputs->sim_referee.reset();
        }
      });
    nav_ = node_->create_subscription<std_msgs::msg::String>(
      "tactical_navigation_status", qos, [inputs = inputs_](const std_msgs::msg::String & msg) {
        const auto data = Json::parse(msg.data, nullptr, false);
        const bool active = data.is_object() && data.contains("phase") &&
          data["phase"] == "running" && data.contains("localization_map_verified") &&
          data["localization_map_verified"] == true && data.contains("initial_pose_sent") &&
          data["initial_pose_sent"] == true;
        std::lock_guard<std::mutex> lock(inputs->mutex);
        inputs->nav_topic_seen = true;
        inputs->nav_ready = active;
        inputs->nav_received = WallClock::now();
      });
    vision_track_ = node_->create_subscription<std_msgs::msg::String>(
      "tactical_vision_track", qos, [inputs = inputs_](const std_msgs::msg::String & msg) {
        const auto data = Json::parse(msg.data, nullptr, false);
        if (!data.is_object()) return;
        std::lock_guard<std::mutex> lock(inputs->mutex);
        if (data.contains("self_x") && data["self_x"].is_number() &&
            data.contains("self_y") && data["self_y"].is_number()) {
          inputs->has_self_xy = true;
          inputs->self_x = data["self_x"].get<double>();
          inputs->self_y = data["self_y"].get<double>();
        }
        const bool visible = data.value("visible", false);
        const int label = (data.contains("label") && data["label"].is_number_integer())
          ? data["label"].get<int>() : -1;
        // Support all fielded enemy vehicles (1-5 and 7 sentry), gated by referee alive HP
        const auto & alive_arr = inputs->sim_referee ? inputs->sim_referee->enemy_alive : inputs->dji_referee.enemy_alive;
        const bool has_ref = inputs->sim_referee.has_value() || inputs->dji_referee_seen;
        const bool is_vehicle = (label >= 0 && label <= 5) &&
          (!has_ref || alive_arr[static_cast<std::size_t>(label)]);
        if (inputs->sim_referee && visible) {
          const auto track = data.find("track_id");
          const auto stamp = data.find("observation_stamp_ns");
          const bool stamped = track != data.end() && track->is_number_integer() &&
            stamp != data.end() && stamp->is_number_integer();
          if (!is_vehicle || !stamped) {
            inputs->distinct_vehicle_observations = 0;
          } else {
            const auto id = track->get<std::int64_t>();
            const auto time = stamp->get<std::int64_t>();
            const bool same = label == inputs->observed_vehicle_label && id == inputs->observed_vehicle_track;
            if (!same || time < inputs->observed_vehicle_stamp || time - inputs->observed_vehicle_stamp > 220000000) {
              inputs->distinct_vehicle_observations = 1;
            } else if (time > inputs->observed_vehicle_stamp) {
              inputs->distinct_vehicle_observations = std::min(3, inputs->distinct_vehicle_observations + 1);
            }
            inputs->observed_vehicle_label = label;
            inputs->observed_vehicle_track = id;
            inputs->observed_vehicle_stamp = time;
          }
        }
        if (visible && is_vehicle) {
          const auto seen_now = WallClock::now();
          inputs->enemy_vehicle_visible = true;
          inputs->enemy_vehicle_seen = seen_now;
          if (data.contains("distance_m") && data["distance_m"].is_number()) {
            inputs->enemy_distance_m = data["distance_m"].get<double>();
          }
          if (data.contains("enemy_x") && data["enemy_x"].is_number() &&
              data.contains("enemy_y") && data["enemy_y"].is_number()) {
            const double ex = data["enemy_x"].get<double>();
            const double ey = data["enemy_y"].get<double>();
            const double evx = (data.contains("enemy_vx") && data["enemy_vx"].is_number())
              ? std::clamp(data["enemy_vx"].get<double>(), -4.0, 4.0) : 0.0;
            const double evy = (data.contains("enemy_vy") && data["enemy_vy"].is_number())
              ? std::clamp(data["enemy_vy"].get<double>(), -4.0, 4.0) : 0.0;
            inputs->has_enemy_xy = true;
            inputs->enemy_x = ex;
            inputs->enemy_y = ey;
            auto & slot = inputs->enemy_memory[static_cast<std::size_t>(label)];
            slot.valid = true;
            slot.last_x = ex;
            slot.last_y = ey;
            slot.vx = evx;
            slot.vy = evy;
            slot.last_seen = seen_now;
          }
        } else {
          inputs->enemy_vehicle_visible = false;
        }
      });
    spin_ = node_->create_publisher<example_interfaces::msg::Float32>("cmd_spin", qos);
    stop_ = node_->create_publisher<geometry_msgs::msg::Twist>("cmd_vel", qos);
    scan_ = node_->create_publisher<pb_rm_interfaces::msg::GimbalCmd>("gimbal_scan_cmd", qos);
    aim_ = node_->create_publisher<std_msgs::msg::Int32>("auto_aim_switch", qos);
    fire_ = node_->create_publisher<std_msgs::msg::Int32>("tactical_fire_permit", qos);
    priority_ = node_->create_publisher<std_msgs::msg::String>("tactical_target_priority", qos);
    ammo_ = node_->create_publisher<std_msgs::msg::UInt32>("tactical_ammo_purchase", qos);
    rune_req_ = node_->create_publisher<std_msgs::msg::UInt32>("tactical_rune_request", qos);
    stance_ = node_->create_publisher<std_msgs::msg::String>("tactical_sentry_stance", qos);
    state_ = node_->create_publisher<std_msgs::msg::String>("tactical_state", qos);
  }

  static BT::PortsList providedPorts()
  {
    BT::PortsList ports{
      BT::InputPort<std::string>("side"),
      BT::InputPort<std::string>("own_outpost_parked_view", std::string{}, "Parked RMUC simulator viewpoint"),
      BT::InputPort<std::string>("enemy_outpost_parked_view", std::string{}, "Parked RMUC simulator viewpoint"),
      BT::OutputPort<std::string>("route")
    };
    for (std::size_t i = Index(Mode::Patrol); i < ModeNames.size(); ++i) {
      if (HasStaticPort(static_cast<Mode>(i))) {
        ports.insert(BT::InputPort<std::string>(ModeNames[i]));
      }
    }
    return ports;
  }

  BT::NodeStatus tick() override
  {
    const double now = node_->now().seconds();
    const auto [ref, nav_ready, vision] = ReadInputs();
    const bool clock_reset = now < last_tick_;
    if (clock_reset) mode_.reset();
    if (clock_reset || (ref && ref->progress != 4)) {
      retry_at_.fill(0.0);
      next_purchase_ = 0.0;
      next_rune_request_ = 0.0;
      patrol_waypoint_ = 0;
      healing_ = false;
      reloading_ = false;
      heat_throttled_ = false;
      power_throttled_ = false;
      spin_boost_ = false;
      engaging_ = false;
      last_own_outpost_hp_ = -1;
      own_outpost_attacked_until_ = 0.0;
      last_enemy_outpost_hp_ = -1;
      captured_outpost_attacked_until_ = 0.0;
      last_self_hp_ = -1;
      self_under_attack_until_ = 0.0;
      last_stance_cmd_.clear();
      last_stance_cmd_at_ = -100.0;
      chase_route_.clear();
      chase_updated_at_ = 0.0;
      chase_entered_at_ = -100.0;
      chase_exited_at_ = -100.0;
      own_rune_entered_at_ = -100.0;
      scan_phase_ = 0.0;
    }
    const double dt = (last_tick_ > 0.0 && now >= last_tick_) ? std::min(0.25, now - last_tick_) : 0.05;
    last_tick_ = now;

    if (ref) {
      if ((last_own_outpost_hp_ > 0 && ref->own_outpost_hp < last_own_outpost_hp_ &&
           !ref->own_outpost_enemy_owned) || ref->own_outpost_enemy_temp_ctrl) {
        own_outpost_attacked_until_ = now + 10.0;
      }
      last_own_outpost_hp_ = ref->own_outpost_hp;

      // Also monitor a captured enemy outpost (now owned by us) for HP drop OR enemy temporary control!
      if ((last_enemy_outpost_hp_ > 0 && ref->enemy_outpost_hp < last_enemy_outpost_hp_ &&
           !ref->enemy_outpost_hostile) || ref->captured_outpost_enemy_temp_ctrl) {
        captured_outpost_attacked_until_ = now + 10.0;
      }
      last_enemy_outpost_hp_ = ref->enemy_outpost_hp;

      // Legal 0x0206 referee hurt detection: ignore self rule penalties (3=overheat, 4=overpower)
      const bool armor_hurt = (ref->hp_deduction_reason == 0) &&
        ((last_self_hp_ > 0 && ref->hp < last_self_hp_) || ref->is_hp_deduced);
      if (armor_hurt) {
        const bool fresh_attack = (now >= self_under_attack_until_ - 3.5);
        self_under_attack_until_ = now + 5.0;
        static constexpr std::array<double, 4> kArmorYawOffset{0.0, kPi * 0.5, kPi, -kPi * 0.5};
        const int aid = std::clamp(ref->armor_id, 0, 3);
        const double next_yaw = WrapAngle(ref->body_yaw_rad + kArmorYawOffset[static_cast<std::size_t>(aid)]);
        if (fresh_attack || std::abs(WrapAngle(next_yaw - hurt_search_yaw_)) > 0.6) {
          scan_phase_ = 0.0;  // Snap dead-center onto hit armor first before sweeping!
        }
        hurt_search_yaw_ = next_yaw;
      }
      last_self_hp_ = ref->hp;

      // Heat safety hysteresis: stop 35 below limit (225/260), resume 60 below (200/260)
      heat_throttled_ = heat_throttled_
        ? (ref->heat + 60 > ref->heat_limit)
        : (ref->heat + 35 >= ref->heat_limit);
      // Chassis buffer energy guard: drop spin if buffer < 20 J, resume >= 40 J
      power_throttled_ = power_throttled_
        ? (ref->buffer_energy_j < 40.0)
        : (ref->buffer_energy_j < 20.0);
      // Stationary supercap spin boost hysteresis: burst at 9.5 rad/s when buffer > 38 J, settle back < 25 J
      spin_boost_ = spin_boost_
        ? (ref->buffer_energy_j > 25.0)
        : (ref->buffer_energy_j > 38.0);
    }

    const bool simulated = ref && ref->simulator;
    const Mode next = Select(ref, nav_ready, vision, now);
    const bool parked_view = ref && (
      (next == Mode::OwnOutpostAttack && ref->own_outpost_enemy_owned && ref->own_outpost_hp > 0 &&
       ref->own_outpost_parked && !parked_outpost_views_[0].empty()) ||
      (next == Mode::EnemyOutpostAttack && ref->enemy_outpost_hostile && ref->enemy_outpost_hp > 0 &&
       ref->enemy_outpost_parked && !parked_outpost_views_[1].empty()));
    const bool changed_view = parked_view != use_parked_outpost_view_;
    const bool changed_mode = !mode_ || *mode_ != next;
    if (changed_view || (changed_mode && (parked_view || (ref && ref->simulator && IsOutpostAttack(next))))) {
      outpost_vantage_idx_ = 0;
      outpost_navigation_failures_ = 0;
    }
    use_parked_outpost_view_ = parked_view;
    if (changed_mode || changed_view) {
      if (mode_ && *mode_ == Mode::ChaseEnemy) chase_exited_at_ = now;
      if (next == Mode::ChaseEnemy) chase_entered_at_ = now;
      if (next == Mode::OwnRune) own_rune_entered_at_ = now;
      resetChild();
      stop_->publish(geometry_msgs::msg::Twist());
      mode_ = next;
      arrived_.reset();
      left_card_.reset();
      arrived_on_card_ = false;
      engaging_ = false;
      objective_hp_ = -1;
      progress_at_ = now;
      if (next == Mode::ChaseEnemy) {
        UpdateChaseRoute(vision, now, true, simulated);
      } else if (next == Mode::Patrol && vision.memory.valid) {
        SelectMemoryPatrolWaypoint(vision.memory);
      } else if (next == Mode::OwnRune && ref && ref->own_central_highland_card && vision.has_self_xy) {
        const double rx = is_red_ ? 2.60 : -2.60;
        const double ry = is_red_ ? -2.55 : 2.55;
        if (std::hypot(vision.self_x - rx, vision.self_y - ry) <= 0.90) {
          arrived_ = now;
          progress_at_ = now;
        }
      }
      active_route_ = RouteFor(next);
      RCLCPP_INFO(node_->get_logger(), "RMUC_TACTICS mode=%s route=%s",
        ModeNames[Index(next)], active_route_.c_str());
    } else if (next == Mode::ChaseEnemy && UpdateChaseRoute(vision, now, false, simulated)) {
      resetChild();
      if (chase_route_.empty()) stop_->publish(geometry_msgs::msg::Twist());
      arrived_.reset();
      active_route_ = chase_route_;
    }

    const auto contact = ref ? CardContact(next, *ref) : std::nullopt;
    if (contact.has_value() && next != Mode::OwnRune) UpdateCardArrival(next, *contact, now);

    const bool can_fire_now = ref && !ref->shooter_locked && !heat_throttled_ &&
      (ref->ammo > 0 || ref->own_fortress_active);
    const bool enemy_in_home = EnemyInHomeZone(vision);
    const bool hold_in_place =
      (next == Mode::ChaseEnemy && vision.enemy_visible && vision.distance_m <= kChaseHoldDistM) ||
      (next != Mode::ChaseEnemy && CanEngageHold(next) && vision.enemy_visible &&
       (enemy_in_home || vision.distance_m <= kChaseHoldDistM));
    const bool want_engage = hold_in_place && can_fire_now && !healing_;

    if (want_engage && !engaging_) {
      resetChild();
      stop_->publish(geometry_msgs::msg::Twist());
      engaging_ = true;
      engage_entered_at_ = now;
    } else if (!want_engage && engaging_ && (now - engage_entered_at_ >= 1.5)) {
      engaging_ = false;
    }

    bool navigating = HasRoute(next) && !arrived_ && !engaging_;
    if (navigating) {
      active_route_ = RouteFor(next);
      if (active_route_.empty()) {
        navigating = false;
        if (next == Mode::ChaseEnemy && !want_engage) {
          retry_at_[Index(Mode::ChaseEnemy)] = std::max(retry_at_[Index(Mode::ChaseEnemy)], now + 2.0);
        }
      } else {
        const auto result = setOutput("route", active_route_);
        if (!result) {
          throw BT::RuntimeError(result.error());
        }
        const auto status = child_node_->executeTick();
        navigating = status == BT::NodeStatus::RUNNING;
        if (navigating && next == Mode::OwnRune && (now - own_rune_entered_at_ >= 10.0)) {
          // Guard against staying stuck in OwnRune if another robot blocks the highland card.
          resetChild();
          stop_->publish(geometry_msgs::msg::Twist());
          navigating = false;
          retry_at_[Index(Mode::OwnRune)] = now + 12.0;
          RCLCPP_WARN(node_->get_logger(), "RMUC_TACTICS aborting OwnRune: highland approach timed out after 10s");
        } else if (!navigating) {
          resetChild();
          stop_->publish(geometry_msgs::msg::Twist());
          if (status == BT::NodeStatus::SUCCESS) {
            arrived_ = now;
            progress_at_ = now;
            if (IsOutpostAttack(next)) outpost_navigation_failures_ = 0;
            if (next == Mode::Patrol) {
              if (vision.memory.valid) {
                SelectMemoryPatrolWaypoint(vision.memory);
              } else {
                patrol_waypoint_ = (patrol_waypoint_ + 1) % patrol_routes_.size();
              }
            }
          } else {
            RCLCPP_WARN(node_->get_logger(), "RMUC_TACTICS navigation failed: %s",
              ModeNames[Index(next)]);
            if (next == Mode::Patrol) {
              patrol_waypoint_ = (patrol_waypoint_ + 1) % patrol_routes_.size();
            } else if (ref && ref->simulator && IsOutpostAttack(next) && ++outpost_navigation_failures_ < 3) {
              outpost_vantage_idx_ = (outpost_vantage_idx_ + 1) % 3;
              RCLCPP_INFO(node_->get_logger(), "RMUC_TACTICS trying alternate outpost route=%s",
                RouteFor(next).c_str());
            } else {
              retry_at_[Index(next)] = now + (next == Mode::OwnOutpostHeal ? 15.0 : 6.0);
            }
          }
        }
      }
    }
    if (ref && (HasRoute(next) ||
      (ref->simulator && ref->progress == 4 && ref->hp > 0 && ref->local_ammo_exchange_active))) {
      PurchaseAmmo(*ref, next, now);
      if (HasRoute(next) && arrived_ && !engaging_) {
        MonitorDestination(*ref, next, contact, now);
        if (next == Mode::OwnRune && ref->simulator && ref->rune_vision_ready &&
            ref->own_central_highland_card) {
          RequestRune(*ref, now);
        }
      }
    }

    Publish(next, ref, vision, navigating, contact, dt);
    return BT::NodeStatus::RUNNING;
  }

  void halt() override
  {
    BT::DecoratorNode::halt();
    stop_->publish(geometry_msgs::msg::Twist());
    Publish(Mode::Inactive, std::nullopt, {}, false, std::nullopt, 0.05);
    mode_.reset();
  }

private:
  // Unified RMUC 2027 official field coordinates (same CAD map in simulation & real field!).
  // Automatically mirrors Red vs Blue once self_color/robot_id is known; XML ports can still override.
  void LoadRoutesForSide(bool red, bool allow_xml_override)
  {
    is_red_ = red;
    if (red) {
      routes_[Index(Mode::Patrol)] = "2.96;0.0;3.14159265|2.95;1.8;2.61|2.95;-1.8;-2.61";
      routes_[Index(Mode::OwnOutpostHeal)] = "2.87;4.64;3.14159265";
      routes_[Index(Mode::OwnBaseSupply)] = "12.0;6.0;3.14159265";
      routes_[Index(Mode::OwnOutpostAttack)] = "3.0;0.8;1.54";
      routes_[Index(Mode::OwnOutpostRebuild)] = "2.87;4.64;3.14159265";
      routes_[Index(Mode::EnemyOutpostAttack)] = "-3.0;-0.8;-1.60";
      routes_[Index(Mode::EnemyOutpostCapture)] = "-2.62;-3.21;3.14159265";
      routes_[Index(Mode::EnemyFortress)] = "-6.82;0.0;3.14159265";
      routes_[Index(Mode::EnemyBaseAttack)] = "-8.2;-0.5;3.02";
      routes_[Index(Mode::OwnFortress)] = "6.82;0.0;3.14159265";
      routes_[Index(Mode::OwnRune)] = "2.60;-2.55;2.366";
    } else {
      routes_[Index(Mode::Patrol)] = "-2.96;0.0;0.0|-2.95;-1.8;-0.53|-2.95;1.8;0.53";
      routes_[Index(Mode::OwnOutpostHeal)] = "-2.62;-3.21;0.0";
      routes_[Index(Mode::OwnBaseSupply)] = "-12.0;-6.0;0.0";
      routes_[Index(Mode::OwnOutpostAttack)] = "-3.0;-0.8;-1.60";
      routes_[Index(Mode::OwnOutpostRebuild)] = "-2.62;-3.21;0.0";
      routes_[Index(Mode::EnemyOutpostAttack)] = "3.0;0.8;1.54";
      routes_[Index(Mode::EnemyOutpostCapture)] = "2.87;4.64;0.0";
      routes_[Index(Mode::EnemyFortress)] = "6.82;0.0;0.0";
      routes_[Index(Mode::EnemyBaseAttack)] = "8.2;0.5;-0.12";
      routes_[Index(Mode::OwnFortress)] = "-6.82;0.0;0.0";
      routes_[Index(Mode::OwnRune)] = "-2.60;2.55;-0.776";
    }
    if (allow_xml_override) {
      parked_outpost_views_[0] = getInput<std::string>("own_outpost_parked_view").value();
      parked_outpost_views_[1] = getInput<std::string>("enemy_outpost_parked_view").value();
      for (std::size_t i = Index(Mode::Patrol); i < ModeNames.size(); ++i) {
        if (!HasStaticPort(static_cast<Mode>(i))) continue;
        const auto route = getInput<std::string>(ModeNames[i]);
        if (route && !route->empty()) {
          routes_[i] = *route;
        }
      }
    }
    patrol_routes_.clear();
    patrol_xy_.clear();
    for (const auto waypoint : BT::splitString(routes_[Index(Mode::Patrol)], '|')) {
      patrol_routes_.emplace_back(waypoint);
      auto parts = BT::splitString(waypoint, ';');
      if (parts.size() >= 2) {
        patrol_xy_.emplace_back(std::stod(std::string(parts[0])), std::stod(std::string(parts[1])));
      } else {
        patrol_xy_.emplace_back(0.0, 0.0);
      }
    }
    if (patrol_routes_.empty()) {
      throw BT::RuntimeError("RMUC2027Tactics needs a nonempty patrol");
    }
    patrol_waypoint_ = 0;
  }

  bool EnemyInHomeZone(const VisionInfo & vision) const
  {
    if (!vision.has_enemy_xy) return false;
    return is_red_ ? (vision.enemy_x < -kEnemyRampBoundaryX) : (vision.enemy_x > kEnemyRampBoundaryX);
  }

  void SelectMemoryPatrolWaypoint(const MemoryPrediction & mem)
  {
    if (patrol_xy_.empty()) return;
    std::size_t best_idx = 0;
    double best_dist = 1e9;
    for (std::size_t i = 0; i < patrol_xy_.size(); ++i) {
      const double d = std::hypot(patrol_xy_[i].first - mem.pred_x, patrol_xy_[i].second - mem.pred_y);
      if (d < best_dist) {
        best_dist = d;
        best_idx = i;
      }
    }
    patrol_waypoint_ = best_idx;
  }

  static bool IsClearChaseGoal(const nav_msgs::msg::OccupancyGrid & map, double gx, double gy)
  {
    // Keep chase goals clear of walls and thin 5 cm highland cliff edges while spinning.
    constexpr double radius = 0.48;
    const auto & info = map.info;
    const double res = info.resolution;
    if (!(res > 0.0) || !std::isfinite(gx) || !std::isfinite(gy) ||
      map.data.size() != static_cast<std::size_t>(info.width) * info.height)
    {
      return false;
    }
    const auto & pose = info.origin;
    const auto & q = pose.orientation;
    const double yaw = std::atan2(2.0 * (q.w*q.z + q.x*q.y), 1.0 - 2.0 * (q.y*q.y + q.z*q.z));
    const double dx = gx - pose.position.x;
    const double dy = gy - pose.position.y;
    const double x = std::cos(yaw)*dx + std::sin(yaw)*dy;
    const double y = -std::sin(yaw)*dx + std::cos(yaw)*dy;
    if (!(x >= radius && y >= radius &&
      x + radius < info.width * res && y + radius < info.height * res))
    {
      return false;
    }
    const int x0 = static_cast<int>(std::floor((x-radius)/res));
    const int x1 = static_cast<int>(std::floor((x+radius)/res));
    const int y0 = static_cast<int>(std::floor((y-radius)/res));
    const int y1 = static_cast<int>(std::floor((y+radius)/res));
    for (int row = y0; row <= y1; ++row) {
      for (int col = x0; col <= x1; ++col) {
        const auto value = map.data[static_cast<std::size_t>(row) * info.width + col];
        if (value >= 0 && value < 50) continue;
        const double cx = res * (col + 0.5);
        const double cy = res * (row + 0.5);
        if (std::hypot(std::max(0.0, std::abs(x-cx)-res*0.5),
          std::max(0.0, std::abs(y-cy)-res*0.5)) <= radius)
        {
          return false;
        }
      }
    }
    return true;
  }

  bool UpdateChaseRoute(const VisionInfo & vision, double now, bool force, bool simulated)
  {
    const auto clear_route = [&] {
      const bool changed = !chase_route_.empty();
      chase_route_.clear();
      return changed;
    };
    if (!vision.has_enemy_xy) return clear_route();
    if (simulated && !vision.has_self_xy) return clear_route();
    if (!force && (now - chase_updated_at_ < 3.0)) return false;

    const double tx = vision.memory.valid ? vision.memory.pred_x : vision.enemy_x;
    const double ty = vision.memory.valid ? vision.memory.pred_y : vision.enemy_y;
    const double sx = vision.has_self_xy ? vision.self_x : (is_red_ ? 3.0 : -3.0);
    const double sy = vision.has_self_xy ? vision.self_y : 0.0;
    const double dx = tx - sx;
    const double dy = ty - sy;
    const double dist = std::hypot(dx, dy);

    // Never back up when already within combat range; only advance FORWARD toward enemy
    if (dist <= kChaseHoldDistM) {
      return clear_route();
    }
    const double advance = std::max(0.5, dist - kChaseStandoffM);
    const double ux = dx / dist;
    const double uy = dy / dist;
    double gx = std::clamp(sx + ux * advance, -kChaseClampX, kChaseClampX);
    double gy = std::clamp(sy + uy * advance, -kChaseClampY, kChaseClampY);
    if (simulated) {
      bool clear = vision.navigation_map && IsClearChaseGoal(*vision.navigation_map, gx, gy);
      if (!clear && vision.navigation_map) {
        // Search a small local ring (radial pull-back + lateral offsets) so a chase goal near
        // a highland edge or pillar shifts to a clear cell instead of stalling in empty-route chase.
        const double px = -uy;
        const double py = ux;
        static constexpr std::array<std::pair<double, double>, 12> kOffsets{{
          {-0.45, 0.0}, {-0.45, 0.45}, {-0.45, -0.45},
          {0.0, 0.50}, {0.0, -0.50},
          {-0.90, 0.0}, {-0.90, 0.65}, {-0.90, -0.65},
          {0.35, 0.55}, {0.35, -0.55},
          {-1.35, 0.45}, {-1.35, -0.45}
        }};
        for (const auto & [along, side] : kOffsets) {
          const double cx = std::clamp(gx + ux * along + px * side, -kChaseClampX, kChaseClampX);
          const double cy = std::clamp(gy + uy * along + py * side, -kChaseClampY, kChaseClampY);
          if (IsClearChaseGoal(*vision.navigation_map, cx, cy)) {
            gx = cx;
            gy = cy;
            clear = true;
            break;
          }
        }
      }
      if (!clear) {
        chase_updated_at_ = now;
        retry_at_[Index(Mode::ChaseEnemy)] = std::max(retry_at_[Index(Mode::ChaseEnemy)], now + 2.5);
        RCLCPP_WARN_THROTTLE(node_->get_logger(), *node_->get_clock(), 2000,
          "RMUC_TACTICS withheld chase goal (%.2f, %.2f): map unavailable or insufficient clearance",
          gx, gy);
        return clear_route();
      }
    }
    const double yaw = std::atan2(ty - gy, tx - gx);

    if (!force && !chase_route_.empty() &&
        std::hypot(gx - chase_goal_x_, gy - chase_goal_y_) < 1.8) {
      return false;
    }
    chase_goal_x_ = gx;
    chase_goal_y_ = gy;
    chase_updated_at_ = now;
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(2) << gx << ';' << gy << ';' << yaw;
    chase_route_ = oss.str();
    return true;
  }

  const std::string & RouteFor(Mode mode) const
  {
    if (mode == Mode::ChaseEnemy) return chase_route_;
    if (mode == Mode::OwnOutpostHeal && outpost_heal_recenter_tries_ > 0) {
      // Nudge slightly deeper toward the outpost tower on re-center so Nav2 physically moves onto the RFID card
      static const std::string kRedCloser = "2.85;4.60;3.14159265";
      static const std::string kBlueCloser = "-2.62;-3.26;0.0";
      return is_red_ ? kRedCloser : kBlueCloser;
    }
    if (IsOutpostAttack(mode)) {
      // Three verified clear vantage angles around each outpost so if a static outpost's plates
      // face away from one vantage, the sentry automatically repositions to a face-on angle!
      static const std::array<std::string, 3> kBluePostVantages = {
        "-3.0;-0.8;-1.59",   // North highland front (clear=0.85m, d=3.09m)
        "-0.8;-3.6;-3.01",   // East flank (clear=1.83m, d=2.28m)
        "-4.6;-3.4;-0.22",   // West flank (pulled clear of wall/ramp pinch)
      };
      static const std::array<std::string, 3> kRedPostVantages = {
        "3.0;0.8;1.55",      // South highland front (clear=0.90m, d=3.09m)
        "0.8;3.6;0.13",      // West flank (clear=1.87m, d=2.28m)
        "4.6;3.4;2.92",      // East flank (pulled clear of wall/ramp pinch)
      };
      const bool target_red_post = (mode == Mode::OwnOutpostAttack) ? is_red_ : !is_red_;
      const std::size_t idx = outpost_vantage_idx_ % 3;
      if (use_parked_outpost_view_ && idx == 0) {
        return parked_outpost_views_[mode == Mode::OwnOutpostAttack ? 0 : 1];
      }
      const std::size_t fallback = use_parked_outpost_view_ ? idx - 1 : idx;
      return target_red_post ? kRedPostVantages[fallback] : kBluePostVantages[fallback];
    }
    return mode == Mode::Patrol ? patrol_routes_[patrol_waypoint_] : routes_[Index(mode)];
  }

  void UpdateCardArrival(Mode mode, bool contact, double now)
  {
    if (contact) {
      left_card_.reset();
      if (!arrived_on_card_) {
        if (!arrived_) {
          stop_->publish(geometry_msgs::msg::Twist());
          resetChild();
          RCLCPP_INFO(node_->get_logger(), "RMUC_TACTICS card acquired, holding: %s",
            ModeNames[Index(mode)]);
        }
        arrived_on_card_ = true;
        arrived_ = now;
        progress_at_ = now;
      }
    } else if (arrived_on_card_) {
      if (!left_card_) left_card_ = now;
      if (now - *left_card_ >= 0.65) {
        arrived_on_card_ = false;
        arrived_.reset();
      }
    }
  }

  std::tuple<std::optional<Referee>, bool, VisionInfo> ReadInputs()
  {
    const auto now = WallClock::now();
    const auto max_age = std::chrono::seconds(2);
    const auto engage_hold = std::chrono::milliseconds(1500);
    const auto chase_memory = std::chrono::milliseconds(4000);
    std::lock_guard<std::mutex> lock(inputs_->mutex);
    if (side_auto_ && inputs_->side_known && inputs_->side_red != is_red_) {
      LoadRoutesForSide(inputs_->side_red, false);
      RCLCPP_INFO(node_->get_logger(), "RMUC_TACTICS auto-selected unified field coordinates for %s",
        is_red_ ? "RED" : "BLUE");
    }
    // Keep all vision labels. In the simulator, a single image of a field prop
    // should not interrupt a running outpost tactic.
    const bool outpost_tactic = mode_ &&
      (*mode_ == Mode::OwnOutpostAttack || *mode_ == Mode::EnemyOutpostAttack ||
       *mode_ == Mode::OwnRune);
    const bool can_handoff = !inputs_->sim_referee || !outpost_tactic ||
      inputs_->distinct_vehicle_observations >= 3;
    const bool enemy_recent = can_handoff &&
      (inputs_->enemy_vehicle_visible || now - inputs_->enemy_vehicle_seen <= engage_hold);
    const bool chase_recent = can_handoff &&
      (inputs_->enemy_vehicle_visible || now - inputs_->enemy_vehicle_seen <= chase_memory);
    VisionInfo info;
    info.enemy_visible = enemy_recent;
    info.has_enemy_xy = chase_recent && inputs_->has_enemy_xy;
    info.enemy_x = inputs_->enemy_x;
    info.enemy_y = inputs_->enemy_y;
    info.distance_m = inputs_->enemy_distance_m;
    info.has_self_xy = inputs_->has_self_xy;
    info.self_x = inputs_->self_x;
    info.self_y = inputs_->self_y;
    info.navigation_map = inputs_->navigation_map;

    // Pick freshest valid enemy unit from multi-unit memory table and extrapolate its trajectory
    double best_age = kMemoryExpireSec;
    for (int lbl = 0; lbl < 6; ++lbl) {
      const auto & slot = inputs_->enemy_memory[static_cast<std::size_t>(lbl)];
      if (!slot.valid) continue;
      const double age = std::chrono::duration<double>(now - slot.last_seen).count();
      if (age >= 0.0 && age < best_age) {
        best_age = age;
        const auto [px, py] = slot.Predict(age);
        info.memory = {true, lbl, px, py, age};
      }
    }
    std::optional<Referee> merged_ref;
    const bool sim_fresh = inputs_->sim_referee && (now - inputs_->referee_received <= max_age);
    const bool dji_fresh = inputs_->dji_referee_seen && (now - inputs_->dji_referee_received <= max_age);
    if (sim_fresh) {
      merged_ref = inputs_->sim_referee;
      if (inputs_->dji_damage_pending) {
        merged_ref->is_hp_deduced = true;
        merged_ref->armor_id = inputs_->dji_referee.armor_id;
        merged_ref->hp_deduction_reason = inputs_->dji_referee.hp_deduction_reason;
        inputs_->dji_damage_pending = false;
      }
    } else if (dji_fresh) {
      merged_ref = inputs_->dji_referee;
      merged_ref->is_hp_deduced = inputs_->dji_damage_pending;
      inputs_->dji_damage_pending = false;
    }
    // On real robot (no simulator /rmsim/{robot}/navigation topic), IsMapReady+IsTfReady+IsNav2Ready
    // already verified Nav2 is ready before ticking RMUC2027Tactics.
    const bool nav_ready = inputs_->nav_topic_seen
      ? (inputs_->nav_ready && now - inputs_->nav_received <= max_age)
      : true;
    return {merged_ref, nav_ready, info};
  }

  Mode Select(const std::optional<Referee> & ref, bool nav_ready, const VisionInfo & vision, double now)
  {
    if (!ref) return Mode::RefereeUnavailable;
    if (ref->progress != 4) return ref->progress < 4 ? Mode::Wait : Mode::Inactive;
    if (ref->hp <= 0 || ref->max_hp <= 0) return Mode::Inactive;
    healing_ = healing_ ? ref->hp * 100 < ref->max_hp * 85 : ref->hp <= 150;
    reloading_ = reloading_ ? ref->ammo < 110 : ref->ammo <= 35;
    if (!nav_ready) return Mode::NavigationUnavailable;

    const auto ready = [&](Mode mode) { return now >= retry_at_[Index(mode)]; };
    const int match_elapsed = std::clamp(420 - ref->stage_remain_time, 0, 420);
    if (mode_ && *mode_ == Mode::OwnRune && ref->rune_phase == "activated") {
      retry_at_[Index(Mode::OwnRune)] = now + 20.0;
    }
    const bool rune_attempt_active =
      (ref->rune_phase == "activating" || ref->rune_phase == "failed");
    const bool rune_eligible = ref->simulator && ref->rune_vision_ready && ready(Mode::OwnRune);
    const bool can_reload_remote = ref->remote_ammo_available || ref->remote_ammo_pending;
    const bool prefer_local = ref->supply_active && ref->local_ammo_available &&
      !ref->remote_ammo_pending;
    const bool needs_supply = reloading_ && (!can_reload_remote || prefer_local);
    const bool overwhelmed =
      (ref->own_base_hp <= 4000 && ref->enemy_base_hp >= ref->own_base_hp + 2000) ||
      (ref->hp * 4 <= ref->max_hp && ref->opponent_hp * 3 >= ref->max_hp * 2);

    // 0. Fortress finish-line commitment: if enemy fortress capture is nearly complete (>= 45% of 10s),
    // stand firm in DEFENSE stance until enemy base armor opens, even if HP dropped below heal threshold!
    const bool finishing_enemy_fortress =
      mode_ && *mode_ == Mode::EnemyFortress &&
      ref->enemy_fortress_active && !ref->enemy_base_open &&
      ref->enemy_fortress_required_s > 0.0 &&
      ref->enemy_fortress_progress_s >= 0.45 * ref->enemy_fortress_required_s &&
      ref->hp > 45;
    if (finishing_enemy_fortress) {
      return Mode::EnemyFortress;
    }

    // 1. Survival / defensive emergency
    if (overwhelmed && ref->own_fortress_available && ready(Mode::OwnFortress)) {
      return Mode::OwnFortress;
    }
    if (ref->simulator && reloading_ && !healing_ && !ref->supply_active &&
        ref->local_ammo_exchange_active && ref->local_ammo_available && !ref->remote_ammo_pending) {
      return Mode::LocalAmmoExchange;
    }
    // Once committed to OwnBaseSupply (either heading there or healing there), finish it
    // instead of bouncing back and forth between OwnOutpostHeal and OwnBaseSupply!
    const bool committed_base_supply = mode_ && *mode_ == Mode::OwnBaseSupply;
    if (healing_ && !needs_supply && !committed_base_supply && ref->own_outpost_available && ready(Mode::OwnOutpostHeal)) {
      return Mode::OwnOutpostHeal;
    }
    if ((healing_ || needs_supply) && ready(Mode::OwnBaseSupply)) {
      return Mode::OwnBaseSupply;
    }

    // 1.5. Active energy rune commitment: finish an in-progress attempt unless critically low HP/ammo,
    // overheated, or a live manual teammate (#3/#4) requested the rune to shoot it themselves.
    if (rune_eligible && rune_attempt_active && !ref->rune_teammate_active &&
        ref->hp > 100 && ref->ammo >= 5 && !ref->shooter_locked) {
      return Mode::OwnRune;
    }

    // 2. Defend / reclaim own outpost
    if (ref->own_outpost_enemy_owned && ref->own_outpost_hp > 0 &&
        (ref->ammo > 35 || can_reload_remote) && ready(Mode::OwnOutpostAttack)) {
      return Mode::OwnOutpostAttack;
    }
    const bool own_tower_live_enemy = ref->own_outpost_enemy_owned && ref->own_outpost_hp > 0;
    const bool need_reclaim_own_outpost =
      !own_tower_live_enemy &&
      (ref->own_outpost_enemy_controlled ||
       (!ref->own_outpost_controlled && (ref->own_outpost_hp == 0 || ref->own_outpost_enemy_owned)));
    if (need_reclaim_own_outpost && ready(Mode::OwnOutpostRebuild)) {
      return Mode::OwnOutpostRebuild;
    }

    // 2.5. Big Energy Rune (180s..400s): massive attack/defense/cooling buff (+150-300% ATK, 2-5x cool)
    const bool combat_ready = !healing_ && (ref->ammo > 35 || can_reload_remote);
    const bool under_attack = now < self_under_attack_until_;
    const bool close_enemy_threat = vision.enemy_visible && vision.distance_m <= 4.5;
    if (rune_eligible && match_elapsed >= 180 && match_elapsed <= 400 &&
        ref->rune_chances > 0 && ref->rune_phase == "idle" &&
        ref->rune_effective_buff_s <= 1.0 && !healing_ &&
        !ref->shooter_locked && !heat_throttled_ &&
        ref->hp >= 200 && ref->ammo >= 25 && !under_attack && !close_enemy_threat) {
      return Mode::OwnRune;
    }

    // 3. Active enemy pursuit & outpost defense (always prioritize fighting enemies and defending our outposts over sieging enemy outpost!)
    const bool in_chase = mode_ && *mode_ == Mode::ChaseEnemy;
    const bool chase_dwell_hold = in_chase && (now - chase_entered_at_ < 3.5);
    const bool chase_cooldown_ok = in_chase || (now - chase_exited_at_ >= 3.5);
    const bool enemy_in_pursuit_range =
      vision.has_enemy_xy && !EnemyInHomeZone(vision) && vision.distance_m <= 11.0;
    if (combat_ready && ready(Mode::ChaseEnemy) && enemy_in_pursuit_range && chase_cooldown_ok &&
        (vision.enemy_visible || under_attack || chase_dwell_hold) &&
        ready(Mode::ChaseEnemy)) {
      return Mode::ChaseEnemy;
    }
    // Defend our original outpost if it is under attack OR temporarily controlled/contested by enemy
    if (combat_ready && (now < own_outpost_attacked_until_ || ref->own_outpost_enemy_temp_ctrl) &&
        !ref->own_outpost_enemy_owned && ready(Mode::OwnOutpostAttack)) {
      return Mode::OwnOutpostAttack;
    }
    // Defend an enemy outpost that we have captured if it is under attack OR temporarily controlled by enemy
    if (combat_ready && (now < captured_outpost_attacked_until_ || ref->captured_outpost_enemy_temp_ctrl) &&
        !ref->enemy_outpost_hostile && ready(Mode::EnemyOutpostAttack)) {
      return Mode::EnemyOutpostAttack;
    }
    // If taking fire while attacker is not yet in view, break outpost siege and actively hunt/sweep!
    if (combat_ready && under_attack && ready(Mode::Patrol)) {
      return Mode::Patrol;
    }

    // 3.5. Small Energy Rune (20s..165s): claim defense + XP buff when uncontested
    const bool in_own_rune = mode_ && *mode_ == Mode::OwnRune;
    const bool own_rune_dwell_hold = in_own_rune && (now - own_rune_entered_at_ < 4.0) && !close_enemy_threat;
    if (rune_eligible && match_elapsed >= 20 && match_elapsed <= 165 &&
        ref->rune_chances > 0 && ref->rune_phase == "idle" &&
        ref->rune_effective_buff_s <= 1.0 && combat_ready &&
        !ref->shooter_locked && !heat_throttled_ &&
        ref->hp >= 220 && ref->ammo >= 35 && !under_attack &&
        (!vision.enemy_visible || own_rune_dwell_hold)) {
      return Mode::OwnRune;
    }

    // 4. Offensive progression (uncontested outpost/base siege when no enemy is actively engaged or threatening our outposts)
    if (combat_ready) {
      if (ref->enemy_outpost_hostile && ref->enemy_outpost_hp > 0 &&
          ready(Mode::EnemyOutpostAttack)) {
        return Mode::EnemyOutpostAttack;
      }
      if (ref->enemy_outpost_hostile && ref->enemy_outpost_hp == 0 && ready(Mode::EnemyOutpostCapture)) {
        return Mode::EnemyOutpostCapture;
      }
      if (!ref->enemy_base_protected && ref->enemy_base_hp > 0) {
        if (!ref->enemy_base_open && ref->enemy_fortress_available && ready(Mode::EnemyFortress)) {
          return Mode::EnemyFortress;
        }
        if (ready(Mode::EnemyBaseAttack)) {
          return Mode::EnemyBaseAttack;
        }
      }
    }

    // 5. Memory-guided highland patrol fallback
    if (!ready(Mode::Patrol)) return Mode::Inactive;
    return Mode::Patrol;
  }

  void PurchaseAmmo(const Referee & ref, Mode mode, double now)
  {
    if (!reloading_ || ref.remote_ammo_pending || now < next_purchase_) return;

    std_msgs::msg::UInt32 request;
    const bool at_exchange = ref.simulator ? ref.local_ammo_exchange_active : ref.supply_active;
    if ((ref.simulator || mode == Mode::OwnBaseSupply) && at_exchange && ref.local_ammo_available) {
      request.data = 1;
    } else if (ref.remote_ammo_available && !(ref.simulator && at_exchange)) {
      request.data = 2;
    } else {
      return;
    }
    ammo_->publish(request);
    next_purchase_ = now + (request.data == 1 ? 0.7 : 2.0);
  }

  void RequestRune(const Referee & ref, double now)
  {
    if (!arrived_ || now - *arrived_ < 0.8 || now < next_rune_request_) return;
    if (ref.rune_phase != "idle" || ref.rune_chances <= 0) return;
    if (ref.shooter_locked || heat_throttled_) return;
    std_msgs::msg::UInt32 request;
    request.data = 1;
    rune_req_->publish(request);
    next_rune_request_ = now + 2.5;
    RCLCPP_INFO(node_->get_logger(),
      "RMUC_TACTICS requesting energy rune (remain=%ds chances=%d)",
      ref.stage_remain_time, ref.rune_chances);
  }

  void MonitorDestination(const Referee & ref, Mode mode, std::optional<bool> contact, double now)
  {
    if (now < retry_at_[Index(mode)]) return;
    const double held = now - *arrived_;
    auto retry = [&](double cooldown) { retry_at_[Index(mode)] = now + cooldown; };
    if (contact == false) {
      if (!arrived_on_card_ && held >= 2.5) {
        if (mode == Mode::OwnOutpostHeal && outpost_heal_recenter_tries_ < 2) {
          // Re-center onto the outpost RFID card instead of prematurely running all the way home!
          ++outpost_heal_recenter_tries_;
          arrived_.reset();
          RCLCPP_INFO(node_->get_logger(),
            "RMUC_TACTICS outpost card not yet read, re-centering (%d/2)", outpost_heal_recenter_tries_);
        } else {
          outpost_heal_recenter_tries_ = 0;
          retry(12.0);
        }
      }
      return;
    }
    if (mode == Mode::OwnOutpostHeal && contact == true) {
      outpost_heal_recenter_tries_ = 0;
    }

    switch (mode) {
      case Mode::Patrol:
        if (held >= 1.5) arrived_.reset();
        break;
      case Mode::OwnBaseSupply:
        if (!healing_ && held >= 16.0) retry(20.0);
        break;
      case Mode::OwnOutpostRebuild:
      case Mode::EnemyOutpostCapture:
        if (held >= 13.0) retry(15.0);
        break;
      case Mode::EnemyFortress:
        if (held >= 14.0) retry(20.0);
        break;
      case Mode::OwnRune:
        if (ref.rune_phase == "activated" || held >= 26.0) retry(20.0);
        break;
      case Mode::OwnOutpostAttack:
      case Mode::EnemyOutpostAttack:
      case Mode::EnemyBaseAttack: {
        const int hp = mode == Mode::OwnOutpostAttack ? ref.own_outpost_hp :
          (mode == Mode::EnemyOutpostAttack ? ref.enemy_outpost_hp : ref.enemy_base_hp);
        if (objective_hp_ < 0 || hp < objective_hp_) {
          progress_at_ = now;
        }
        objective_hp_ = hp;
        const bool is_outpost_mode = IsOutpostAttack(mode);
        const bool attacking_hostile_post =
          (mode == Mode::EnemyOutpostAttack && ref.enemy_outpost_hostile && ref.enemy_outpost_hp > 0) ||
          (mode == Mode::OwnOutpostAttack && ref.own_outpost_enemy_owned && ref.own_outpost_hp > 0);
        if (is_outpost_mode && attacking_hostile_post && (now - progress_at_ >= 5.5)) {
          // No outpost damage for 5.5s (e.g., static outpost plates facing away from this vantage):
          // rotate to the next clear shooting angle around the outpost!
          outpost_vantage_idx_ = (outpost_vantage_idx_ + 1) % 3;
          arrived_.reset();
          progress_at_ = now;
          RCLCPP_INFO(node_->get_logger(),
            "RMUC_TACTICS no outpost hit for 5.5s, rotating to vantage %zu/3", outpost_vantage_idx_ + 1);
        } else if (!is_outpost_mode && now - progress_at_ >= 16.0) {
          retry(20.0);
        }
        break;
      }
      default:
        break;
    }
  }

  // Intelligent predictive gimbal sector scanner (uses POSITION mode so +/-pi wrap is seamless!)
  void PublishSmartScan(Mode mode, const VisionInfo & vision, bool navigating, bool attacking_hostile_outpost, double dt)
  {
    const double sx = vision.has_self_xy ? vision.self_x : (is_red_ ? 3.0 : -3.0);
    const double sy = vision.has_self_xy ? vision.self_y : 0.0;

    // Default: sweep toward enemy half-field instead of staring at own back wall
    double center_yaw = is_red_ ? kPi : 0.0;
    double amp_yaw = 1.90;    // +/- 109 deg broad front sweep
    double freq = 1.1;        // rad/s phase speed
    double center_pitch = 0.0;  // Hub scan convention: up-positive!
    double amp_pitch = 0.04;
    bool publish_while_moving = false;

    const bool under_attack = (last_tick_ < self_under_attack_until_);
    const bool defending_outpost = !attacking_hostile_outpost &&
      (mode == Mode::OwnOutpostAttack || mode == Mode::EnemyOutpostAttack);
    if (mode == Mode::OwnRune) {
      // Steady pre-aim at the Energy Rune R-hub (0, 0, 2.60 m) so buff.onnx sees all 5 blades immediately
      const double horiz = std::max(1.5, std::hypot(-sx, -sy));
      center_yaw = std::atan2(-sy, -sx);
      center_pitch = std::clamp(std::atan2(2.60 - 0.62, horiz), 0.35, 0.62);
      amp_yaw = 0.0;
      amp_pitch = 0.0;
      freq = 0.0;
      publish_while_moving = (horiz <= 5.0);
    } else if (under_attack && !vision.enemy_visible) {
      // Highest priority: turn gimbal toward hit armor direction and sweep smoothly to acquire attacker
      center_yaw = hurt_search_yaw_;
      amp_yaw = 1.85;
      freq = 2.2;
      center_pitch = 0.0;
      amp_pitch = 0.04;
      publish_while_moving = true;
    } else if (defending_outpost && !vision.enemy_visible) {
      // Defending our own or captured outpost: sweep horizontally across enemy approach lanes
      center_yaw = is_red_ ? kPi : 0.0;
      amp_yaw = 1.75;
      freq = 1.6;
      center_pitch = 0.0;
      amp_pitch = 0.04;
      publish_while_moving = true;
    } else if (attacking_hostile_outpost) {
      const bool target_red_post = (mode == Mode::OwnOutpostAttack) ? is_red_ : !is_red_;
      const double ox = target_red_post ? kRedOutpostX : -kRedOutpostX;
      const double oy = target_red_post ? kRedOutpostY : -kRedOutpostY;
      const double horiz = std::max(1.2, std::hypot(ox - sx, oy - sy));
      center_yaw = std::atan2(oy - sy, ox - sx);
      // Cover all 3 rotating outpost plates at different heights (135.6 / 146.4 / 155.3 cm)
      center_pitch = std::clamp(std::atan2(kOutpostArmorZ - kHighlandMuzzleZ, horiz), 0.08, 0.30);
      amp_yaw = 0.28;
      amp_pitch = 0.08;
      freq = 2.0;
      publish_while_moving = (horiz <= 5.5);
    } else if (vision.memory.valid && vision.memory.age_sec <= kMemoryScanSec) {
      // Predictive sector scan centered on extrapolated enemy trajectory!
      center_yaw = std::atan2(vision.memory.pred_y - sy, vision.memory.pred_x - sx);
      const double age = vision.memory.age_sec;
      if (age <= 3.0) {
        amp_yaw = 0.60;   // +/- 34 deg rapid re-acquisition
        freq = 2.4;
      } else {
        const double k = std::clamp((age - 3.0) / 9.0, 0.0, 1.0);
        amp_yaw = 0.60 + k * 0.75;  // gradually widen to +/- 77 deg
        freq = 2.0 - k * 0.7;
      }
      center_pitch = 0.0;
      amp_pitch = 0.05;
      publish_while_moving = (mode == Mode::ChaseEnemy || age <= 5.0);
    } else if (mode == Mode::EnemyBaseAttack) {
      const double bx = is_red_ ? -kRedBaseX : kRedBaseX;
      center_yaw = std::atan2(kRedBaseY - sy, bx - sx);
      amp_yaw = 0.45;
      freq = 1.6;
      center_pitch = 0.0;
      amp_pitch = 0.05;
      publish_while_moving = false;
    }

    if (navigating && !publish_while_moving) {
      return;
    }

    scan_phase_ = std::fmod(scan_phase_ + freq * dt, 2.0 * kPi);
    const double yaw_cmd = WrapAngle(center_yaw + amp_yaw * std::sin(scan_phase_));
    const double max_pitch = (mode == Mode::OwnRune) ? 0.65 : 0.32;
    const double pitch_cmd = std::clamp(center_pitch + amp_pitch * std::sin(scan_phase_ * 2.0), -0.25, max_pitch);

    pb_rm_interfaces::msg::GimbalCmd scan;
    scan.header.stamp = node_->now();
    scan.yaw_type = pb_rm_interfaces::msg::GimbalCmd::ABSOLUTE_ANGLE;
    scan.pitch_type = pb_rm_interfaces::msg::GimbalCmd::ABSOLUTE_ANGLE;
    scan.position.yaw = static_cast<float>(yaw_cmd);
    scan.position.pitch = static_cast<float>(pitch_cmd);
    scan_->publish(scan);
  }

  void Publish(Mode mode, const std::optional<Referee> & ref, const VisionInfo & vision,
    bool navigating, std::optional<bool> contact, double dt)
  {
    const bool exchanging = mode == Mode::LocalAmmoExchange;
    const bool active = ref && (HasRoute(mode) || exchanging);
    const bool shooting_rune = active && mode == Mode::OwnRune && !navigating;
    const bool quiet_supply = active && !navigating &&
      (mode == Mode::OwnBaseSupply || exchanging) && !vision.enemy_visible;
    std_msgs::msg::Int32 aim;
    aim.data = active && !shooting_rune;
    std_msgs::msg::Int32 fire;
    // Always allow fighting back while healing/resupplying if an enemy is visible and ammo/heat permit!
    fire.data = active && !shooting_rune && !ref->shooter_locked && !heat_throttled_ &&
      (ref->ammo > 0 || ref->own_fortress_active);

    const bool under_attack = (last_tick_ < self_under_attack_until_);
    std_msgs::msg::String target;
    // If taking armor fire while sieging an outpost/base, immediately drop the structure lock
    // (ENEMY_VEHICLE_FIRST forces sp_vision_25 to release outpost/base) so gimbal counter-sweep
    // turns around right away to acquire and return fire on the attacking enemy vehicle!
    const bool attack_outpost = !under_attack && (
      (mode == Mode::EnemyOutpostAttack && ref && ref->enemy_outpost_hostile && ref->enemy_outpost_hp > 0) ||
      (mode == Mode::OwnOutpostAttack && ref && ref->own_outpost_enemy_owned && ref->own_outpost_hp > 0));
    const bool attack_base = !under_attack && mode == Mode::EnemyBaseAttack;
    target.data = attack_outpost ? "ENEMY_VEHICLE_THEN_OUTPOST" :
      (attack_base ? "ENEMY_VEHICLE_THEN_BASE" : "ENEMY_VEHICLE_FIRST");
    priority_->publish(target);
    fire_->publish(fire);
    aim_->publish(aim);

    // RMUC 2027 Auto Sentry Three-Stance Selection (5.0s referee cooldown):
    //   DEFENSE (100W, 10/s cool, +25% def, 0% vuln): heal/supply/fortress/card-hold/low-HP survival
    //   ATTACK  (100W, 30/s cool, 0% def, +25% vuln): active combat, stationary outpost/base siege, pursuit, cooling burst
    //   MOVE    (150W, 10/s cool, 0% def, +25% vuln): fast cross-field patrol/transit without active combat
    std::string desired_stance = ref ? ref->stance : "MOVE";
    if (active) {
      const bool low_hp_defense = ref->hp <= 180 || healing_;
      const bool defensive_objective =
        mode == Mode::OwnOutpostHeal || mode == Mode::OwnBaseSupply || exchanging || mode == Mode::OwnFortress ||
        mode == Mode::OwnOutpostRebuild || mode == Mode::EnemyOutpostCapture || mode == Mode::EnemyFortress ||
        shooting_rune;
      const bool offensive_fire =
        vision.enemy_visible || mode == Mode::ChaseEnemy ||
        (!navigating && (mode == Mode::EnemyOutpostAttack || mode == Mode::OwnOutpostAttack || mode == Mode::EnemyBaseAttack)) ||
        (under_attack && !low_hp_defense) ||
        (!navigating && ref->heat >= 100);

      bool urgent = false;
      if (low_hp_defense || (defensive_objective && (!vision.enemy_visible || low_hp_defense))) {
        desired_stance = "DEFENSE";
        urgent = low_hp_defense || under_attack;
      } else if (offensive_fire) {
        desired_stance = "ATTACK";
        urgent = vision.enemy_visible || under_attack || ref->heat >= 140;
      } else if (navigating) {
        desired_stance = "MOVE";
        urgent = ref->buffer_energy_j < 45.0;
      } else if (heat_throttled_) {
        desired_stance = "DEFENSE";
      } else {
        desired_stance = "ATTACK";
      }

      const double since_cmd = last_tick_ - last_stance_cmd_at_;
      const double eff_cooldown = std::max(ref->stance_cooldown_s, std::max(0.0, 5.0 - since_cmd));
      if (desired_stance != ref->stance && eff_cooldown <= 0.05 &&
          (urgent ? since_cmd >= 0.3 : since_cmd >= 1.2)) {
        std_msgs::msg::String stance_msg;
        stance_msg.data = desired_stance;
        stance_->publish(stance_msg);
        last_stance_cmd_ = desired_stance;
        last_stance_cmd_at_ = last_tick_;
      }
    }

    example_interfaces::msg::Float32 spin;
    const bool calm_outpost_siege =
      !navigating && !under_attack && attack_outpost && !vision.enemy_visible;
    if (!active || quiet_supply || power_throttled_) {
      spin.data = 0.0f;
    } else if (shooting_rune) {
      // Low-speed defensive gyro spin while engaging Energy Rune:
      // keeps armor rotating against snipers while preserving 0.75 deg tracking & RANSAC fit.
      spin.data = 2.2f;
    } else if (navigating) {
      // In MOVE stance (150W), 4.5 m/s translation + 3.8 rad/s spin stays safely under 150W;
      // in ATTACK/DEFENSE (100W), cap transit spin at 2.5 rad/s to preserve buffer energy.
      spin.data = (ref->power_limit_w >= 140.0) ? 3.8f : 2.5f;
    } else if (calm_outpost_siege) {
      // Slow steady spin when uncontested on rotating outpost plates for maximum hit rate;
      // instantly jumps to full combat spin if enemy appears or armor is hit!
      spin.data = 1.8f;
    } else {
      // Stationary combat / fortress / heal / contested:
      // Pour ALL available chassis power into maximum safe spin (12 + 1.8*w^2 <= P_limit)!
      const double steady_w = std::sqrt(std::max(0.0, ref->power_limit_w - 16.0) / 1.8);
      const double cap_w = (ref->power_limit_w >= 140.0) ? 10.5 : 9.5;
      spin.data = static_cast<float>(spin_boost_ ? std::min(cap_w, steady_w + 2.6) : steady_w);
    }
    spin_->publish(spin);

    if (active || mode == Mode::Wait || mode == Mode::NavigationUnavailable) {
      PublishSmartScan(mode, vision, navigating, attack_outpost, dt);
    }

    std_msgs::msg::String message;
    const char * phase = engaging_ ? "engaging" :
      (navigating ? "moving" : ((arrived_ || exchanging) && active ? (contact == false ? "checking_card" : "holding") : "idle"));
    message.data = Json{
      {"mode", ModeNames[Index(mode)]}, {"route", active ? active_route_ : ""},
      {"phase", phase},
      {"stance", ref ? ref->stance : "MOVE"},
      {"desired_stance", desired_stance},
      {"stance_cooldown_s", ref ? ref->stance_cooldown_s : 0.0},
      {"power_limit_w", ref ? ref->power_limit_w : 150.0},
      {"aim_allowed", aim.data != 0}, {"fire_allowed", fire.data != 0},
      {"target_priority", target.data},
      {"healing_needed", healing_}, {"ammo_needed", reloading_},
      {"heat_throttled", heat_throttled_}, {"power_throttled", power_throttled_},
      {"memory_valid", vision.memory.valid},
      {"memory_pred_x", vision.memory.valid ? vision.memory.pred_x : 0.0},
      {"memory_pred_y", vision.memory.valid ? vision.memory.pred_y : 0.0},
      {"rune_phase", ref ? ref->rune_phase : "idle"},
      {"rune_chances", ref ? ref->rune_chances : 0},
      {"rune_vision_ready", ref ? ref->rune_vision_ready : false}
    }.dump();
    state_->publish(message);
  }

  rclcpp::Node::SharedPtr node_;
  std::shared_ptr<Inputs> inputs_ = std::make_shared<Inputs>();
  rclcpp::Subscription<dji_referee_protocol::msg::SelfColor>::SharedPtr dji_color_;
  rclcpp::Subscription<dji_referee_protocol::msg::GameStatus>::SharedPtr dji_game_;
  rclcpp::Subscription<dji_referee_protocol::msg::RobotPerformance>::SharedPtr dji_perf_;
  rclcpp::Subscription<dji_referee_protocol::msg::RobotHP>::SharedPtr dji_hp_;
  rclcpp::Subscription<dji_referee_protocol::msg::RobotHeat>::SharedPtr dji_heat_;
  rclcpp::Subscription<dji_referee_protocol::msg::AllowedShoot>::SharedPtr dji_ammo_;
  rclcpp::Subscription<dji_referee_protocol::msg::RFIDStatus>::SharedPtr dji_rfid_;
  rclcpp::Subscription<dji_referee_protocol::msg::FieldEvent>::SharedPtr dji_field_;
  rclcpp::Subscription<dji_referee_protocol::msg::DamageState>::SharedPtr dji_damage_;
  rclcpp::Subscription<dji_referee_protocol::msg::RobotPosition>::SharedPtr dji_pos_;
  rclcpp::Subscription<dji_referee_protocol::msg::SentryDecisionSync>::SharedPtr dji_sentry_sync_;
  rclcpp::Subscription<std_msgs::msg::String>::SharedPtr referee_, nav_, vision_track_;
  rclcpp::Subscription<nav_msgs::msg::OccupancyGrid>::SharedPtr navigation_map_;
  rclcpp::Publisher<example_interfaces::msg::Float32>::SharedPtr spin_;
  rclcpp::Publisher<geometry_msgs::msg::Twist>::SharedPtr stop_;
  rclcpp::Publisher<pb_rm_interfaces::msg::GimbalCmd>::SharedPtr scan_;
  rclcpp::Publisher<std_msgs::msg::Int32>::SharedPtr aim_, fire_;
  rclcpp::Publisher<std_msgs::msg::String>::SharedPtr priority_, stance_, state_;
  rclcpp::Publisher<std_msgs::msg::UInt32>::SharedPtr ammo_;
  rclcpp::Publisher<std_msgs::msg::UInt32>::SharedPtr rune_req_;
  bool is_red_ = true;
  bool side_auto_ = true;
  std::array<std::string, ModeNames.size()> routes_;
  std::vector<std::string> patrol_routes_;
  std::vector<std::pair<double, double>> patrol_xy_;
  std::string active_route_;
  std::string chase_route_;
  double chase_goal_x_ = 0.0;
  double chase_goal_y_ = 0.0;
  double chase_updated_at_ = 0.0;
  double chase_entered_at_ = -100.0;
  double chase_exited_at_ = -100.0;
  double own_rune_entered_at_ = -100.0;
  std::array<double, ModeNames.size()> retry_at_{};
  std::optional<Mode> mode_;
  std::optional<double> arrived_, left_card_;
  std::size_t patrol_waypoint_ = 0;
  bool arrived_on_card_ = false;
  bool engaging_ = false;
  double engage_entered_at_ = -100.0;
  double last_tick_ = 0.0;
  double scan_phase_ = 0.0;
  double next_purchase_ = 0.0;
  double next_rune_request_ = 0.0;
  double progress_at_ = 0.0;
  int objective_hp_ = -1;
  int last_own_outpost_hp_ = -1;
  double own_outpost_attacked_until_ = 0.0;
  int last_enemy_outpost_hp_ = -1;
  double captured_outpost_attacked_until_ = 0.0;
  int last_self_hp_ = -1;
  double self_under_attack_until_ = 0.0;
  double hurt_search_yaw_ = 0.0;
  bool healing_ = false;
  bool reloading_ = false;
  bool heat_throttled_ = false;
  bool power_throttled_ = false;
  bool spin_boost_ = false;
  std::string last_stance_cmd_;
  double last_stance_cmd_at_ = -100.0;
  int outpost_heal_recenter_tries_ = 0;
  std::size_t outpost_vantage_idx_ = 0;
  int outpost_navigation_failures_ = 0;
  std::array<std::string, 2> parked_outpost_views_{};
  bool use_parked_outpost_view_ = false;
};
}  // namespace

CreateRosNodePlugin(Tactics, "RMUC2027Tactics");
