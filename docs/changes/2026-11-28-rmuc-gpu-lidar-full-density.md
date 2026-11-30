# RMUC GPU 雷达全量采样

比赛启动器默认勾选 GPU 雷达，取消勾选可使用 CPU。双哨兵选择 GPU 时，每车 10 Hz、每帧 20,000 槽，每通道 5,000 槽。CPU 双哨兵仍为每帧 5,000 槽、四个通道各 1,250 槽。两种模式的 Point-LIO 都使用 `point_filter_num=1`。通过既有雷达元数据识别 GPU BVH，保留 CPU 降采样路径和 CPU 全量原始设置。显式 `-LidarRayScale` 仍可覆盖发射侧采样。

UE 5.8 `Build-ImportLab.ps1 -EngineRoot E:/simulator-tools/UE_5.8` 和 Windows ROS `Build-RosBridge.ps1` 构建退出 0。Point-LIO 配置快照、比赛启动器、导航控制台和 Mid-360 协议共 37 项测试通过。默认导航包预检通过。 启动器默认值用 Windows Tk 实例验证，初始状态传入 -GpuLidar，取消勾选传入 -CpuLidar。比赛启动器与导航控制台共 18 项测试通过。

标准比赛入口以 `-RosVehicleTeam both -AutoSentry -GpuLidar` 原生离屏启动双相机 3v3，使用引擎默认采样。红方和蓝方分别录到 212 和 212 组 Livox 与 PointCloud2。逐帧校验采样数、四通道顺序、5 µs 槽间隔和 100 ms 仿真帧周期，匹配区间内无缺帧。约 21.1 秒的扫描跨度对应 21.18 s 红方和 21.15 s 蓝方录包墙钟。两侧生成的 Point-LIO 配置都取 1，各发布 178 条雷达里程计。

达到采样门槛后测试脚本主动结束离屏比赛，启动器退出 1，两个录包均返回 0，本轮测试进程均已退出。范围为 Windows 双车采样和估计链路短测，整局定位误差与 Ubuntu 原生运行未复测。

本机录包、运行参数、日志指针和分析脚本位于 `artifacts/verification/rmuc-gpu-full-density-20261128/`。验证摘要 `verification.json` 的 SHA-256 是 `0d155e9c83f90235640588caa7ab1555bdaa402884fbb99fa805e1f31713a893`。
