param(
    [string]$OutputDir = 'artifacts/release',
    [string]$ArchiveName = 'RMSim-RMUC2027-DevAssets.zip',
    [switch]$ExcludeSourceFbx,
    [switch]$DryRun
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
$outRoot = if ([IO.Path]::IsPathRooted($OutputDir)) { [IO.Path]::GetFullPath($OutputDir) } else { [IO.Path]::GetFullPath((Join-Path $root $OutputDir)) }
$stageDir = Join-Path $outRoot 'dev-assets-stage'
$zipPath = Join-Path $outRoot $ArchiveName

# Every runtime & source-debugging binary/large asset excluded from Git history (matches .gitignore).
# Extracting the resulting zip directly into the cloned repo root restores a complete buildable/debuggable RMUC 2027 workspace.
$dirItems = @(
    @{ Rel = 'unreal/RMSim/Content/RMSim/Maps/rmuc2027'; Required = $true;  Note = 'RMUC 2027 UE5 地图/场馆/贴图资产' },
    @{ Rel = 'unreal/RMSim/Content/RMSim/Collision';     Required = $true;  Note = '车辆与场地 UE 碰撞体 .uasset' },
    @{ Rel = 'unreal/RMSim/Content/RMSim/Imported';      Required = $true;  Note = 'AIM 哨兵 UE 静态网格与材质资产' },
    @{ Rel = 'assets/vehicles/aim_sentry/mujoco/rmuc2027'; Required = $true; Note = 'RMUC 2027 MuJoCo 物理模型 (model.xml / manifest.json / raw_geometry)' },
    @{ Rel = 'assets/vehicles/aim_sentry/textures';      Required = $false; Note = 'AIM 哨兵贴图源资源' },
    @{ Rel = 'assets/maps/rmuc2027/navigation-console-platform-support-v2'; Required = $true; Note = 'Nav2 导航栅格与地形支撑图 (map.pgm / terrain-support.bin)' },
    @{ Rel = 'third_party/mujoco-sdk';                   Required = $true;  Note = 'MuJoCo 4.0.1 C-API SDK (头文件 / mujoco.lib / mujoco.dll)' },
    @{ Rel = 'third_party/hwauto_buff2026';              Required = $true;  Note = '能量机关视觉推理模型 (buff.onnx)' }
)
if (-not $ExcludeSourceFbx) {
    $dirItems += @{ Rel = 'assets/vehicles/aim_sentry/model'; Required = $false; Note = 'AIM 哨兵原始分件 FBX 模型' }
}

$fileItems = @(
    @{ Rel = 'assets/vehicles/aim_sentry/ue_mesh_rig.json'; Required = $true;  Note = 'AIM 哨兵 UE 分件骨骼与挂点描述' },
    @{ Rel = 'artifacts/build/rmuc-rune-vision/rmsim_rune_vision.dll'; Required = $false; Note = '能量机关视觉原生桥接 DLL（可选预编译）' }
)

Write-Output '=== RMSim GitHub Release DevAssets Packager ==='
$totalBytes = [int64]0
$manifestEntries = @()

foreach ($item in $dirItems) {
    $src = Join-Path $root $item.Rel
    if (-not (Test-Path -LiteralPath $src -PathType Container)) {
        if ($item.Required) { throw "Missing required asset directory: $src" }
        Write-Warning "Optional directory not found, skipping: $($item.Rel)"
        continue
    }
    $files = @(Get-ChildItem -LiteralPath $src -Recurse -File -ErrorAction SilentlyContinue)
    $bytes = ($files | Measure-Object -Property Length -Sum).Sum
    if ($null -eq $bytes) { $bytes = 0 }
    $totalBytes += [int64]$bytes
    $mb = [math]::Round($bytes / 1MB, 2)
    Write-Output ("  [DIR ] {0,-62} {1,8:N2} MB  ({2} files)" -f $item.Rel, $mb, $files.Count)
    $manifestEntries += [pscustomobject]@{ kind = 'directory'; path = $item.Rel; files = $files.Count; bytes = [int64]$bytes; note = $item.Note }
}

foreach ($item in $fileItems) {
    $src = Join-Path $root $item.Rel
    if (-not (Test-Path -LiteralPath $src -PathType Leaf)) {
        if ($item.Required) { throw "Missing required asset file: $src" }
        Write-Warning "Optional file not found, skipping: $($item.Rel)"
        continue
    }
    $len = (Get-Item -LiteralPath $src).Length
    $totalBytes += [int64]$len
    $mb = [math]::Round($len / 1MB, 2)
    Write-Output ("  [FILE] {0,-62} {1,8:N2} MB" -f $item.Rel, $mb)
    $manifestEntries += [pscustomobject]@{ kind = 'file'; path = $item.Rel; files = 1; bytes = [int64]$len; note = $item.Note }
}

Write-Output ("Total uncompressed payload: {0:N2} MB" -f ($totalBytes / 1MB))
if ($DryRun) {
    Write-Output 'DryRun complete (no files copied or zipped).'
    exit 0
}

if (Test-Path -LiteralPath $stageDir) {
    Remove-Item -LiteralPath $stageDir -Recurse -Force
}
New-Item -ItemType Directory -Force -Path $stageDir | Out-Null

foreach ($item in $dirItems) {
    $src = Join-Path $root $item.Rel
    if (-not (Test-Path -LiteralPath $src -PathType Container)) { continue }
    $dst = Join-Path $stageDir $item.Rel
    New-Item -ItemType Directory -Force -Path $dst | Out-Null
    & robocopy $src $dst /E /NFL /NDL /NJH /NJS /NP /R:2 /W:1 | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "Robocopy failed ($LASTEXITCODE) for $($item.Rel)" }
}

