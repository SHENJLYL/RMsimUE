param(
    [string]$EngineRoot = '',
    [string]$Vehicle = 'assets/vehicles/aim_sentry',
    [string]$Map = 'assets/maps/rmuc2027',
    [string]$SpawnId = 'default',
    [string]$RobotId = '',
    [ValidateSet('mujoco', 'chaos')][string]$PhysicsBackend = 'mujoco',
    [double]$SimStepSeconds = 0.005,
    [ValidateScript({$_ -eq 0 -or ($_ -ge 10 -and $_ -le 144)})][double]$ViewportHz = 120,
    [ValidateRange(50, 100)][int]$RenderScale = 100,
    [switch]$NoLumen,
    [switch]$TrainingMode,
    [string]$MatchRoster = '',
    [switch]$MatchPreparation,
    [switch]$DartOnlyTest,
    [ValidateSet('', 'red', 'blue')][string]$CommanderSeat = '',
    [ValidateSet('red', 'blue', 'both')][string]$RosVehicleTeam,
    [switch]$AutoSentry,
    [string]$RuneVisionNativePrefix = '',
    [string]$NavigationSource = '',
    [switch]$RosBridge,
    [switch]$RosControl,
    [switch]$RosAimControl,
    [switch]$RosImu,
    [switch]$RosLidar,
    [switch]$GpuLidar,
    [switch]$CpuLidar,
    [ValidateRange(0.1, 1.0)][double]$LidarRayScale,
    [switch]$VerifyLidarQueries,
    [switch]$ProfileSensorTiming,
    [int]$RosPort = 9451,
    [int]$Domain = 71,
    [double]$CameraHz = 0,
    [int]$CameraWidth = 1280,
    [int]$CameraHeight = 720,
    [string]$InputEvidence = '',
    [string]$HudCapturePath = '',
    [switch]$RefereeProjectileTrace,
    [int]$RuneClientBridgePort = 0,
    [switch]$Offscreen,
    [switch]$NoBridgeNode,
    [switch]$WithRviz,
    [switch]$DryRun
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
. (Join-Path $PSScriptRoot 'Common.ps1')
. (Join-Path $PSScriptRoot 'SceneMap.ps1')
if (-not $EngineRoot) {
    $packagedCheck = Join-Path $root 'unreal/RMSim/Binaries/Win64/RMSim.exe'
    $uprojCheck = Join-Path $root 'unreal/RMSim/RMSim.uproject'
    if (-not ((Test-Path -LiteralPath $packagedCheck -PathType Leaf) -and -not (Test-Path -LiteralPath $uprojCheck -PathType Leaf))) {
        $EngineRoot = Resolve-UnrealEngineRoot
    }
}

function Resolve-RepoPath([string]$RawPath) {
    if ([IO.Path]::IsPathRooted($RawPath)) { return [IO.Path]::GetFullPath($RawPath) }
    return [IO.Path]::GetFullPath((Join-Path $root $RawPath))
}

$vehiclePath = Resolve-RepoPath $Vehicle
$mapPath = Resolve-RepoPath $Map
if (Test-Path -LiteralPath $mapPath -PathType Container) {
    $mapPath = Join-Path $mapPath 'map.json'
}
if (-not (Test-Path -LiteralPath $mapPath -PathType Leaf)) {
    throw "Map manifest not found: $mapPath"
}
$mapJson = Get-Content -LiteralPath $mapPath -Raw -Encoding UTF8 | ConvertFrom-Json
$mapId = [string]$mapJson.id
$mapKind = [string]$mapJson.kind

if ($RosVehicleTeam -and -not $MatchRoster) { throw 'RosVehicleTeam requires MatchRoster.' }
if ($MatchPreparation -and -not $MatchRoster) { throw 'MatchPreparation requires MatchRoster.' }
if ($AutoSentry -and (-not $RosVehicleTeam -or $NoBridgeNode)) {
    throw 'AutoSentry requires a match ROS vehicle and the standalone bridge node.'
}
$rosSpawn = ''
$rosSeats = @()
$manualAimSeat = $null
if ($MatchRoster) {
    $MatchRoster = Resolve-RepoPath $MatchRoster
    if (-not (Test-Path -LiteralPath $MatchRoster -PathType Leaf)) { throw "Missing match roster: $MatchRoster" }
    if ($mapId -cne 'rmuc2027' -or $mapKind -cne 'rm_mesh_map' -or $TrainingMode) {
        throw 'MatchRoster requires the RMUC 2027 mesh map in match mode.'
    }
    if ($RosVehicleTeam) {
        $RosVehicleTeam = $RosVehicleTeam.ToLowerInvariant()
        $teamList = @(if ($RosVehicleTeam -eq 'both') { 'red'; 'blue' } else { $RosVehicleTeam })
        for ($i = 0; $i -lt $teamList.Count; $i++) {
            $t = $teamList[$i]
            $spawns = @($mapJson.spawns | Where-Object {
                $_.team -ceq $t -and (-not $_.PSObject.Properties['robot_number'] -or $_.robot_number -eq 7)
            })
            if ($spawns.Count -ne 1) { throw "Expected one S7 match spawn for the $t ROS vehicle." }
            $rosSeats += [pscustomobject]@{
                Team = $t
                Spawn = [string]$spawns[0].id
                Port = ($RosPort + $i)
                Domain = ($Domain + $i)
                ManualAim = $false
            }
        }
        $rosSpawn = $rosSeats[0].Spawn
        $RosBridge = $RosControl = $RosAimControl = $RosImu = $RosLidar = $true
        if ($CameraHz -eq 0) { $CameraHz = 15 }
        if ($AutoSentry -and $NavigationSource) {
            $NavigationSource = Resolve-RepoPath $NavigationSource
            if (-not (Test-Path -LiteralPath $NavigationSource -PathType Leaf)) {
                throw "External sentry_ws nav2_params.yaml not found: $NavigationSource"
            }
        }
    } elseif ($RosBridge -or $RosControl -or $RosAimControl -or $RosImu -or $RosLidar) {
        throw 'Match ROS flags require RosVehicleTeam.'
    }
    if (-not $CommanderSeat) {
        $roster = Get-Content -Raw -LiteralPath $MatchRoster -Encoding UTF8 | ConvertFrom-Json
        $primaryTeam = [string]$roster.primary_team
        $primaryIndex = if ($roster.PSObject.Properties['primary_index']) { [int]$roster.primary_index } else { 0 }
        $primarySeats = @($roster.$primaryTeam)
        if ($primaryIndex -ge 0 -and $primaryIndex -lt $primarySeats.Count -and
            $primarySeats[$primaryIndex].control -ceq 'manual') {
            $manualPort = $RosPort + $rosSeats.Count
            if ($manualPort -gt 65535) { $manualPort = $RosPort - 1 }
            $manualDomain = $Domain + $rosSeats.Count
            if ($manualDomain -gt 232) { $manualDomain = $Domain - 1 }
            if ($manualPort -lt 1024 -or $manualPort -gt 65535 -or $manualDomain -lt 0 -or $manualDomain -gt 232) {
                throw 'Manual match camera requires a valid local ROS port and domain.'
            }
            $manualAimSeat = [pscustomobject]@{
                Team = "manual-$primaryTeam"
                Spawn = $SpawnId
                Port = $manualPort
                Domain = $manualDomain
                ManualAim = $true
            }
        }
    }
}

$isMeshRig = $false
$vehicleInputFile = ''
$vehicleId = ''
if (Test-Path -LiteralPath $vehiclePath -PathType Container) {
    $meshRigCandidate = Join-Path $vehiclePath 'ue_mesh_rig.json'
    $canonicalCandidate = Join-Path $vehiclePath 'vehicle.canonical.json'
    $manifestCandidate = Join-Path $vehiclePath 'vehicle.json'
    if (Test-Path -LiteralPath $meshRigCandidate -PathType Leaf) {
        $isMeshRig = $true
        $vehicleInputFile = $meshRigCandidate
    } elseif (Test-Path -LiteralPath $canonicalCandidate -PathType Leaf) {
        $vehicleInputFile = $canonicalCandidate
    } elseif (Test-Path -LiteralPath $manifestCandidate -PathType Leaf) {
        $vehicleInputFile = $manifestCandidate
    } else {
        throw "No ue_mesh_rig.json, vehicle.canonical.json, or vehicle.json found in: $vehiclePath"
    }
} else {
    if (-not (Test-Path -LiteralPath $vehiclePath -PathType Leaf)) {
        throw "Vehicle path not found: $vehiclePath"
    }
    $vehicleInputFile = $vehiclePath
    if ($vehicleInputFile -like '*ue_mesh_rig.json') {
        $isMeshRig = $true
    }
}

$pyPortable = Join-Path $root 'runtime/ros2_env/python.exe'
$pyVenv = Join-Path $root 'artifacts/environments/mujoco-4.0.1/Scripts/python.exe'
if (Test-Path -LiteralPath $pyPortable -PathType Leaf) {
    $pyVenv = $pyPortable
} elseif (-not (Test-Path -LiteralPath $pyVenv -PathType Leaf)) {
    $pyVenv = (Get-Command python -ErrorAction Stop).Source
}

# If a vehicle.json (manifest) was passed instead of vehicle.canonical.json, export canonical JSON first.
if (-not $isMeshRig -and (Split-Path -Leaf $vehicleInputFile) -eq 'vehicle.json') {
    $vehicleDir = Split-Path -Parent $vehicleInputFile
    $exportedCanonical = Join-Path $root ('artifacts/vehicles/canonical/' + (Split-Path -Leaf $vehicleDir) + '/vehicle.canonical.json')
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $exportedCanonical) | Out-Null
    $env:PYTHONPATH = Join-Path $root 'src'
    & $pyVenv -m rm_vehicle_tools export $vehicleInputFile --output $exportedCanonical
    if ($LASTEXITCODE -ne 0) { throw "Failed to export canonical vehicle JSON from $vehicleInputFile" }
    $vehicleInputFile = $exportedCanonical
}

