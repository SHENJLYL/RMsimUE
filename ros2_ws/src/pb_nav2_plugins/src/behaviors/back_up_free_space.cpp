// Copyright 2024 Polaris Xia
// Copyright 2025 Lihan Chen
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#include "pb_nav2_plugins/behaviors/back_up_free_space.hpp"

#include <algorithm>
#include <cmath>

#include "nav2_costmap_2d/cost_values.hpp"

namespace pb_nav2_behaviors
{
namespace
{

constexpr double kMaxSpeed = 0.5;
constexpr double kStopAllowance = 0.20;
constexpr double kMaxMapAge = 0.65;

// A circular envelope covers the padded footprint at every chassis yaw. Inflate by
// half the cell diagonal so an occupied cell's full area counts in the sweep.
// When allow_departure is true, obstacles that already overlap the starting circle
// are permitted if the motion moves away from them and clears cell_radius by the
// end of the segment (recovering a chassis parked flat against a wall or corner).
bool corridorClear(
  const nav2_msgs::msg::Costmap & map, double x, double y, double yaw, double distance,
  double radius, bool allow_departure = false)
{
  const auto & metadata = map.metadata;
  const double resolution = metadata.resolution;
  const double origin_x = metadata.origin.position.x;
  const double origin_y = metadata.origin.position.y;
  const double dx = std::cos(yaw);
  const double dy = std::sin(yaw);
  if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(yaw)) {
    return false;
  }

  const double x1 = x + distance * dx;
  const double y1 = y + distance * dy;
  const double left = (std::min(x, x1) - radius - origin_x) / resolution;
  const double right = (std::max(x, x1) + radius - origin_x) / resolution;
  const double bottom = (std::min(y, y1) - radius - origin_y) / resolution;
  const double top = (std::max(y, y1) + radius - origin_y) / resolution;
  if (!(left >= 0.0 && bottom >= 0.0 && right < metadata.size_x && top < metadata.size_y)) {
    return false;
  }

  const double cell_radius = radius + resolution / std::sqrt(2.0);
  for (auto row = static_cast<unsigned>(bottom); row <= static_cast<unsigned>(top); ++row) {
    for (auto col = static_cast<unsigned>(left); col <= static_cast<unsigned>(right); ++col) {
      // Inflation costs are preferences. Lethal and unknown cells are solid for recovery.
      if (map.data[static_cast<size_t>(row) * metadata.size_x + col] <
        nav2_costmap_2d::LETHAL_OBSTACLE)
      {
        continue;
      }
      const double cx = origin_x + (col + 0.5) * resolution - x;
      const double cy = origin_y + (row + 0.5) * resolution - y;
      const double proj_raw = cx * dx + cy * dy;
      const double projection = std::clamp(proj_raw, 0.0, distance);
      const double dist_to_seg = std::hypot(cx - projection * dx, cy - projection * dy);
      if (dist_to_seg <= cell_radius) {
        if (!allow_departure) {
          return false;
        }
        const double d0 = std::hypot(cx, cy);
        const double end_dist = std::hypot(cx - distance * dx, cy - distance * dy);
        const bool already_close = (d0 <= cell_radius + 0.05);
        const bool cleared_at_end = (end_dist > cell_radius);
        const bool moving_away =
          (proj_raw <= 0.0) || (dist_to_seg >= 0.27 && dist_to_seg >= d0 - 0.02);
        if (!(already_close && cleared_at_end && moving_away)) {
          return false;
        }
      }
    }
  }
  return true;
}

double pointClearance(
  const nav2_msgs::msg::Costmap & map, double x, double y, double max_search_radius)
{
  const auto & metadata = map.metadata;
  const double resolution = metadata.resolution;
  const double origin_x = metadata.origin.position.x;
  const double origin_y = metadata.origin.position.y;
  const int left = std::max(0, static_cast<int>(std::floor((x - max_search_radius - origin_x) / resolution)));
  const int right = std::min(
    static_cast<int>(metadata.size_x) - 1,
    static_cast<int>(std::ceil((x + max_search_radius - origin_x) / resolution)));
  const int bottom = std::max(0, static_cast<int>(std::floor((y - max_search_radius - origin_y) / resolution)));
  const int top = std::min(
    static_cast<int>(metadata.size_y) - 1,
    static_cast<int>(std::ceil((y + max_search_radius - origin_y) / resolution)));
  double best = max_search_radius;
  for (int row = bottom; row <= top; ++row) {
    for (int col = left; col <= right; ++col) {
      if (map.data[static_cast<size_t>(row) * metadata.size_x + static_cast<size_t>(col)] <
        nav2_costmap_2d::LETHAL_OBSTACLE)
      {
        continue;
      }
      const double cx = origin_x + (col + 0.5) * resolution - x;
      const double cy = origin_y + (row + 0.5) * resolution - y;
      const double d = std::hypot(cx, cy);
      if (d < best) {
        best = d;
      }
    }
  }
  return best;
}

}  // namespace

