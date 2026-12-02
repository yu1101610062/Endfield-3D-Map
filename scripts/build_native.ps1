param(
    [ValidateSet('Debug','Release')][string]$Configuration='Release',
    [switch]$ConfigureOnly,
    [switch]$BuildOnly,
    [string]$CMake,
    [string]$BuildDirectory='build/native-cpp',
    [string]$DependenciesDirectory,
    [string]$PackageDirectory,
    [ValidateRange(1,64)][int]$Parallel=6
)
$ErrorActionPreference='Stop'
if($BuildOnly -and $ConfigureOnly){throw 'BuildOnly and ConfigureOnly cannot be combined'}
$NativeRoot=Split-Path -Parent $PSScriptRoot
function Resolve-NativePath([string]$Value) {
    if ([IO.Path]::IsPathRooted($Value)) { return [IO.Path]::GetFullPath($Value) }
    return [IO.Path]::GetFullPath((Join-Path $NativeRoot $Value))
}
$NativeVsWhere=Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$NativeVs=& $NativeVsWhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if(-not $NativeVs){throw 'MSVC x64 tools are required'}
$NativeCmake=Join-Path $NativeVs 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe'
if($CMake){$NativeCmake=(Resolve-Path -LiteralPath $CMake).Path}
if(-not (Test-Path -LiteralPath $NativeCmake)){$NativeCmake=(Get-Command cmake -ErrorAction Stop).Source}
$NativeBuild=Resolve-NativePath $BuildDirectory
$NativeNinja=Join-Path $NativeVs 'Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja/ninja.exe'
if(-not(Test-Path -LiteralPath $NativeNinja)){$NativeNinja=(Get-Command ninja -ErrorAction Stop).Source}
$NativeDevCmd=Join-Path $NativeVs 'Common7/Tools/VsDevCmd.bat'
# Import the environment once, then pass argument arrays directly to CMake.
# UTF-8 also keeps localized MSVC /showIncludes dependency detection consistent.
$NativeEnvironment=& $env:ComSpec /d /c ('chcp 65001 >nul && call "{0}" -arch=x64 -host_arch=x64 >nul && set' -f $NativeDevCmd)
if($LASTEXITCODE -ne 0){throw 'Cannot initialize the MSVC x64 environment'}
foreach($NativeLine in $NativeEnvironment){
    if($NativeLine -match '^([^=]+)=(.*)$'){
        [Environment]::SetEnvironmentVariable($Matches[1],$Matches[2],'Process')
    }
}
[Console]::OutputEncoding=[Text.UTF8Encoding]::new($false)
[Console]::InputEncoding=[Text.UTF8Encoding]::new($false)
$NativeArguments=@('-S',$NativeRoot,'-B',$NativeBuild,'-G','Ninja',"-DCMAKE_MAKE_PROGRAM=$NativeNinja","-DCMAKE_BUILD_TYPE=$Configuration")
$NativeTools=@{CMAKE_C_COMPILER='cl.exe';CMAKE_CXX_COMPILER='cl.exe';CMAKE_LINKER='link.exe';CMAKE_AR='lib.exe';CMAKE_RC_COMPILER='rc.exe';CMAKE_MT='mt.exe';GIT_EXECUTABLE='git.exe'}
foreach($NativeTool in $NativeTools.GetEnumerator()){
    $NativeToolPath=(Get-Command $NativeTool.Value -ErrorAction Stop).Source
    $NativeArguments+="-D$($NativeTool.Key):FILEPATH=$NativeToolPath"
}
if($DependenciesDirectory){
    $NativeDependencies=Resolve-NativePath $DependenciesDirectory
    $NativeNames=@{JSON='json';BROTLI='brotli';TEXTUREDECODER='texture2ddecoder';OPENCV='opencv';GLSLANG='glslang';IMGUI='imgui';VULKANHEADERS='vulkan-headers'}
    foreach($NativeDependency in $NativeNames.GetEnumerator()){
        $NativeSource=Join-Path $NativeDependencies $NativeDependency.Value
        if(-not(Test-Path -LiteralPath $NativeSource -PathType Container)){throw "Missing dependency: $NativeSource"}
        $NativeArguments+="-DFETCHCONTENT_SOURCE_DIR_$($NativeDependency.Key)=$NativeSource"
    }
}
if(-not $BuildOnly){
    & $NativeCmake @NativeArguments
    if($LASTEXITCODE -ne 0){throw 'Native CMake configure failed'}
} elseif(-not(Test-Path -LiteralPath (Join-Path $NativeBuild 'CMakeCache.txt'))){
    throw 'BuildOnly requires a previously configured build directory'
}
if($ConfigureOnly){return}
& $NativeCmake --build $NativeBuild --parallel $Parallel
if($LASTEXITCODE -ne 0){throw 'Native build failed'}
& (Join-Path (Split-Path $NativeCmake) 'ctest.exe') --test-dir $NativeBuild -C $Configuration --output-on-failure
if($LASTEXITCODE -ne 0){throw 'Native tests failed'}
if($PackageDirectory){
    $NativePackage=Resolve-NativePath $PackageDirectory
    if(Test-Path -LiteralPath $NativePackage){throw 'Choose a new package path; existing releases are never overwritten'}
    & $NativeCmake --install $NativeBuild --config $Configuration --component NativeRuntime --prefix $NativePackage
    if($LASTEXITCODE -ne 0){throw 'Native package installation failed'}
    $NativeManifest=Get-ChildItem -LiteralPath $NativePackage -Recurse -File | Sort-Object FullName | ForEach-Object {
        [ordered]@{path=$_.FullName.Substring($NativePackage.Length+1).Replace('\','/');bytes=$_.Length;sha256=(Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()}
    }
    ConvertTo-Json -InputObject @($NativeManifest) -Depth 3 | Set-Content -LiteralPath (Join-Path $NativePackage 'manifest.json') -Encoding UTF8
    Compress-Archive -LiteralPath $NativePackage -DestinationPath "$NativePackage.zip" -CompressionLevel Optimal
    Write-Output "Native package: $NativePackage.zip"
}
