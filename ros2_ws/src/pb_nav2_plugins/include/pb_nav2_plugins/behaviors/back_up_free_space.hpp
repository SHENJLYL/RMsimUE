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

#ifndef PB_NAV2_PLUGINS__BEHAVIORS__BACK_UP_FREE_SPACE_HPP_
#define PB_NAV2_PLUGINS__BEHAVIORS__BACK_UP_FREE_SPACE_HPP_

#include <mutex>

#include "nav2_behaviors/plugins/drive_on_heading.hpp"
#include "nav2_msgs/msg/costmap.hpp"
#include "visualization_msgs/msg/marker_array.hpp"

namespace pb_nav2_behaviors
{

// Keeps the Nav2 BackUp action interface while selecting an omnidirectional exit.
class BackUpFreeSpace : public nav2_behaviors::DriveOnHeading<nav2_msgs::action::BackUp>
{
public:
  void onConfigure() override;
  void onCleanup() override;
  nav2_behaviors::Status onRun(
    const std::shared_ptr<const nav2_msgs::action::BackUp::Goal> command) override;
  nav2_behaviors::Status onCycleUpdate() override;

private:
  nav2_msgs::msg::Costmap::ConstSharedPtr currentCostmap();
  void visualizeDirection(double yaw, double distance);

  rclcpp::Subscription<nav2_msgs::msg::Costmap>::SharedPtr costmap_sub_;
  std::mutex costmap_mutex_;
  nav2_msgs::msg::Costmap::ConstSharedPtr costmap_;
  rclcpp_lifecycle::LifecyclePublisher<visualization_msgs::msg::MarkerArray>::SharedPtr marker_pub_;
  double direction_yaw_{};
  double max_radius_{};
  double footprint_radius_{};
  bool departure_mode_{false};
};

}  // namespace pb_nav2_behaviors

#endif  // PB_NAV2_PLUGINS__BEHAVIORS__BACK_UP_FREE_SPACE_HPP_