$vehicleJson = Get-Content -LiteralPath $vehicleInputFile -Raw -Encoding UTF8 | ConvertFrom-Json
$vehicleId = [string]$vehicleJson.id
if ($MatchRoster -and (-not $isMeshRig -or $PhysicsBackend -ne 'mujoco')) {
    throw 'Match mode requires a MuJoCo-backed mesh-rig vehicle package (ue_mesh_rig.json).'
}
if (-not $RobotId) { $RobotId = $vehicleId }
if ($RobotId -cnotmatch '^[A-Za-z][A-Za-z0-9_]{0,63}$') { throw "Invalid robot id: $RobotId" }

$mujocoModel = ''
if ($mapKind -eq 'rm_scene_map') {
    $PhysicsBackend = 'chaos'
} elseif ($PhysicsBackend -eq 'mujoco') {
    if ($isMeshRig) {
        $mujocoModel = Join-Path (Split-Path -Parent $vehicleInputFile) ("mujoco/$mapId/manifest.json")
        if (-not (Test-Path -LiteralPath $mujocoModel -PathType Leaf)) {
            if ($MatchRoster) { throw "Match mode requires the prepared MuJoCo model: $mujocoModel" }
            Write-Output "No prebuilt MuJoCo model for mesh-rig '$vehicleId' on map '$mapId'; automatically falling back to Chaos physics backend."
            $PhysicsBackend = 'chaos'
            $mujocoModel = ''
        }
    } else {
        $safeSpawn = $SpawnId -replace '[^A-Za-z0-9_-]', '_'
        $composedDir = Join-Path $root ("artifacts/mujoco/composed/${vehicleId}__${mapId}__${safeSpawn}")
        Write-Output "Composing decoupled MuJoCo scene: vehicle=$vehicleId map=$mapId spawn=$SpawnId"
        & $pyVenv (Join-Path $root 'tools/mujoco/compose_scene.py') `
            --repo $root `
            --vehicle $vehicleInputFile `
            --map $mapPath `
            --spawn $SpawnId `
            --output $composedDir `
            --overwrite
        if ($LASTEXITCODE -ne 0) { throw "Failed to compose decoupled MuJoCo scene for $vehicleId on $mapId" }
        $mujocoModel = Join-Path $composedDir 'manifest.json'
    }
}

