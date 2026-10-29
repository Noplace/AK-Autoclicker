# Builds Release x64 and packages a portable zip in dist\.
# Run from anywhere: powershell -ExecutionPolicy Bypass -File tools\build-release.ps1

$ErrorActionPreference = "Stop"
$root = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path

# The version comes from src\Common\version.h, the same place the .exe resources read it from.
$versionHeader = Get-Content (Join-Path $root "src\Common\version.h") -Raw
if ($versionHeader -notmatch '#define AK_VERSION_STRING "([^"]+)"') { throw "AK_VERSION_STRING not found in version.h" }
$version = $Matches[1]

$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
$msbuild = & $vswhere -latest -prerelease -products * -requires Microsoft.Component.MSBuild -find "MSBuild\**\Bin\MSBuild.exe" | Select-Object -First 1
if (-not $msbuild) { throw "MSBuild not found. Install Visual Studio 2026 with the C++ desktop workload." }

Write-Host "Building AK Autoclicker $version with $msbuild"
& $msbuild (Join-Path $root "AK-Autoclicker.sln") /t:Rebuild /p:Configuration=Release /p:Platform=x64 /m /nologo /v:minimal
if ($LASTEXITCODE -ne 0) { throw "Build failed" }

$name = "AK-Autoclicker-$version-win-x64"
$dist = Join-Path $root "dist"
$stage = Join-Path $dist $name
$zip = Join-Path $dist "$name.zip"
if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
if (Test-Path $zip) { Remove-Item $zip -Force }
New-Item -ItemType Directory -Force $stage | Out-Null

$bin = Join-Path $root "bin\x64\Release"
foreach ($file in "AKClicker.exe", "AKClickerCli.exe", "AKBench.exe") { Copy-Item (Join-Path $bin $file) $stage }
Copy-Item (Join-Path $root "README.md"), (Join-Path $root "LICENSE") $stage
# An empty settings.ini next to the .exe switches the app to portable mode: settings stay in this folder.
New-Item -ItemType File (Join-Path $stage "settings.ini") | Out-Null

Compress-Archive -Path (Join-Path $stage "*") -DestinationPath $zip
$hash = (Get-FileHash $zip -Algorithm SHA256).Hash
Write-Host ""
Write-Host "Package: $zip"
Write-Host ("Size:    {0:N0} KB" -f ((Get-Item $zip).Length / 1KB))
Write-Host "SHA256:  $hash"
