$ErrorActionPreference = 'Stop'
$RasterRoot = $PSScriptRoot
$VsWhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$VsInstall = & $VsWhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $VsInstall) { throw 'Visual C++ x64 tools are required to build MapRaster.dll' }
$DevCmd = Join-Path $VsInstall 'Common7/Tools/VsDevCmd.bat'
$OutputDir = Join-Path $RasterRoot 'resources/native-map'
New-Item -ItemType Directory -Force -Path $OutputDir | Out-Null
$SourceFile = Join-Path $RasterRoot 'native_map_raster.cpp'
$OutputDll = Join-Path $OutputDir 'MapRaster.dll'
$OutputObj = Join-Path $OutputDir 'MapRaster.obj'
$OutputLib = Join-Path $OutputDir 'MapRaster.lib'
$BuildLine = 'call "{0}" -arch=x64 -host_arch=x64 >nul && cl /nologo /O2 /MT /LD /std:c++17 /EHsc /Fo"{1}" "{2}" /link /OUT:"{3}" /IMPLIB:"{4}"' -f $DevCmd,$OutputObj,$SourceFile,$OutputDll,$OutputLib
& $env:ComSpec /d /s /c $BuildLine
if ($LASTEXITCODE -ne 0) { throw "MapRaster build failed: $LASTEXITCODE" }
Write-Output $OutputDll
$GpuSource = Join-Path $RasterRoot 'native_map_gpu.cpp'
$GpuDll = Join-Path $OutputDir 'MapGpu.dll'
$GpuObj = Join-Path $OutputDir 'MapGpu.obj'
$GpuLib = Join-Path $OutputDir 'MapGpu.lib'
$GpuBuildLine = 'call "{0}" -arch=x64 -host_arch=x64 >nul && cl /nologo /O2 /MT /LD /std:c++17 /EHsc /Fo"{1}" "{2}" /link d3d11.lib d3dcompiler.lib dxgi.lib /OUT:"{3}" /IMPLIB:"{4}"' -f $DevCmd,$GpuObj,$GpuSource,$GpuDll,$GpuLib
& $env:ComSpec /d /s /c $GpuBuildLine
if ($LASTEXITCODE -ne 0) { throw "MapGpu build failed: $LASTEXITCODE" }
Write-Output $GpuDll