$packagedExe = Join-Path $root 'unreal/RMSim/Binaries/Win64/RMSim.exe'
$devUproject = Join-Path $root 'unreal/RMSim/RMSim.uproject'
$isPackaged = (Test-Path -LiteralPath $packagedExe -PathType Leaf) -and -not (Test-Path -LiteralPath $devUproject -PathType Leaf)
if ($isPackaged) {
    $ueExecutable = $packagedExe
    $projectRef = Join-Path $root 'unreal/RMSim/RMSim.uproject'
    $mapLaunch = Get-RMSimMapLaunch -MapFile $mapPath -Project $projectRef -SpawnId $SpawnId
    $ueArgs = @(
        $mapLaunch.WorldUrl,
        '-nosplash'
    )
} else {
    $ue = Get-UnrealTools -EngineRoot $EngineRoot
    $ueExecutable = $ue.Editor
    $projectRef = $ue.Project
    $mapLaunch = Get-RMSimMapLaunch -MapFile $mapPath -Project $projectRef -SpawnId $SpawnId
    $ueArgs = @(
        (Quote-UnrealArgument $ue.Project),
        $mapLaunch.WorldUrl,
        '-game',
        '-nosplash'
    )
}
if ($Offscreen) {
    $ueArgs += @('-RenderOffScreen', '-NoSound', '-ResX=640', '-ResY=480')
} else {
    $ueArgs += @('-windowed', '-ResX=1600', '-ResY=900')
}
if ($isMeshRig) {
    $ueArgs += "-MeshRigFile=$vehicleInputFile"
} else {
    $ueArgs += "-VehicleFile=$vehicleInputFile"
}
$ueArgs += "-MapFile=$($mapLaunch.MapFile)"
$ueArgs += "-SpawnId=$SpawnId"
if ($DartOnlyTest) { $ueArgs += '-DartOnlyTest' }
if ($CommanderSeat) { $ueArgs += "-CommanderSeat=$CommanderSeat" }
$ueArgs += '-ContactPhysics'
$ueArgs += "-PhysicsBackend=$PhysicsBackend"
if ($mujocoModel) {
    $ueArgs += "-MujocoModel=$mujocoModel"
}
if ($SimStepSeconds -gt 0) {
    $ueArgs += ('-SimStepSeconds=' + $SimStepSeconds.ToString([Globalization.CultureInfo]::InvariantCulture))
}
$ueArgs += '-SimRealTimePace'
if ($ViewportHz -gt 0) {
    $ueArgs += ('-RMSimViewportHz=' + $ViewportHz.ToString([Globalization.CultureInfo]::InvariantCulture))
}
$execCmds = @("r.ScreenPercentage $RenderScale")
if ($NoLumen) {
    $execCmds += @(
        'r.DynamicGlobalIlluminationMethod 0',
        'r.ReflectionMethod 0',
        'r.Lumen.DiffuseIndirect.Allow 0',
        'r.Lumen.Reflections.Allow 0',
        'r.AntiAliasingMethod 4',
        'r.Shadow.MaxResolution 1024',
        'r.AmbientOcclusionLevels 0',
        'r.SSR.Quality 0',
        'r.BloomQuality 1'
    )
}
if ($execCmds.Count -gt 0) {
    $ueArgs += ('-ExecCmds=' + (Quote-UnrealArgument ($execCmds -join ', ')))
}
$ueArgs += @(Get-RMSimArenaRenderArguments -MapFile $mapLaunch.MapFile -Project $projectRef)
if ($TrainingMode) { $ueArgs += '-TrainingMode' }
if ($GpuLidar -and $CpuLidar) { throw 'GpuLidar and CpuLidar cannot be combined.' }
if ($GpuLidar) { $ueArgs += '-GpuLidar' }
if ($CpuLidar) { $ueArgs += '-CpuLidar' }
if ($PSBoundParameters.ContainsKey('LidarRayScale')) {
    $ueArgs += ('-LidarRayScale=' + $LidarRayScale.ToString([Globalization.CultureInfo]::InvariantCulture))
}
if ($VerifyLidarQueries) { $ueArgs += '-VerifyLidarQueries' }
if ($ProfileSensorTiming) { $ueArgs += '-ProfileSensorTiming' }
if ($MatchRoster) { $ueArgs += ('-MatchRoster=' + (Quote-UnrealArgument $MatchRoster)) }
if ($MatchPreparation) { $ueArgs += '-RefereePreparationSeconds=180' }
$navigationFollowProfile = ''
if ($AutoSentry) {
    $navigationFollowProfile = Join-Path (Split-Path -Parent $vehicleInputFile) 'navigation-follow.json'
    if (-not (Test-Path -LiteralPath $navigationFollowProfile -PathType Leaf)) {
        throw "Missing match navigation follow profile: $navigationFollowProfile"
    }
    $ueArgs += '-RmsimMatchAutonomy'
}
if ($AutoSentry -or $RuneVisionNativePrefix) {
    $horizontalFov = [double]$vehicleJson.camera.parameters.horizontal_fov_rad * 180.0 / [Math]::PI
    if ([double]::IsNaN($horizontalFov) -or $horizontalFov -lt 5 -or $horizontalFov -gt 150) {
        throw 'Invalid match camera horizontal field of view.'
    }
    $ueArgs += ('-RosCameraHFov=' + $horizontalFov.ToString([Globalization.CultureInfo]::InvariantCulture))
}
if ($RosVehicleTeam) { $ueArgs += "-RosVehicleTeam=$RosVehicleTeam" }
if ($manualAimSeat) {
    $ueArgs += "-ManualAimPort=$($manualAimSeat.Port)"
    if (-not ($RosBridge -or $RosControl)) { $ueArgs += "-RosRobotId=$RobotId" }
}
if ($RuneVisionNativePrefix) {
    if (-not $RosVehicleTeam -or -not $RosAimControl) {
        throw 'RuneVisionNativePrefix requires a rendered RMUC match ROS seat.'
    }
    $runeProfile = Get-Content -Raw -LiteralPath (Join-Path (Split-Path -Parent $vehicleInputFile) 'rune-vision.json') | ConvertFrom-Json
    $runeRoot = Join-Path $root 'third_party/hwauto_buff2026'
    $runeDll = Join-Path $root 'artifacts/build/rmuc-rune-vision/rmsim_rune_vision.dll'
    $runeModel = Join-Path $runeRoot $runeProfile.model
    $runeTracker = Join-Path $runeRoot $runeProfile.tracker
    if ($runeProfile.PSObject.Properties['tracker_override'] -and $runeProfile.tracker_override) {
        $overrideTracker = Join-Path (Split-Path -Parent $vehicleInputFile) $runeProfile.tracker_override
        if (Test-Path -LiteralPath $overrideTracker -PathType Leaf) { $runeTracker = $overrideTracker }
    }
    $runeSdkBin = Join-Path (Resolve-RepoPath $RuneVisionNativePrefix) 'bin'
    foreach ($file in @($runeDll, $runeModel, $runeTracker)) {
        if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { throw "Missing rune vision file $file. Run Prepare.ps1." }
    }
    if (-not (Test-Path -LiteralPath $runeSdkBin -PathType Container)) { throw "Missing rune vision SDK runtime $runeSdkBin." }
    if ((Get-FileHash -LiteralPath $runeModel).Hash.ToLowerInvariant() -cne $runeProfile.model_sha256) {
        throw 'Unexpected rune model SHA-256.'
    }
    $ueArgs += @(('-RuneVisionLibrary=' + (Quote-UnrealArgument $runeDll)),
        ('-RuneVisionModel=' + (Quote-UnrealArgument $runeModel)),
        ('-RuneVisionTracker=' + (Quote-UnrealArgument $runeTracker)),
        ('-RuneVisionRuntime=' + (Quote-UnrealArgument $runeSdkBin)))
}

