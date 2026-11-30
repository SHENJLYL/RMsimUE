param(
    [string]$RobotId = 'aim_sentry',
    [int]$Domain = 71,
    [double]$MuzzleSpeedMps = 24.5,
    [switch]$RequireBehaviorSwitch,
    [switch]$ManualMatch,
    [switch]$RuntimeReady
)
$ErrorActionPreference = 'Stop'
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
if ($ManualMatch -and -not $RuntimeReady) {
    & (Join-Path $PSScriptRoot 'run-env.ps1') -Command @('powershell.exe', '-NoProfile', '-ExecutionPolicy', 'Bypass',
        '-File', $PSCommandPath, '-ManualMatch', '-RuntimeReady', '-RobotId', $RobotId, '-Domain', $Domain,
        '-MuzzleSpeedMps', $MuzzleSpeedMps)
    exit $LASTEXITCODE
}
$env:ROS_DOMAIN_ID = "$Domain"
if ($ManualMatch) { $env:ROS_LOCALHOST_ONLY = '1' }

$pyPaths = @(
    (Join-Path $root 'ros2_ws/src/sp_vision_25'),
    (Join-Path $root 'ros2_ws/src/rmsim_bridge'),
    (Join-Path $root 'ros2_ws/install_bridge/rmsim_bridge/Lib/site-packages'),
    (Join-Path $root 'ros2_ws/install_control/sp_msgs/Lib/site-packages'),
    (Join-Path $root 'ros2_ws/install_control/pb_rm_interfaces/Lib/site-packages')
)
$amentPaths = @(
    (Join-Path $root 'ros2_ws/install_vision/sp_vision_25'),
    (Join-Path $root 'ros2_ws/install_control/sp_msgs'),
    (Join-Path $root 'ros2_ws/install_control/pb_rm_interfaces'),
    (Join-Path $root 'ros2_ws/install_behavior/dji_referee_protocol'),
    (Join-Path $root 'ros2_ws/install_bridge/rmsim_bridge')
)
$binPaths = @(
    (Join-Path $root 'ros2_ws/install_control/sp_msgs/bin'),
    (Join-Path $root 'ros2_ws/install_control/pb_rm_interfaces/bin'),
    (Join-Path $root 'ros2_ws/install_behavior/dji_referee_protocol/bin')
)
$env:PATH = ($binPaths -join ';') + ';' + $env:PATH
$env:AMENT_PREFIX_PATH = ($amentPaths -join ';') + $(if ($env:AMENT_PREFIX_PATH) { ';' + $env:AMENT_PREFIX_PATH } else { '' })
$env:PYTHONPATH = ($pyPaths -join ';') + $(if ($env:PYTHONPATH) { ';' + $env:PYTHONPATH } else { '' })

$reqBt = if ($RequireBehaviorSwitch -or $ManualMatch) { 'true' } else { 'false' }
$cppExe = Join-Path $root 'ros2_ws/install_vision/sp_vision_25/lib/sp_vision_25/vision_node.exe'
$assetsDir = Join-Path $root 'ros2_ws/src/sp_vision_25/assets'

$params = @('--ros-args', '-p', "robot_id:=$RobotId", '-p', "muzzle_speed_mps:=$MuzzleSpeedMps", '-p', "require_behavior_switch:=$reqBt")
if ($ManualMatch) { $params += @('-p', 'referee_mode:=sim', '-p', 'use_sim_time:=true') }
if (Test-Path $cppExe) {
    Write-Host "[sp_vision_25] Starting C++17 Vision Auto-Aim (robot_id=$RobotId, domain=$Domain, require_bt=$reqBt)..."
    $command = @($cppExe) + $params + @('-p', "assets_dir:=$assetsDir")
} else {
    Write-Host "[sp_vision_25] C++ binary not found, falling back to Python vision_node (run Build-Vision.ps1 to build C++)..."
    $command = @('python', '-c', 'from sp_vision_25.vision_node import main; main()') + $params
}
if ($ManualMatch) {
    $visionArguments = $command[1..($command.Count - 1)]
    & $command[0] @visionArguments
} else {
    & (Join-Path $PSScriptRoot 'run-env.ps1') -Command $command
}
exit $LASTEXITCODE
