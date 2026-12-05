param(
    [string]$GameRoot = 'F:\Hypergryph Launcher\games\Endfield Game',
    [string]$AssetsTool = '',
    [string]$AuditTool = '',
    [string]$OutputDirectory = '',
    [ValidateRange(1, 2)][int]$MaxProcesses = 2,
    [ValidateRange(30, 3600)][int]$TimeoutSeconds = 300,
    [string[]]$SceneIds = @(),
    [string[]]$PrioritySceneIds = @(),
    [switch]$MeasureMesh,
    [switch]$Resume
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
if (!$AssetsTool) { $AssetsTool = Join-Path $repo 'build\native-cpp327\bin\map_assets_tool.exe' }
if (!$OutputDirectory) { $OutputDirectory = Join-Path $repo 'build\capability-navigation-audit\current' }
$out = [IO.Path]::GetFullPath($OutputDirectory)
$null = New-Item -ItemType Directory -Force -Path $out
$null = New-Item -ItemType Directory -Force -Path (Join-Path $out 'results'), (Join-Path $out 'logs')
# Each run owns copies. Neither a build nor this audit locks the production binary.
$assetCopy = Join-Path $out 'map_assets_inventory.exe'
if (!$Resume -or !(Test-Path -LiteralPath $assetCopy)) { Copy-Item -LiteralPath $AssetsTool -Destination $assetCopy }
$worker = $assetCopy
$mode = 'baseline-metadata'
if ($MeasureMesh -and !$AuditTool) { throw '-MeasureMesh requires -AuditTool' }
if ($AuditTool) {
    $worker = Join-Path $out 'map_capability_audit.exe'
    if (!$Resume -or !(Test-Path -LiteralPath $worker)) { Copy-Item -LiteralPath $AuditTool -Destination $worker }
    $mode = 'capability-audit'
}
$scenesFile = Join-Path $out 'scenes.json'
if (!$Resume -or !(Test-Path -LiteralPath $scenesFile)) {
    & $assetCopy --scenes $GameRoot $scenesFile
    if ($LASTEXITCODE) { throw "Installed scene inventory failed: $LASTEXITCODE" }
}
if ($SceneIds.Count) {
    $installedScenes = Get-Content -LiteralPath $scenesFile -Raw -Encoding UTF8 | ConvertFrom-Json
    $selection = [ordered]@{}
    foreach ($id in $SceneIds) {
        if (!$installedScenes.PSObject.Properties[$id]) { throw "Requested scene is not in installed inventory: $id" }
        $selection[$id] = $installedScenes.$id
    }
    if (!$Resume) { Copy-Item -LiteralPath $scenesFile -Destination (Join-Path $out 'installed-scenes.json') }
    $selection | ConvertTo-Json | Set-Content -LiteralPath $scenesFile -Encoding UTF8
}
if ($AuditTool -and (!$Resume -or !(Test-Path -LiteralPath (Join-Path $out 'inventory.json')))) {
    & $worker --inventory $GameRoot (Join-Path $out 'inventory.json')
    if ($LASTEXITCODE) { throw "Interactive registry inventory failed: $LASTEXITCODE" }
}
$scenes = (Get-Content -LiteralPath $scenesFile -Raw -Encoding UTF8 | ConvertFrom-Json).PSObject.Properties.Name | Sort-Object
$priority = @($PrioritySceneIds | Select-Object -Unique)
foreach ($id in $priority) {
    if ($id -notin $scenes) { throw "Priority scene is not in the audit inventory: $id" }
}
$scenes = @($priority) + @($scenes | Where-Object { $_ -notin $priority })
$manifest = [ordered]@{
    schema = 1; mode = $mode; started_utc = [DateTime]::UtcNow.ToString('o'); game_root = $GameRoot
    expected_scenes = $scenes.Count; max_processes = $MaxProcesses; timeout_seconds = $TimeoutSeconds
    audit_scope = $(if ($SceneIds.Count) { 'selected-scenes' } else { 'all-installed-scenes' })
    measure_render_mesh = [bool]$MeasureMesh
    priority_scenes = $priority
    assets_sha256 = (Get-FileHash -LiteralPath $assetCopy -Algorithm SHA256).Hash
    worker_sha256 = (Get-FileHash -LiteralPath $worker -Algorithm SHA256).Hash
    source_commit = (& git -C $repo rev-parse HEAD 2>$null)
    runtime_state_policy = 'Static unknown stays unknown; no game process or offline server is started.'
}
$manifest | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $out 'run.json') -Encoding UTF8
$queue = [Collections.Generic.Queue[string]]::new()
foreach ($scene in $scenes) {
    if ($scene -notmatch '^[A-Za-z0-9_-]+$') { throw "Unsafe scene identifier: $scene" }
    if (!$Resume -or !(Test-Path -LiteralPath (Join-Path $out "results\$scene.run.json"))) { $queue.Enqueue($scene) }
}
$active = [Collections.Generic.List[object]]::new()
$completed = $scenes.Count - $queue.Count
try {
while ($queue.Count -or $active.Count) {
    foreach ($job in @($active.ToArray())) {
        $job.Process.Refresh()
        if (!$job.Process.HasExited) {
            $job.Peak = [Math]::Max($job.Peak, $job.Process.WorkingSet64)
            $job.PeakPrivate = [Math]::Max($job.PeakPrivate, $job.Process.PrivateMemorySize64)
            $job.PeakCommit = [Math]::Max($job.PeakCommit, $job.Process.PeakPagedMemorySize64)
        }
        $elapsed = ([DateTime]::UtcNow - $job.Start).TotalSeconds
        $timeout = !$job.Process.HasExited -and $elapsed -gt $TimeoutSeconds
        if ($timeout) { $job.Process.Kill(); $job.Process.WaitForExit() }
        if ($job.Process.HasExited) {
            $job.Process.WaitForExit()
            [ordered]@{
                scene_id = $job.Scene; exit_code = $job.Process.ExitCode; timed_out = $timeout
                elapsed_seconds = [Math]::Round($elapsed, 3); peak_working_set_bytes = $job.Peak
                sampled_peak_private_bytes = $job.PeakPrivate; peak_pagefile_bytes = $job.PeakCommit
                output_exists = (Test-Path -LiteralPath $job.Output); mode = $mode
            } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $out "results\$($job.Scene).run.json") -Encoding UTF8
            $null = $active.Remove($job); $completed++
            Write-Output ("{0}/{1} {2} exit={3} seconds={4:N1}" -f $completed, $scenes.Count, $job.Scene, $job.Process.ExitCode, $elapsed)
            $job.Process.Dispose()
        }
    }
    while ($queue.Count -and $active.Count -lt $MaxProcesses) {
        $working = ($active.ToArray() | ForEach-Object { $_.Process.WorkingSet64 } | Measure-Object -Sum).Sum
        if ($active.Count -and $working -gt 3GB) { break }
        $scene = $queue.Dequeue(); $output = Join-Path $out "results\$scene.json"
        $command = if ($MeasureMesh) { '--scene-payload' } else { '--scene' }
        $arguments = @($command, ('"{0}"' -f $GameRoot), $scene, ('"{0}"' -f $output))
        $process = Start-Process -FilePath $worker -ArgumentList $arguments -PassThru -WindowStyle Hidden `
            -RedirectStandardOutput (Join-Path $out "logs\$scene.stdout.txt") `
            -RedirectStandardError (Join-Path $out "logs\$scene.stderr.txt")
        $active.Add([pscustomobject]@{ Process = $process; Scene = $scene; Start = [DateTime]::UtcNow; Output = $output; Peak = 0L; PeakPrivate = 0L; PeakCommit = 0L })
    }
    if ($queue.Count -or $active.Count) { Start-Sleep -Milliseconds 250 }
}
} finally {
    # Only child processes started above are owned by this script.
    foreach ($job in @($active.ToArray())) {
        if (!$job.Process.HasExited) { $job.Process.Kill(); $job.Process.WaitForExit() }
        $job.Process.Dispose()
    }
}
$manifest.finished_utc = [DateTime]::UtcNow.ToString('o')
$manifest | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $out 'run.json') -Encoding UTF8
if ($AuditTool) {
    & $worker --summarize $out (Join-Path $out 'summary.json')
    if ($LASTEXITCODE) { throw "Audit aggregation failed: $LASTEXITCODE" }
}
Write-Output "Audit finished: $out"