$enableRos = $RosBridge -or $RosControl
if ($enableRos) {
    $ueArgs += '-RosBridge'
    if ($RosControl) {
        $ueArgs += '-RosControl'
        if (-not $MatchRoster) {
            $ueArgs += @('-RosOperatorGyroControl', '-RosOperatorGyroStart', '-RosOperatorGyroStartRate=5.0')
        } elseif ($AutoSentry) {
            $ueArgs += @('-RosOperatorGyroStart', '-RosOperatorGyroStartRate=5.0')
        }
    }
    if ($RosAimControl) { $ueArgs += '-RosAimControl' }
    $vehiclePackage = if (Test-Path -LiteralPath $vehiclePath -PathType Container) { $vehiclePath } else { Split-Path -Parent $vehiclePath }
    if ($RosImu) {
        $mid360Imu = Join-Path (Split-Path -Parent $vehicleInputFile) 'sensors/mid360-imu.json'
        $imu = if ($isMeshRig -and (Test-Path -LiteralPath $mid360Imu -PathType Leaf)) { $mid360Imu } else { Join-Path $vehiclePackage 'sensors/imu.json' }
        if (Test-Path -LiteralPath $imu -PathType Leaf) {
            $ueArgs += @('-RosImu', ('-ImuProfile=' + (Quote-UnrealArgument $imu)))
        } else {
            if ($MatchRoster) { throw "Match ROS IMU requires the runtime profile: $imu" }
            Write-Warning "ROS IMU unavailable for '$vehicleId': missing runtime profile $imu. Continuing with the other ROS interfaces."
        }
    }
    if ($RosLidar) {
        $mid360Lidar = Join-Path (Split-Path -Parent $vehicleInputFile) 'sensors/mid360.json'
        $lidar = if ($isMeshRig -and (Test-Path -LiteralPath $mid360Lidar -PathType Leaf)) { $mid360Lidar } else { Join-Path $vehiclePackage 'sensors/lidar.json' }
        if (Test-Path -LiteralPath $lidar -PathType Leaf) {
            $ueArgs += @('-RosLidar', ('-LidarProfile=' + (Quote-UnrealArgument $lidar)))
        } else {
            if ($MatchRoster) { throw "Match ROS LiDAR requires the runtime profile: $lidar" }
            Write-Warning "ROS LiDAR unavailable for '$vehicleId': missing runtime profile $lidar. Continuing with the other ROS interfaces."
        }
    }
    $ueArgs += "-RosPort=$RosPort"
    $ueArgs += "-RosRobotId=$RobotId"
    $ueArgs += "-RosCameraWidth=$CameraWidth"
    $ueArgs += "-RosCameraHeight=$CameraHeight"
    $ueArgs += ('-RosCameraHz=' + $CameraHz.ToString([Globalization.CultureInfo]::InvariantCulture))
}
if ($InputEvidence) { $ueArgs += ('-InputEvidence=' + (Quote-UnrealArgument (Resolve-RepoPath $InputEvidence))) }
if ($HudCapturePath) { $ueArgs += ('-HudCapturePath=' + (Quote-UnrealArgument (Resolve-RepoPath $HudCapturePath))) }
if ($RefereeProjectileTrace) { $ueArgs += '-RefereeProjectileTrace' }
if ($RuneClientBridgePort) {
    if ($mapId -cne 'rmuc2027' -or $TrainingMode -or $RuneClientBridgePort -lt 1024 -or $RuneClientBridgePort -gt 65535) {
        throw 'RuneClientBridgePort requires a valid local port and the RMUC 2027 competition.'
    }
    if (-not $DryRun -and (-not $env:RMSIM_RUNE_BRIDGE_TOKEN -or $env:RMSIM_RUNE_BRIDGE_TOKEN.Length -lt 16)) {
        throw 'Set the private RMSIM_RUNE_BRIDGE_TOKEN before opening the rune client gateway.'
    }
    $ueArgs += "-RuneClientBridgePort=$RuneClientBridgePort"
}
foreach ($extra in $mapLaunch.RuntimeArguments) {
    $ueArgs += $extra
}

