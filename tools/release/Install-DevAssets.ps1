param(
    [string]$ZipPath = '',
    [switch]$VerifyOnly
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))

if (-not $VerifyOnly) {
    if ([string]::IsNullOrWhiteSpace($ZipPath)) {
        throw 'Pass -ZipPath "<path-to-RMSim-RMUC2027-DevAssets.zip>" (or pass -VerifyOnly to check existing files).'
    }
    $resolvedZip = (Resolve-Path -LiteralPath $ZipPath -ErrorAction Stop).Path
    Write-Output "Extracting $resolvedZip -> $root ..."
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [IO.Compression.ZipFile]::ExtractToDirectory($resolvedZip, $root, $true)
    Write-Output 'Extraction finished.'
}

Write-Output '=== Verifying RMUC 2027 Source-Debugging Assets ==='
$requiredChecks = @(
    @{ Rel = 'unreal/RMSim/Content/RMSim/Maps/rmuc2027'; Type = 'Container'; Desc = 'RMUC 2027 UE5 地图与场馆资产' },
    @{ Rel = 'unreal/RMSim/Content/RMSim/Collision';     Type = 'Container'; Desc = 'UE 碰撞体资产' },
    @{ Rel = 'unreal/RMSim/Content/RMSim/Imported';      Type = 'Container'; Desc = 'AIM 哨兵 UE 网格与材质' },
    @{ Rel = 'assets/vehicles/aim_sentry/ue_mesh_rig.json'; Type = 'Leaf';   Desc = 'AIM 哨兵分件骨骼配置' },
    @{ Rel = 'assets/vehicles/aim_sentry/mujoco/rmuc2027/manifest.json'; Type = 'Leaf'; Desc = 'RMUC 2027 MuJoCo 清单' },
    @{ Rel = 'assets/vehicles/aim_sentry/mujoco/rmuc2027/model.xml';     Type = 'Leaf'; Desc = 'RMUC 2027 MuJoCo 模型' },
    @{ Rel = 'assets/maps/rmuc2027/navigation-console-platform-support-v2/terrain-support.bin'; Type = 'Leaf'; Desc = 'Nav2 地形支撑栅格' },
    @{ Rel = 'third_party/mujoco-sdk/4.0.1-rmsim-static-world-flex.3/windows-x86_64/c-api/include/mujoco/mujoco.h'; Type = 'Leaf'; Desc = 'MuJoCo 4.0.1 C-API SDK' },
    @{ Rel = 'third_party/hwauto_buff2026/buff.onnx'; Type = 'Leaf'; Desc = '能量机关视觉 ONNX 模型' }
)

$missing = 0
foreach ($c in $requiredChecks) {
    $full = Join-Path $root $c.Rel
    $ok = Test-Path -LiteralPath $full -PathType $c.Type
    if ($ok) {
        Write-Output ("  [ OK ] {0}  ({1})" -f $c.Rel, $c.Desc)
    } else {
        Write-Output ("  [MISS] {0}  ({1})" -f $c.Rel, $c.Desc)
        $missing++
    }
}

if ($missing -gt 0) {
    Write-Error "Asset check failed: $missing required item(s) missing. Download RMSim-RMUC2027-DevAssets.zip from GitHub Releases and extract into $root."
    exit 2
}

Write-Output 'All required RMUC 2027 assets are in place! Next: run .\tools\unreal\Build-ImportLab.ps1'
exit 0