void BackUpFreeSpace::onConfigure()
{
  auto node = node_.lock();
  if (!node) {
    throw std::runtime_error{"Failed to lock node"};
  }

  std::string topic;
  bool visualize;
  nav2_util::declare_parameter_if_not_declared(
    node, "local_costmap_topic", rclcpp::ParameterValue("local_costmap/costmap_raw"));
  nav2_util::declare_parameter_if_not_declared(node, "max_radius", rclcpp::ParameterValue(1.0));
  nav2_util::declare_parameter_if_not_declared(
    node, behavior_name_ + ".footprint_radius", rclcpp::ParameterValue(0.382));
  nav2_util::declare_parameter_if_not_declared(node, "visualize", rclcpp::ParameterValue(false));

  node->get_parameter("local_costmap_topic", topic);
  node->get_parameter("max_radius", max_radius_);
  node->get_parameter(behavior_name_ + ".footprint_radius", footprint_radius_);
  node->get_parameter("visualize", visualize);
  if (!std::isfinite(max_radius_) || max_radius_ <= 0.0 ||
    !std::isfinite(footprint_radius_) || footprint_radius_ <= 0.0)
  {
    throw std::invalid_argument("Invalid free space recovery radius");
  }

  costmap_sub_ = node->create_subscription<nav2_msgs::msg::Costmap>(
    topic, rclcpp::QoS(1).reliable().transient_local(),
    [this](nav2_msgs::msg::Costmap::ConstSharedPtr map) {
      std::lock_guard<std::mutex> lock(costmap_mutex_);
      costmap_ = std::move(map);
    });
  if (visualize) {
    marker_pub_ = node->create_publisher<visualization_msgs::msg::MarkerArray>(
      "back_up_free_space_markers", 1);
    marker_pub_->on_activate();
  }
}

void BackUpFreeSpace::onCleanup()
{
  costmap_sub_.reset();
  std::lock_guard<std::mutex> lock(costmap_mutex_);
  costmap_.reset();
  marker_pub_.reset();
}

nav2_msgs::msg::Costmap::ConstSharedPtr BackUpFreeSpace::currentCostmap()
{
  std::lock_guard<std::mutex> lock(costmap_mutex_);
  if (!costmap_ || costmap_->header.frame_id != global_frame_) {
    return {};
  }
  const auto now = clock_->now();
  const auto age = (now - rclcpp::Time(costmap_->header.stamp, now.get_clock_type())).seconds();
  const auto & metadata = costmap_->metadata;
  if (age < 0.0 || age > kMaxMapAge || !std::isfinite(metadata.resolution) ||
    metadata.resolution <= 0.0 || metadata.size_x == 0 || metadata.size_y == 0 ||
    costmap_->data.size() != static_cast<size_t>(metadata.size_x) * metadata.size_y)
  {
    return {};
  }
  return costmap_;
}

nav2_behaviors::Status BackUpFreeSpace::onRun(
  const std::shared_ptr<const nav2_msgs::action::BackUp::Goal> command)
{
  using nav2_behaviors::Status;
  const double distance = std::min<double>(std::abs(command->target.x), max_radius_);
  command_speed_ = std::min<double>(std::abs(command->speed), kMaxSpeed);
  command_time_allowance_ = command->time_allowance;
  end_time_ = clock_->now() + command_time_allowance_;
  if (!std::isfinite(distance) || distance <= 0.0 || !std::isfinite(command_speed_) ||
    command_speed_ <= 0.0 || command->target.y != 0.0 || command->target.z != 0.0)
  {
    return Status::FAILED;
  }

  const auto map = currentCostmap();
  if (!map || !nav2_util::getCurrentPose(
      initial_pose_, *tf_, global_frame_, robot_base_frame_, transform_tolerance_))
  {
    RCLCPP_WARN(logger_, "Free space recovery needs a current costmap and robot pose");
    return Status::FAILED;
  }

  const auto & position = initial_pose_.pose.position;
  const double initial_yaw = tf2::getYaw(initial_pose_.pose.orientation);
  departure_mode_ = false;
  constexpr int directions = 32;
  const double angle_step = 2.0 * std::acos(-1.0) / directions;
  // Try the full exit first, then a shorter one in tight areas. Prefer more
  // lateral clearance among directions with the same reachable distance.
  for (const double reach : {distance, std::min(distance, std::max(0.35, distance / 2.0))}) {
    int best_clearance = -1;
    for (int i = 0; i < directions; ++i) {
      const double yaw = initial_yaw + i * angle_step;
      for (int margin_steps = 0; margin_steps <= 3; ++margin_steps) {
        if (!corridorClear(*map, position.x, position.y, yaw, reach + kStopAllowance,
            footprint_radius_ + 0.05 * margin_steps))
        {
          break;
        }
        if (margin_steps > best_clearance) {
          best_clearance = margin_steps;
          direction_yaw_ = yaw;
        }
      }
    }
    if (best_clearance >= 0) {
      command_x_ = reach;
      RCLCPP_INFO(
        logger_, "Free space recovery selected yaw=%.3f in %s, distance=%.2f m",
        direction_yaw_, global_frame_.c_str(), command_x_);
      visualizeDirection(direction_yaw_, command_x_);
      return Status::SUCCEEDED;
    }
  }

  // Wall-hug departure fallback: if the robot is already closer than footprint_radius_
  // to a wall or corner, normal corridorClear fails at projection=0 for every direction.
  // Allow departing strictly away from existing close obstacles toward a clear endpoint.
  for (const double reach : {distance, std::min(distance, std::max(0.35, distance / 2.0))}) {
    double best_end_clearance = -1.0;
    for (int i = 0; i < directions; ++i) {
      const double yaw = initial_yaw + i * angle_step;
      if (!corridorClear(*map, position.x, position.y, yaw, reach + kStopAllowance,
          footprint_radius_, /*allow_departure=*/true))
      {
        continue;
      }
      const double end_x = position.x + reach * std::cos(yaw);
      const double end_y = position.y + reach * std::sin(yaw);
      const double end_clear = pointClearance(*map, end_x, end_y, 1.25);
      if (end_clear > best_end_clearance) {
        best_end_clearance = end_clear;
        direction_yaw_ = yaw;
      }
    }
    if (best_end_clearance > 0.0) {
      command_x_ = reach;
      departure_mode_ = true;
      RCLCPP_INFO(
        logger_,
        "Free space recovery (wall departure) selected yaw=%.3f in %s, distance=%.2f m (end_clear=%.2f m)",
        direction_yaw_, global_frame_.c_str(), command_x_, best_end_clearance);
      visualizeDirection(direction_yaw_, command_x_);
      return Status::SUCCEEDED;
    }
  }

  stopRobot();
  RCLCPP_WARN(logger_, "Free space recovery found no clear exit");
  return Status::FAILED;
}