Write-Output "=== RMSim Pure Simulator Launch ==="
Write-Output "Vehicle  : $vehicleId ($vehicleInputFile)"
Write-Output "Map      : $mapId ($mapKind, spawn=$SpawnId)"
Write-Output "Physics  : $PhysicsBackend $(if($mujocoModel){"[$mujocoModel]"})"
if ($MatchRoster) {
    Write-Output "Roster   : $MatchRoster"
    if ($RosVehicleTeam) { Write-Output "ROS seat : $RosVehicleTeam (spawn=$rosSpawn, auto_sentry=$([bool]$AutoSentry))" }
}
if ($enableRos) {
    Write-Output "ROS2 API : robot_id=$RobotId port=$RosPort domain=$Domain control=$([bool]$RosControl)"
    Write-Output "Topics   : /clock, /$RobotId/cmd_vel, /$RobotId/camera/image_raw, /$RobotId/gimbal/joint_states, /tf"
}

if ($DryRun) {
    Write-Output ('UE Command: ' + $ueExecutable + ' ' + ($ueArgs -join ' '))
    exit 0
}

function Test-LaunchLog([string]$Path, [string]$Pattern) {
    return (Test-Path -LiteralPath $Path -PathType Leaf) -and
        (Select-String -LiteralPath $Path -Quiet -Pattern $Pattern -ErrorAction SilentlyContinue)
}

