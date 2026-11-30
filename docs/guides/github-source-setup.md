# 从 GitHub 源码克隆、放置资产与本地调试指南

> 本指南面向希望从 GitHub 下载 **RM Simulator (RMSim)** 源码并在本地（UE 5.8 + Visual Studio 2022 + 原生 ROS 2）编译、运行与二次开发调试的开发者。

---

## 1. 为什么采用「GitHub 源码仓 + Release 资产包」拆分？

本仓库包含大量二进制网格、UE `.uasset` 贴图/碰撞体与 80 MB 级 MuJoCo 模型（完整 RMUC 2027 调试资产未压缩约 **1.10 GB**，若包含战雷弗兰德斯支线大地图则超过 4.8 GB，且单文件超过 GitHub 普通仓 100 MB 硬限与 Git LFS 免费流量配额）。

因此项目采用最稳健、零 LFS 限流坑的开源分发结构：
1. **GitHub 源码仓库（`git clone`）**：仅包含纯源码、着色器、配置脚本、车辆/地图轻量描述、HUD 贴图与文档，体积小、拉取极快，且**无任何本机绝对路径硬编码**。
2. **GitHub Releases 调试资产包（`RMSim-RMUC2027-DevAssets.zip`）**：单文件压缩包（远小于 GitHub Releases 2 GB 免费单文件上限），解压到仓库根目录即可一次性还原全部 RMUC 2027 地图、车辆模型、碰撞体、MuJoCo 物理模型、MuJoCo C-API SDK 与能量机关推理模型。

---

## 2. 环境准备（Windows 10/11 x64）