nav2_behaviors::Status BackUpFreeSpace::onCycleUpdate()
{
  using nav2_behaviors::Status;
  geometry_msgs::msg::PoseStamped pose;
  const auto map = currentCostmap();
  if ((command_time_allowance_.seconds() > 0.0 && clock_->now() >= end_time_) ||
    !map || !nav2_util::getCurrentPose(
      pose, *tf_, global_frame_, robot_base_frame_, transform_tolerance_))
  {
    stopRobot();
    RCLCPP_WARN(logger_, "Free space recovery lost the costmap or pose, or timed out");
    return Status::FAILED;
  }

  const double dx = std::cos(direction_yaw_);
  const double dy = std::sin(direction_yaw_);
  const double x = pose.pose.position.x;
  const double y = pose.pose.position.y;
  const auto & start = initial_pose_.pose.position;
  const double progress = (x - start.x) * dx + (y - start.y) * dy;
  feedback_->distance_traveled = std::max(0.0, progress);
  action_server_->publish_feedback(feedback_);
  if (progress >= command_x_) {
    stopRobot();
    return Status::SUCCEEDED;
  }

  const double left = command_x_ - progress;
  if (departure_mode_ &&
    corridorClear(*map, x, y, direction_yaw_, left + kStopAllowance, footprint_radius_, false))
  {
    departure_mode_ = false;
  }
  if (!corridorClear(
      *map, x, y, direction_yaw_, left + kStopAllowance, footprint_radius_, departure_mode_))
  {
    stopRobot();
    RCLCPP_WARN(logger_, "Free space recovery exit became obstructed");
    return Status::FAILED;
  }

  const double speed = std::min(command_speed_, std::max(0.10, 2.0 * left));
  const double angle = direction_yaw_ - tf2::getYaw(pose.pose.orientation);
  auto velocity = std::make_unique<geometry_msgs::msg::Twist>();
  velocity->linear.x = speed * std::cos(angle);
  velocity->linear.y = speed * std::sin(angle);
  vel_pub_->publish(std::move(velocity));
  return Status::RUNNING;
}

void BackUpFreeSpace::visualizeDirection(double yaw, double distance)
{
  if (!marker_pub_) {
    return;
  }
  visualization_msgs::msg::Marker marker;
  marker.header.frame_id = global_frame_;
  marker.header.stamp = clock_->now();
  marker.ns = "direction";
  marker.type = visualization_msgs::msg::Marker::ARROW;
  marker.action = visualization_msgs::msg::Marker::ADD;
  marker.scale.x = 0.05;
  marker.scale.y = 0.1;
  marker.scale.z = 0.1;
  marker.color.g = 1.0f;
  marker.color.a = 1.0f;
  auto start = initial_pose_.pose.position;
  auto end = start;
  end.x += distance * std::cos(yaw);
  end.y += distance * std::sin(yaw);
  marker.points = {start, end};
  visualization_msgs::msg::MarkerArray markers;
  markers.markers.push_back(std::move(marker));
  marker_pub_->publish(markers);
}

}  // namespace pb_nav2_behaviors

#include "pluginlib/class_list_macros.hpp"
PLUGINLIB_EXPORT_CLASS(pb_nav2_behaviors::BackUpFreeSpace, nav2_core::Behavior)
