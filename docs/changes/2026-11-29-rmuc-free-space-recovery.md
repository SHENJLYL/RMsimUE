# RMUC 哨兵多方向脱困

11 月 29 日 11:21 开赛的 3v3 加载了 `nav2_behaviors/BackUp`。蓝方 7 号哨兵约在 11:24:57 开始反复出现 `Collision Ahead`。此后直到被击毁，规划器没有交付新的可跟踪路线。用户指出固定倒车方向有障碍，脱困应沿有净空的一侧移动。原日志位于 `artifacts/navigation/external-20261129T032055Z-24668/navigation/20261129T032056Z-1472/`。

标准 RMUC 比赛和仿真导航通过参数适配启用已有的 `BackUpFreeSpace`，继续使用两个原导航行为树的 `BackUp` 动作。动作在新鲜的局部代价地图上检查 32 个方向，按旋转车体的含填充外接圆和 0.20 m 制动余量验算整个通道。优先完成请求距离，受限时可选较短的退出距离。速度上限为 0.50 m/s，接近终点时减速。路线经过的致命代价格和未知格都阻止动作。地图缺失、过期、路线变为阻塞或动作取消时停止本次恢复。机器人继续沿原速度管线及物理接触运动。

## Windows 验证

| 命令或检查 | 状态 |
| --- | --- |
| 在 MSVC x64 开发环境执行 `tools/environment/Build-Navigation.ps1` | 退出 0，10 个包构建并分发 DLL |
| `tools/environment/Build-RosBridge.ps1` | 退出 0，参数适配器已安装 |
| `python -m unittest discover -s tests/control -p test_navigation_console.py` | 退出 0，12 项通过 |
| `python -m unittest discover -s tests/control -p test_match_launcher.py` | 退出 0，6 项通过 |
| `python -m unittest discover -s tests/control -p test_navigation_drive_profile.py -k simulation_recovery` | 退出 0，仿真和实机配置的动作绑定通过 |
| 默认 RMUC `navigation_console_config.prepare_scene` | 退出 0，发布包和地图来源匹配 |
| `tests/native/probe_free_space_recovery.py`，带及不带 `--baseline` | 两次均退出 0。固定倒车在侧面可走的夹具中原地退出。新插件完成侧向约 0.81 m，全封闭与旧地图时保持静止，途中新增障碍时停车 |
| 3v3 原生 GPU 双 ROS 哨兵离屏短测 | 红蓝均创建并激活 `BackUpFreeSpace`，双方录包退出 0。达到采样范围后工具主动关停 UE，启动器退出 1 |

完整 `test_navigation_drive_profile.py` 在原基线及此次变更上有相同的五项既有失败，涉及历史速度、减速和速度话题断言。首次构建受 Pixi 外部缓存访问限制，第二次缺少 MSVC 标准头环境，使用 x64 开发环境后构建通过。首次原生旋转夹具将已保持的速度向量随 TF 继续旋转，修正夹具投影后复测通过。原始失败输出与命令、运行结果均保留在 `artifacts/verification/rmuc-free-space-recovery-20261129/`。

| 文件身份 | SHA-256 |
| --- | --- |
| 修改前的插件 DLL | `950bb479f0b3208defbb5a92c196410986bdb3751ae2c032bbd5482355016c5d` |
| 已部署的插件 DLL | `66cec51c822790106eb42940cffcf78594f9a3228591c800d168cf2824ed01fb` |
| ROS 参数适配器 | `118d4f6e43709a098bfbb3672451e284050fc85688d7c33f6bbf39665a30c868` |
| RMUC 导航配置 | `dabc8441fdd496754afa57f7519d6762c5da3af7e739d3d1ea375cc852d3f4b2` |

原生动作对照使用合成代价地图和 TF。原生 3v3 短测覆盖正式比赛入口的双席配置、插件加载及传感器链路。上次比赛的具体卡点缺少同步场景证据，完整 GPU 对局与 Ubuntu 原生行为仍待验证。
