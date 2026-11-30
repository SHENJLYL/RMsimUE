param([switch]$Clean)
$ErrorActionPreference = 'Stop'

$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
$ws = Join-Path $root 'ros2_ws'

if ($Clean) {
    foreach ($dir in @('build_vision', 'install_vision', 'log_vision')) {
        $full = Join-Path $ws $dir
        if (Test-Path $full) {
            Remove-Item -Recurse -Force $full
        }
    }
}

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsPath) {
    throw 'Visual Studio x64 C++ toolchain not found.'
}
$vcvars = Join-Path $vsPath 'VC\Auxiliary\Build\vcvars64.bat'
cmd /c "`"$vcvars`" >nul && set" | ForEach-Object {
    if ($_ -match '^([^=]+)=(.*)$') {
        [Environment]::SetEnvironmentVariable($matches[1], $matches[2], 'Process')
    }
}

# Expose upstream ROS 2 message overlays (sp_msgs + dji_referee_protocol) to CMake
$overlayPrefixes = @(
    (Join-Path $ws 'install_control/sp_msgs'),
    (Join-Path $ws 'install_control/pb_rm_interfaces'),
    (Join-Path $ws 'install_behavior/dji_referee_protocol')
) | Where-Object { Test-Path $_ }

$existingPrefix = $env:CMAKE_PREFIX_PATH
$env:CMAKE_PREFIX_PATH = ($overlayPrefixes -join ';') + $(if ($existingPrefix) { ';' + $existingPrefix } else { '' })
$existingAment = $env:AMENT_PREFIX_PATH
$env:AMENT_PREFIX_PATH = ($overlayPrefixes -join ';') + $(if ($existingAment) { ';' + $existingAment } else { '' })

$buildCmd = @(
    'colcon',
    '--log-base', (Join-Path $ws 'log_vision'),
    'build',
    '--base-paths', (Join-Path $ws 'src/sp_vision_25'),
    '--build-base', (Join-Path $ws 'build_vision'),
    '--install-base', (Join-Path $ws 'install_vision'),
    '--packages-select', 'sp_vision_25',
    '--cmake-args', '-G', 'Ninja', '-DBUILD_TESTING=OFF', '-DCMAKE_BUILD_TYPE=Release',
    '--event-handlers', 'console_direct+'
)

$cacheRoot = if ($env:RMSIM_CACHE_ROOT) {
    $env:RMSIM_CACHE_ROOT
} elseif (Test-Path -LiteralPath 'E:\simulator-cache' -PathType Container) {
    'E:\simulator-cache'
} else {
    Join-Path $root 'artifacts\cache'
}
$pixiCache = Join-Path $cacheRoot 'pixi'
$pixiHome = Join-Path $cacheRoot 'pixi-home'
$tmpDir = Join-Path $cacheRoot 'tmp'
$rosLogs = Join-Path $cacheRoot 'ros-logs'
$colconHome = Join-Path $cacheRoot 'colcon-home'
New-Item -ItemType Directory -Force -Path $pixiCache, $pixiHome, $tmpDir, $rosLogs, $colconHome | Out-Null

$env:PIXI_CACHE_DIR = $pixiCache
$env:PIXI_HOME = $pixiHome
$env:PIXI_NO_CONFIG = '1'
$env:TEMP = $tmpDir
$env:TMP = $tmpDir
$env:PYTHONNOUSERSITE = '1'
$env:ROS_LOG_DIR = $rosLogs
$env:COLCON_HOME = $colconHome

$pixiExe = $null
if ($env:PIXI_EXE -and (Test-Path -LiteralPath $env:PIXI_EXE -PathType Leaf)) {
    $pixiExe = $env:PIXI_EXE
} else {
    $cmd = Get-Command pixi -ErrorAction SilentlyContinue
    if ($cmd) {
        $pixiExe = $cmd.Source
    } else {
        foreach ($cand in @(
            (Join-Path $env:USERPROFILE '.pixi\bin\pixi.exe'),
            'E:\simulator-tools\pixi\pixi.exe'
        )) {
            if (Test-Path -LiteralPath $cand -PathType Leaf) { $pixiExe = $cand; break }
        }
    }
}
if (-not $pixiExe) {
    throw 'pixi executable not found. Install Pixi (https://pixi.sh) or set $env:PIXI_EXE.'
}

Push-Location $ws
try {
    & $pixiExe run --manifest-path (Join-Path $PSScriptRoot 'pixi.toml') @buildCmd
    $code = $LASTEXITCODE
} finally {
    Pop-Location
}
exit $code