foreach ($item in $fileItems) {
    $src = Join-Path $root $item.Rel
    if (-not (Test-Path -LiteralPath $src -PathType Leaf)) { continue }
    $dst = Join-Path $stageDir $item.Rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dst) | Out-Null
    Copy-Item -LiteralPath $src -Destination $dst -Force
}

# Scrub any machine-local checkout prefix (e.g. D:\simulator\) inside staged manifest.json so archive has zero absolute paths.
$stagedManifest = Join-Path $stageDir 'assets/vehicles/aim_sentry/mujoco/rmuc2027/manifest.json'
if (Test-Path -LiteralPath $stagedManifest -PathType Leaf) {
    $raw = Get-Content -LiteralPath $stagedManifest -Raw -Encoding UTF8
    $rootEscFwd = ($root.TrimEnd('\', '/').Replace('\', '/')) + '/'
    $rootEscBack = ($root.TrimEnd('\', '/').Replace('\', '\\')) + '\\'
    $cleaned = $raw.Replace($rootEscBack, '').Replace($rootEscFwd, '')
    # Make backend.json explicitly relative to manifest.json directory for direct portability.
    $cleaned = $cleaned.Replace('"assets/vehicles/aim_sentry/mujoco/backend.json"', '"../backend.json"')
    $cleaned = $cleaned.Replace('"assets\\vehicles\\aim_sentry\\mujoco\\backend.json"', '"../backend.json"')
    [IO.File]::WriteAllText($stagedManifest, $cleaned, [Text.UTF8Encoding]::new($false))
    Write-Output 'Sanitized repo-relative paths in staged manifest.json.'
}

$meta = [pscustomobject]@{
    schema_version = 1
    archive_name   = $ArchiveName
    created_utc    = [DateTime]::UtcNow.ToString('o')
    total_bytes    = $totalBytes
    entries        = $manifestEntries
}
$metaJson = $meta | ConvertTo-Json -Depth 5
[IO.File]::WriteAllText((Join-Path $stageDir 'dev-assets-manifest.json'), $metaJson, [Text.UTF8Encoding]::new($false))

if (Test-Path -LiteralPath $zipPath) {
    Remove-Item -LiteralPath $zipPath -Force
}
Write-Output "Compressing archive -> $zipPath ..."
Add-Type -AssemblyName System.IO.Compression.FileSystem
[IO.Compression.ZipFile]::CreateFromDirectory($stageDir, $zipPath, [IO.Compression.CompressionLevel]::Optimal, $false)

$zipBytes = (Get-Item -LiteralPath $zipPath).Length
$hash = (Get-FileHash -LiteralPath $zipPath -Algorithm SHA256).Hash.ToLowerInvariant()
$shaPath = "$zipPath.sha256"
[IO.File]::WriteAllText($shaPath, "$hash  $ArchiveName`n", [Text.UTF8Encoding]::new($false))

Remove-Item -LiteralPath $stageDir -Recurse -Force
Write-Output ("DONE: {0} ({1:N2} MB) | SHA256={2}" -f $zipPath, ($zipBytes / 1MB), $hash)
Write-Output "Upload $ArchiveName and $ArchiveName.sha256 to your GitHub Release!"
