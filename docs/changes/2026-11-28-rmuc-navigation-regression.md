# RMUC 3v3 导航回归与录包验收

11 月 28 日以原六车编队运行 Windows 离屏。红蓝各自录制原始雷达、IMU、TF、里程计、AMCL、规划路径、代价地图和仿真真值。蓝 3 号保留手动席并静置。GPU 基线、低增益对照、最终高增益配置均打到裁判结算。另保留发生漂移的 CPU 中途对照和仅恢复高增益的中途对照。真值只参与离线评估。

## 复现和处理

- 先恢复旧导航 YAML，实际双席上限为 4.5 m/s，膨胀 0.45 m，可通行坡度 35°，前视上限 2.65 m。物理步长与场地数据沿用现有模型。
- GPU 基线蓝方真值约 (2.879, 5.677) 时，收到占用格目标 (3.03, 4.24)。红方真值约 (2.980, 4.647) 时，规划器把未复验的旧路线返回给控制器，日志显示起点净空 0。仿真追击目标现在检查静态地图和旋转车身净空，非法候选撤回。缓存只走按当前代价地图验证的入口。恢复 90 s 行为树超时，取消重复的 6.5 s 检测，沿用 Nav2 进度检查。停转前哨 XML 与 C++ 的观察点统一为 (4.6, 3.4) 及 (-4.6, -3.4)。
- GPU 原始每帧 20,000 槽，固定抽取 8 会留下一个通道。同一录包用抽取 3 恢复四通道，但红蓝两边的 Point-LIO 误差都变大。默认退回验收过的 CPU 四通道，5,000 槽配抽取 1。GPU 可显式选择。 [同录包对照](../../artifacts/verification/rmuc-navigation-regression-20261128/analysis/replay-metrics.json)
- CPU 单项对照仍复现漂移。红方真值 (6.460, 4.597) 和蓝方 (-2.796, -0.753) 附近出现早期偏差；一秒陀螺积分与 TF 组合出的安装姿态最大差 63.1° / 35.4°，同段角速度触及量程。CPU 对照里，回到旧 ROS 控制后定位恢复。随后把较高的伺服刚度、阻尼、扭矩设置还原，并保留世界系控制抑制瞬时俯仰速度前馈的措施。ROS 哨兵使用一套限速的世界朝向控制输出。手动与内置步兵 AI 的原稳向入口继续使用同样的高增益。蓝方 AMCL 地图跳变的独立重放也已留档。
 
## 完整对局结果

| 指标 | GPU 基线红 | GPU 基线蓝 | 修复后红 | 修复后蓝 |
| --- | ---: | ---: | ---: | ---: |
| Point-LIO 平面误差 P95 | 1.718 m | 9.846 m | 0.086 m | 0.087 m |
| AMCL 平面误差 P95 | 11.057 m | 15.214 m | 0.182 m | 0.197 m |
| 规划起点越界 | 0 | 0 | 0 | 0 |
| 未复验缓存回退 | 74 | 60 | 0 | 0 |

修复后红蓝一秒陀螺积分最大误差为 2.62° / 2.42°。Nav2、C++ 行为树与 UE 构建成功，导航控制台 12 项与 Point-LIO 配置 5 项测试通过。比赛轨迹由实际战术与对抗生成，整局对比覆盖合并改动后的效果；精确点云抽样对照来自同一录包重放。

固定俯仰目标且底盘移动或旋转期间，自动哨兵世界俯仰误差 P95 为 4.75° / 4.93°。手动 MuJoCo 输入探针结论为 取得旋转中的云台样本，手动门禁有未通过项。 [俯仰统计](../../artifacts/verification/rmuc-navigation-regression-20261128/analysis/world-pitch.json) · [手动测试](../../artifacts/verification/rmuc-navigation-regression-20261128/analysis/manual-summary.json)

[红方最终录包](../../artifacts/verification/rmuc-navigation-regression-20261128/verified-stable-gimbal/red/rosbag/metadata.yaml) · [蓝方最终录包](../../artifacts/verification/rmuc-navigation-regression-20261128/verified-stable-gimbal/blue/rosbag/metadata.yaml) · [完整回执](../../artifacts/verification/rmuc-navigation-regression-20261128/analysis/verification.json)