$bridgeProcs = @()
$sentryProcs = @()
$manualVisionProc = $null
$ueLogDir = Join-Path $root ('artifacts/unreal/pure-simulator/' + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $ueLogDir -Force | Out-Null
$ueLogPath = Join-Path $ueLogDir 'ue.log'
$ueArgs += ('-AbsLog=' + (Quote-UnrealArgument $ueLogPath))
try {
    $windowStyle = if ($Offscreen) { 'Hidden' } else { 'Normal' }
    $ueProc = Start-Process -FilePath $ueExecutable -ArgumentList $ueArgs -WindowStyle $windowStyle -PassThru
    Write-Output "Started UE5 Simulator (PID $($ueProc.Id))"
    Write-Output "UE logs: $ueLogPath"

    $activeSeats = @($rosSeats)
    if ($manualAimSeat) { $activeSeats += $manualAimSeat }
    if ($activeSeats.Count -eq 0 -and $enableRos) {
        $activeSeats = @([pscustomobject]@{ Team = 'default'; Spawn = $SpawnId; Port = $RosPort; Domain = $Domain; ManualAim = $false })
    }
    $ueRosReady = $false
    if ($activeSeats.Count -gt 0 -and -not $NoBridgeNode) {
        $ueRosReady = -not $MatchRoster
        if ($MatchRoster) {
            $portList = ($activeSeats | ForEach-Object { $_.Port }) -join ', '
            Write-Output "Waiting for match UE5 ROS bridge(s) on port(s) $portList..."
            $deadline = [DateTime]::UtcNow.AddSeconds(120)
            while (-not $ueProc.HasExited -and [DateTime]::UtcNow -lt $deadline) {
                $allReady = $true
                foreach ($seat in $activeSeats) {
                    if (-not (Test-LaunchLog $ueLogPath ('ROS_BRIDGE_READY loopback=[^ ]+:' + $seat.Port + ' '))) {
                        $allReady = $false
                        break
                    }
                }
                if ($allReady) {
                    $ueRosReady = $true
                    break
                }
                [void]$ueProc.WaitForExit(500)
            }
            if (-not $ueRosReady -and -not $ueProc.HasExited) {
                Write-Warning "Timed out waiting for the match ROS bridge(s). See $ueLogPath"
            }
        }
    }

    if ($ueRosReady -and -not $ueProc.HasExited) {
        $seatStates = @()
        foreach ($seat in $activeSeats) {
            $suffix = if ($activeSeats.Count -gt 1) { '-' + $seat.Team } else { '' }
            $bridgeLogDir = Join-Path $root ('artifacts/ros2/simulator-bridge-' + $ueProc.Id + $suffix)
            New-Item -ItemType Directory -Force -Path $bridgeLogDir | Out-Null
            $bridgeOut = Join-Path $bridgeLogDir 'stdout.log'
            $bridgeErr = Join-Path $bridgeLogDir 'stderr.log'
            $bridgeArgs = @('-NoProfile','-File',(Quote-UnrealArgument (Join-Path $root 'tools/environment/Start-RosBridge.ps1')),
                '-RobotId',$RobotId,'-Domain',$seat.Domain,'-Port',$seat.Port)
            if ($seat.ManualAim) {
                $bridgeArgs += '-AimControl'
            } else {
                if ($ueArgs -contains '-RosLidar') { $bridgeArgs += '-Lidar' }
                if ($RosAimControl) { $bridgeArgs += '-AimControl' }
                if ($navigationFollowProfile) { $bridgeArgs += @('-NavigationFollowProfile',(Quote-UnrealArgument $navigationFollowProfile)) }
            }
            $bProc = Start-Process -FilePath 'powershell.exe' -ArgumentList $bridgeArgs -WindowStyle Hidden -PassThru `
                -RedirectStandardOutput $bridgeOut -RedirectStandardError $bridgeErr
            $bridgeProcs += $bProc
            $seatStates += [pscustomobject]@{
                Seat = $seat
                BridgeProc = $bProc
                BridgeOut = $bridgeOut
                BridgeErr = $bridgeErr
                BridgeLogDir = $bridgeLogDir
                AttachPending = [bool]$AutoSentry -and -not $seat.ManualAim
                SentryProc = $null
            }
            Write-Output "Started standalone rmsim_bridge ROS 2 node (PID $($bProc.Id)) for $($seat.Team) robot_id=$RobotId on port=$($seat.Port) domain=$($seat.Domain)"
            Write-Output "Bridge logs: $bridgeLogDir"
            if ($seat.ManualAim) {
                $visionArgs = @('-NoProfile', '-File', (Quote-UnrealArgument (Join-Path $root 'tools/environment/Start-VisionAutoAim.ps1')),
                    '-ManualMatch', '-RobotId', $RobotId, '-Domain', $seat.Domain)
                $manualVisionProc = Start-Process -FilePath 'powershell.exe' -ArgumentList $visionArgs -WindowStyle Hidden -PassThru `
                    -RedirectStandardOutput (Join-Path $bridgeLogDir 'vision.stdout.log') `
                    -RedirectStandardError (Join-Path $bridgeLogDir 'vision.stderr.log')
            }
        }

        $deadline = [DateTime]::UtcNow.AddSeconds(90)
        while (-not $ueProc.WaitForExit(500)) {
            $anyBridgeAlive = $false
            foreach ($st in $seatStates) {
                if (-not $st.BridgeProc.HasExited) {
                    $anyBridgeAlive = $true
                } else {
                    if ($st.AttachPending) {
                        $st.AttachPending = $false
                        Write-Warning "ROS 2 bridge for $($st.Seat.Team) exited (code=$($st.BridgeProc.ExitCode)). See $($st.BridgeLogDir)"
                    }
                    continue
                }
                if ($st.AttachPending) {
                    $readyPattern = 'RMSim bridge listening to local simulator state; waiting for TCP 127\.0\.0\.1:' + $st.Seat.Port + '$'
                    if ((Test-LaunchLog $st.BridgeErr $readyPattern) -or (Test-LaunchLog $st.BridgeOut $readyPattern)) {
                        $st.AttachPending = $false
                        $tag = if ($seatStates.Count -gt 1) { "sentry-$($st.Seat.Team)" } else { 'sentry' }
                        $sentryArgs = @('-NoProfile','-File',(Quote-UnrealArgument (Join-Path $root 'tools/environment/Start-ExternalSentry.ps1')),
                            '-RobotId',$RobotId,'-Domain',$st.Seat.Domain,'-MapFile',(Quote-UnrealArgument $mapLaunch.MapFile),'-SpawnId',$st.Seat.Spawn,
                            '-MatchAutonomy')
                        if (-not $WithRviz) { $sentryArgs += '-NoRviz' }
                        if ($NavigationSource) { $sentryArgs += @('-NavigationSource',(Quote-UnrealArgument $NavigationSource)) }
                        $sProc = Start-Process -FilePath 'powershell.exe' -ArgumentList $sentryArgs -WindowStyle Hidden -PassThru `
                            -RedirectStandardOutput (Join-Path $ueLogDir "$tag.stdout.log") -RedirectStandardError (Join-Path $ueLogDir "$tag.stderr.log")
                        $st.SentryProc = $sProc
                        $sentryProcs += $sProc
                        Write-Output "Started sentry_ws localization and navigation (PID $($sProc.Id)) for $($st.Seat.Team) at spawn=$($st.Seat.Spawn) domain=$($st.Seat.Domain). Logs: $ueLogDir"
                    } elseif ([DateTime]::UtcNow -ge $deadline) {
                        $st.AttachPending = $false
                        Write-Warning "Timed out waiting for the ROS 2 bridge node ($($st.Seat.Team)). See $($st.BridgeLogDir)"
                    }
                }
                if ($st.SentryProc -and $st.SentryProc.HasExited) {
                    Write-Warning "The sentry_ws connector for $($st.Seat.Team) exited (code=$($st.SentryProc.ExitCode)). See $ueLogDir"
                    $st.SentryProc = $null
                }
            }
            if (-not $anyBridgeAlive) { break }
        }
    }

    $ueProc.WaitForExit()
    if (Test-Path -LiteralPath $ueLogPath -PathType Leaf) {
        $failure = Select-String -LiteralPath $ueLogPath -Pattern 'LogRMSim: Error: IMPORT_LAB_FAILED (.+)' | Select-Object -Last 1
        if ($failure) {
            [Console]::Error.WriteLine('UE5 initialization failed: ' + $failure.Matches[0].Groups[1].Value)
            exit 2
        }
    }
    exit $ueProc.ExitCode
} finally {
    if ($manualVisionProc -and -not $manualVisionProc.HasExited) {
        & taskkill.exe /PID $manualVisionProc.Id /T /F | Out-Null
    }
    foreach ($sProc in $sentryProcs) {
        if ($sProc -and -not $sProc.HasExited) {
            Write-Output "Stopping sentry_ws (PID $($sProc.Id))..."
            & taskkill.exe /PID $sProc.Id /T /F | Out-Null
        }
    }
    foreach ($bProc in $bridgeProcs) {
        if ($bProc -and -not $bProc.HasExited) {
            Write-Output "Stopping rmsim_bridge (PID $($bProc.Id))..."
            & taskkill.exe /PID $bProc.Id /T /F | Out-Null
        }
    }
}
