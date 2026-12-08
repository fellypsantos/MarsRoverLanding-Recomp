# Builds the launcher (Release, Clang from Visual Studio 2026) and copies
# "Mars Rover Launcher.exe" to the project root, next to recomp\.
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -nologo -products * -version '[18.0,19.0)' -latest -requires Microsoft.VisualStudio.Component.VC.Llvm.Clang -property installationPath
if (-not $vs) { throw 'Visual Studio 2026 with Clang not found' }
$env:PATH = "$(Split-Path $vswhere);$env:PATH"
$build = Join-Path $here 'out'
$cmd = "call `"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul && cmake -S `"$here`" -B `"$build`" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl && cmake --build `"$build`""
$bat = Join-Path $env:TEMP 'marsrover_launcher_build.cmd'
Set-Content -Path $bat -Value "@echo off`r`n$cmd" -Encoding ASCII
cmd /d /c "$bat"
Remove-Item $bat
if ($LASTEXITCODE -ne 0) { throw "build failed ($LASTEXITCODE)" }
Copy-Item (Join-Path $build 'Mars Rover Launcher.exe') (Join-Path $here '..\Mars Rover Launcher.exe') -Force
Write-Host 'OK: Mars Rover Launcher.exe'