| 依赖 | 推荐版本 / 来源 | 路径配置说明 |
| :--- | :--- | :--- |
| **Git** | Git for Windows | 用于拉取源码 |
| **Visual Studio 2022** | 安装「使用 C++ 的桌面开发」与 Windows 10/11 SDK | 编译脚本通过 `vswhere` 自动定位 |
| **Unreal Engine 5.8** | Epic Games Launcher 安装 UE 5.8 | 建议设置环境变量 `UE_ROOT`（例如 `C:\Program Files\Epic Games\UE_5.8`）；若未设置，脚本会自动扫描注册表与常见 Epic Games 安装目录 |
| **Pixi**（如需编译/运行原生 ROS 2 哨兵算法） | [pixi.sh](https://pixi.sh) | 自动解析 `PATH` 中的 `pixi` 或 `$env:PIXI_EXE`；缓存自动落在仓库内 `artifacts/cache/` |
| **Python 3.10+** | 系统 Python 或 Pixi 环境 | 用于桌面启动器 `Play-Simulator.cmd` 与车辆包校验工具 |

---

## 3. 资产放置清单（把哪些内容放在哪）

下载对应版本的 **`RMSim-RMUC2027-DevAssets.zip`**（位于 GitHub Releases 页面）后，直接解压到克隆后的仓库根目录（**不要多套一层文件夹**），或运行一键安装与核验脚本：

```powershell
# 在仓库根目录执行（自动解压并逐项核验全部必需资产）
.\tools\release\Install-DevAssets.ps1 -ZipPath "你的下载路径\RMSim-RMUC2027-DevAssets.zip"
```

如需手动放置或核对每个目录的精确位置，请对照下表（所有路径均相对仓库根目录 `<REPO_ROOT>/`）：

| 相对仓库根目录路径 | 内容说明 | 是否必需 |
| :--- | :--- | :---: |
| `unreal/RMSim/Content/RMSim/Maps/rmuc2027/` | RMUC 2027 官方赛场与场馆 UE5 地图/静态网格/材质贴图（`.uasset`） | ✅ 必需 |
| `unreal/RMSim/Content/RMSim/Collision/` | AIM 哨兵与赛场 UE 碰撞体资产（`.uasset`） | ✅ 必需 |
| `unreal/RMSim/Content/RMSim/Imported/` | AIM 哨兵导入 UE 的分件静态网格与材质资产（`.uasset`） | ✅ 必需 |
| `assets/vehicles/aim_sentry/ue_mesh_rig.json` | AIM 哨兵 15 分件骨骼、云台与传感器挂点描述 | ✅ 必需 |
| `assets/vehicles/aim_sentry/mujoco/rmuc2027/` | RMUC 2027 MuJoCo 物理场景（`model.xml`、`manifest.json`、`raw_geometry/`） | ✅ 必需 |
| `assets/maps/rmuc2027/navigation-console-platform-support-v2/` | Nav2 导航栅格（`map.pgm`）与地形支撑文件（`terrain-support.bin`） | ✅ 必需 |
| `third_party/mujoco-sdk/4.0.1-rmsim-static-world-flex.3/windows-x86_64/` | MuJoCo 4.0.1 C-API 头文件（`c-api/include/mujoco/mujoco.h`）、`lib/mujoco.lib` 与 `bin/mujoco.dll`（供 `RMSim.Build.cs` 开启 `RMSIM_WITH_MUJOCO=1`） | ✅ 必需 |
| `third_party/hwauto_buff2026/buff.onnx` | 大小能量机关神经网络视觉推理模型 | ✅ 必需 |
| `assets/vehicles/aim_sentry/model/` & `textures/` | AIM 哨兵原始分件 FBX 与源贴图（用于 Blender/UE 重新导模调试） | 可选（已含在资产包内） |
| `artifacts/build/rmuc-rune-vision/rmsim_rune_vision.dll` | 能量机关视觉原生桥接 DLL（可选预编译件） | 可选（已含在资产包内） |

随时可运行以下命令检查本地资产是否完整：
```powershell
.\tools\release\Install-DevAssets.ps1 -VerifyOnly
```

---

## 4. 四步从源码编译、运行与调试

> **路径要求**：请将仓库克隆到**不含中文与空格**的任意路径（例如 `C:\dev\RMsimUE` 或 `D:\code\RMsimUE`）。

```powershell
# 1. 克隆源码仓
git clone https://github.com/SHENJLYL/RMsimUE.git
cd RMsimUE

# 2. 解压并核验 GitHub Releases 下载的调试资产包
.\tools\release\Install-DevAssets.ps1 -ZipPath "..\RMSim-RMUC2027-DevAssets.zip"

# 3. 编译 UE 5.8 C++ 仿真模块（自动探测 UE 5.8，也可显式传 -EngineRoot）
.\tools\unreal\Build-ImportLab.ps1

# 4. 启动仿真器（方式 A：双击桌面启动器；方式 B：命令行直接调试）
.\Play-Simulator.cmd
```

### 常用源码调试命令

```powershell
# 在 UE 5.8 编辑器中打开工程进行 C++ / 材质 / 场景调试
& "$env:UE_ROOT\Engine\Binaries\Win64\UnrealEditor.exe" "$PWD\unreal\RMSim\RMSim.uproject"

# 仅跑手动试驾 / 静态靶训练（不依赖 ROS 2）
.\tools\unreal\Start-Simulator.ps1 -NoLumen

# 运行 RMUC 2027 全量 145 项自动化规则与几何回归验证（无头快速验证）
& "$env:UE_ROOT\Engine\Binaries\Win64\UnrealEditor-Cmd.exe" "$PWD\unreal\RMSim\RMSim.uproject" -game -NullRHI -Unattended -NoSound -NoSplash -MapFile="$PWD\assets\maps\rmuc2027\map.json" -MeshRigFile="$PWD\assets\vehicles\aim_sentry\ue_mesh_rig.json" -SpawnId=red -RefereeEconomyTraversalProof

# 如需编译原生 ROS 2 视觉自瞄节点（sp_vision_25）
.\tools\environment\Build-Vision.ps1
```

---

## 5. 维护者：如何一键生成并上传 GitHub Release 资产包

仓库维护者在更新模型/地图/车辆后，只需在仓库根目录执行一行命令即可生成无本机绝对路径的 **`RMSim-RMUC2027-DevAssets.zip`** 及 SHA256 校验文件：

```powershell
# 预览将要打包的全部目录与体积（不落盘）
.\tools\release\Package-DevAssets.ps1 -DryRun

# 正式生成 artifacts/release/RMSim-RMUC2027-DevAssets.zip 与 .sha256
.\tools\release\Package-DevAssets.ps1
```

然后按以下步骤发布到 GitHub：
1. `git push origin <branch>` 推送最新源码（`.gitignore` 已自动排除大二进制资产与编译产物）。
2. 打开 GitHub 仓库的 **Releases → Draft a new release**，创建新 Tag（如 `v2027.1-dev`）。
3. 将 `artifacts/release/RMSim-RMUC2027-DevAssets.zip` 与 `artifacts/release/RMSim-RMUC2027-DevAssets.zip.sha256` 拖入 Release 附件并发布。
4. 将 Release 下载链接填入主 [README.md](../../README.md) 对应表格即可。
