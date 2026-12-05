param([string]$OutputDirectory='build/conditional-navigation-research')
$ErrorActionPreference='Stop'
$researchRoot=Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$researchOutput=if([IO.Path]::IsPathRooted($OutputDirectory)){
    [IO.Path]::GetFullPath($OutputDirectory)
} else { [IO.Path]::GetFullPath((Join-Path $researchRoot $OutputDirectory)) }
New-Item -ItemType Directory -Path $researchOutput -Force | Out-Null
$researchVsWhere=Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$researchVs=& $researchVsWhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if(-not $researchVs){throw 'MSVC x64 tools are required'}
$researchDevCmd=Join-Path $researchVs 'Common7/Tools/VsDevCmd.bat'
$researchEnvironment=& $env:ComSpec /d /c ('chcp 65001 >nul && call "{0}" -arch=x64 -host_arch=x64 >nul && set' -f $researchDevCmd)
if($LASTEXITCODE -ne 0){throw 'MSVC environment initialization failed'}
foreach($researchLine in $researchEnvironment){
    if($researchLine -match '^([^=]+)=(.*)$'){
        [Environment]::SetEnvironmentVariable($Matches[1],$Matches[2],'Process')
    }
}
$researchExecutable=Join-Path $researchOutput 'conditional_navigation_tests.exe'
$researchSources=@((Join-Path $PSScriptRoot 'planner.cpp'),(Join-Path $PSScriptRoot 'tests.cpp'))
& cl.exe /nologo /std:c++20 /EHsc /W4 /permissive- /utf-8 /O2 @researchSources "/Fo:$researchOutput/" "/Fe:$researchExecutable" *> (Join-Path $researchOutput 'direct-build.log')
if($LASTEXITCODE -ne 0){
    Get-Content -LiteralPath (Join-Path $researchOutput 'direct-build.log')
    throw 'Research prototype compilation failed'
}
& $researchExecutable | Tee-Object -FilePath (Join-Path $researchOutput 'results.log')
if($LASTEXITCODE -ne 0){throw 'Research prototype tests failed'}
