# Builds the starter zip a player downloads: the launcher, the port's source
# (recomp\), recomplauncher.json (RecompLauncher reads it at the top of the zip)
# and the notices. It never holds anything of the game: the script
# stops if a staged file looks like game data or generated code.
#   scripts\make_starter.ps1                 -> dist\MarsRoverLanding-PC-starter-<version>-Windows-x64.zip
#   scripts\make_starter.ps1 -StageOnly -Dest C:\somewhere\folder   (no zip; for tests)
param([string]$Version = '0.1.1', [string]$Dest = '', [switch]$StageOnly, [switch]$NoLauncherBuild)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$name = "MarsRoverLanding-PC-starter-$Version-Windows-x64"
if (-not $Dest) { $Dest = Join-Path $root "dist\$name" }

if (-not $NoLauncherBuild) { & (Join-Path $root 'launcher\build.ps1') }

if (Test-Path $Dest) { Remove-Item -Recurse -Force $Dest }
New-Item -ItemType Directory -Force $Dest | Out-Null

function Copy-Tree([string]$rel, [string[]]$exclude = @()) {
  $src = Join-Path $root $rel
  Get-ChildItem -Recurse -File $src | ForEach-Object {
    $r = $_.FullName.Substring($root.Length + 1)
    foreach ($e in $exclude) { if ($r -like $e) { return } }
    $to = Join-Path $Dest $r
    New-Item -ItemType Directory -Force (Split-Path $to) | Out-Null
    Copy-Item $_.FullName $to
  }
}

Copy-Item (Join-Path $root 'Mars Rover Launcher.exe') $Dest
foreach ($f in 'README.md', 'README.pt-BR.md', 'LICENSE', 'THIRD_PARTY.md') {
  if (Test-Path (Join-Path $root $f)) { Copy-Item (Join-Path $root $f) $Dest }
}
Copy-Item (Join-Path $root 'recomplauncher.json') $Dest  # required: every release carries it
New-Item -ItemType Directory -Force (Join-Path $Dest 'recomp') | Out-Null
foreach ($f in 'CMakeLists.txt', 'CMakePresets.json', 'marsrover_manifest.toml') {
  Copy-Item (Join-Path $root "recomp\$f") (Join-Path $Dest 'recomp')
}
Copy-Tree 'recomp\src'
Copy-Tree 'recomp\third_party'
Copy-Tree 'launcher' @('launcher\out\*')

# Safety net: nothing of the game, nothing generated, nothing big.
$bad = Get-ChildItem -Recurse -File $Dest | Where-Object {
  $r = $_.FullName.Substring($Dest.Length + 1)
  ($_.Name -ne 'COPYING.LIB' -and $_.Extension -in '.xex', '.xxx', '.bik', '.bnk', '.xma', '.tfc', '.upk', '.bin', '.pe', '.xmplr', '.be', '.pdb', '.map', '.lib', '.obj') -or
  ($r -match '(^|\\)(extracted|generated|out|58480836|analysis)(\\|$)') -or
  ($_.Length -gt 4MB -and $_.Name -ne 'Mars Rover Launcher.exe')
}
if ($bad) { $bad | ForEach-Object { "refused: $($_.FullName)" }; throw 'starter holds files it must not hold' }

$files = Get-ChildItem -Recurse -File $Dest
"staged $($files.Count) files, $([math]::Round(($files | Measure-Object Length -Sum).Sum / 1MB, 1)) MB in $Dest"
if (-not $StageOnly) {
  $zip = "$Dest.zip"
  if (Test-Path $zip) { Remove-Item $zip }
  Compress-Archive -Path (Join-Path $Dest '*') -DestinationPath $zip
  $h = (Get-FileHash $zip -Algorithm SHA256).Hash.ToLower()
  "zip: $zip ($([math]::Round((Get-Item $zip).Length / 1MB, 1)) MB) sha256 $h"
}
