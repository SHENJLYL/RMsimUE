# RMUC 双哨兵雷达采样统一

以下是双后端 0.25× 的历史对照。当前 GPU 默认已按用户要求恢复为全量密度，见 [全量 GPU 采样](2026-11-28-rmuc-gpu-lidar-full-density.md)。

双 ROS 哨兵共用 0.25× 默认采样倍率。CPU Chaos 和 GPU BVH 均按步长 4 选择完整的四通道组。每车 10 Hz、每帧 5,000 槽，每个通道 1,250 槽。Point-LIO 读取组步长并使用 `point_filter_num=1`，保留发送端采样的四个通道。启动器默认选择 CPU。单哨兵倍率为 1×，`-LidarRayScale` 仍可覆盖两种后端的默认采样。

## Windows 验证

以 `Build-ImportLab.ps1 -EngineRoot E:/simulator-tools/UE_5.8` 编译，退出 0，日志为 `Result: Succeeded`。比赛启动器 6 项、导航控制台 12 项、Mid-360 协议 14 项测试通过。默认 RMUC 导航包来源预检通过。

用标准 `Start-Simulator.ps1 -RosVehicleTeam both -AutoSentry` 启动同一套 3v3 编队，分别指定 `-GpuLidar` 和 `-CpuLidar`。两次均保留双 15 Hz 相机并离屏运行，使用引擎自动选择的雷达倍率。录制红蓝双方 Livox、PointCloud2、Point-LIO 里程计和时钟。

| 后端 | 红方帧数 | 蓝方帧数 | 每车每帧四通道槽数 | Point-LIO 抽取 |
| --- | ---: | ---: | --- | ---: |
| GPU BVH | 233 | 233 | 1,250 / 1,250 / 1,250 / 1,250 | 1 |
| CPU Chaos | 212 | 212 | 1,250 / 1,250 / 1,250 / 1,250 | 1 |

两种后端的已录制帧均遵循相同的槽位顺序、帧内偏移和 100 ms 帧间隔。每一侧的 Livox 和 PointCloud2 按仿真时间匹配后逐帧一致，匹配区间未发现缺失帧。四个 Point-LIO 运行配置均为 1，且各自发布了里程计。达到采样门槛后测试脚本主动结束离屏比赛，启动器退出 1，录包均正常关闭并确认无本轮残留进程。本次范围为原生 Windows 短测和采样协议，回波命中及整局定位误差有待单独对照。

本机脚本、完整启动参数、录包与逐帧结果位于 `artifacts/verification/rmuc-lidar-backend-parity-20261128/`。验证摘要为 `verification.json`，SHA-256 为 `27e2f92625d05196adb1ffcb67696bf898ab70e3386a9d789627bdc4ca5c2b00`。
