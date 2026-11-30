param([Parameter(Mandatory)][string]$NativePrefix)
$ErrorActionPreference = 'Stop'
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../../..'))
$profile = Get-Content (Join-Path $root 'assets/vehicles/aim_sentry/rune-vision.json') -Raw | ConvertFrom-Json
$upstream = Join-Path $root 'third_party/hwauto_buff2026'
$build = Join-Path $root 'artifacts/build/rmuc-rune-vision'

function Invoke-Checked([string]$Tool, [string[]]$Arguments) {
    & $Tool @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Tool failed ($LASTEXITCODE)" }
}

if (-not (Test-Path -LiteralPath $upstream)) {
    Invoke-Checked git @('clone', '--filter=blob:none', '--no-checkout', $profile.upstream, $upstream)
    $patterns = @('/LICENSE','/THIRD_PARTY_NOTICES.md','/README.md','/include/','/src/','/config/')
    $patterns | git -C $upstream sparse-checkout set --no-cone --stdin
    if ($LASTEXITCODE -ne 0) { throw 'Could not read upstream source layout.' }
    Invoke-Checked git @('-C',$upstream,'checkout','--detach',$profile.revision)
}
$revision = (git -C $upstream rev-parse HEAD).Trim()
if ($LASTEXITCODE -ne 0 -or $revision -cne $profile.revision) { throw 'Unexpected upstream revision.' }
$model = Join-Path $upstream $profile.model
if (-not (Test-Path -LiteralPath $model)) {
    Invoke-Checked curl.exe @('-fLsS','--max-time','180','-o',"$model.partial","https://raw.githubusercontent.com/IC-Alan/HWauto_buff2026/$revision/$($profile.model)")
    if ((Get-FileHash -LiteralPath "$model.partial").Hash.ToLowerInvariant() -cne $profile.model_sha256) { throw 'Upstream model digest mismatch.' }
    Move-Item -LiteralPath "$model.partial" -Destination $model
}
if ((Get-FileHash -LiteralPath $model).Hash.ToLowerInvariant() -cne $profile.model_sha256) { throw 'Upstream model digest mismatch.' }

# The SDK is read-only. Configure and build against the current x64 Visual Studio environment.
$vswhere = Join-Path "${env:ProgramFiles(x86)}" 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Visual Studio x64 C++ tools are required.' }
$vcvars = Join-Path $vs 'VC/Auxiliary/Build/vcvars64.bat'
cmd /c "`"$vcvars`" >nul && set" | ForEach-Object {
    if ($_ -match '^([^=]+)=(.*)$') { [Environment]::SetEnvironmentVariable($matches[1], $matches[2], 'Process') }
}
$cmake = Join-Path $NativePrefix 'bin/cmake.exe'
Invoke-Checked $cmake @('-S',$PSScriptRoot,'-B',$build,'-G','Ninja',"-DCMAKE_MAKE_PROGRAM=$NativePrefix/bin/ninja.exe",
    "-DCMAKE_PREFIX_PATH=$NativePrefix",'-DCMAKE_TRY_COMPILE_CONFIGURATION=Release','-DCMAKE_BUILD_TYPE=Release')
Invoke-Checked $cmake @('--build',$build,'--parallel','3')
