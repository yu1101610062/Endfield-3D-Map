param([string]$OutputDir = (Join-Path $PSScriptRoot '../build/map-reader'))
$ErrorActionPreference = 'Stop'
$project = Join-Path $PSScriptRoot 'Reader.csproj'
$publish = Join-Path $PSScriptRoot 'obj/map-aot'
$output = [IO.Path]::GetFullPath($OutputDir)
Push-Location -LiteralPath $PSScriptRoot
try {
    & dotnet publish $project -c Release -o $publish --nologo
    if ($LASTEXITCODE -ne 0) { throw "Map reader publish failed ($LASTEXITCODE)" }
    $packageRoot = & dotnet msbuild $project -nologo -getProperty:NuGetPackageRoot
    if ($LASTEXITCODE -ne 0) { throw 'Could not locate the restored .NET runtime license.' }
    $version = & dotnet msbuild $project -nologo -getProperty:RuntimeFrameworkVersion
    if ($LASTEXITCODE -ne 0) { throw 'Could not determine the .NET runtime version.' }
    $runtimePackage = Join-Path $packageRoot.Trim() "microsoft.netcore.app.runtime.win-x64/$($version.Trim())"
    $files = [ordered]@{
        'Reader.exe' = (Join-Path $publish 'Reader.exe')
        'EndfieldStudio-LICENSE.txt' = (Join-Path $PSScriptRoot '../third_party/EndfieldStudio/LICENSE')
        'dotnet-LICENSE.txt' = (Join-Path $runtimePackage 'LICENSE.TXT')
        'dotnet-THIRD-PARTY-NOTICES.txt' = (Join-Path $runtimePackage 'THIRD-PARTY-NOTICES.TXT')
        'NOTICE.txt' = (Join-Path $PSScriptRoot 'NOTICE.txt')
    }
    [void][IO.Directory]::CreateDirectory($output)
    foreach ($file in $files.GetEnumerator()) {
        [IO.File]::Copy($file.Value, (Join-Path $output $file.Key), $true)
    }
    Write-Host "Map reader: $output"
} finally {
    Pop-Location
}
