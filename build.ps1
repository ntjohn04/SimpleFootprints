# Builds Simple Footprints and stages an MO2-installable mod zip in .\dist.
# Everything (build tree, vcpkg packages/buildtrees, download and binary caches) stays inside this folder.
param(
	[ValidateSet('Release', 'Debug')]
	[string]$Config = 'Release'
)
$ErrorActionPreference = 'Stop'

$root = $PSScriptRoot
$name = 'SimpleFootprints'
$version = ((Get-Content (Join-Path $root 'vcpkg.json') -Raw) | ConvertFrom-Json).'version-semver'

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Visual Studio with the C++ workload was not found.' }

Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null

$vcpkgDir = Join-Path $root '.vcpkg'
$env:VCPKG_ROOT = Join-Path $vs 'VC\vcpkg'
$env:VCPKG_DOWNLOADS = Join-Path $vcpkgDir 'downloads'
$env:VCPKG_DEFAULT_BINARY_CACHE = Join-Path $vcpkgDir 'binary-cache'
$env:X_VCPKG_REGISTRIES_CACHE = Join-Path $vcpkgDir 'registries'
New-Item -ItemType Directory -Force $env:VCPKG_DOWNLOADS, $env:VCPKG_DEFAULT_BINARY_CACHE, $env:X_VCPKG_REGISTRIES_CACHE | Out-Null
$vcpkgOpts = "--x-buildtrees-root=$vcpkgDir\buildtrees;--x-packages-root=$vcpkgDir\packages"

# The puff meshes are derived from a vanilla game mesh, so they're generated locally rather than kept in git.
if (-not (Test-Path (Join-Path $root 'data\Meshes\SimpleFootprints\puffs\*.nif'))) {
	throw 'Puff meshes missing: run tools\make_puff.py "<Skyrim Data folder>" first (see README).'
}

$buildDir = Join-Path $root "build\$Config"
cmake -S $root -B $buildDir -G Ninja `
	"-DCMAKE_BUILD_TYPE=$Config" `
	"-DCMAKE_TOOLCHAIN_FILE=$env:VCPKG_ROOT\scripts\buildsystems\vcpkg.cmake" `
	'-DVCPKG_TARGET_TRIPLET=x64-windows-static-md' `
	"-DVCPKG_INSTALLED_DIR=$vcpkgDir\installed" `
	"-DVCPKG_INSTALL_OPTIONS=$vcpkgOpts"
if ($LASTEXITCODE) { throw "CMake configure failed ($LASTEXITCODE)" }

cmake --build $buildDir --target $name
if ($LASTEXITCODE) { throw "Build failed ($LASTEXITCODE)" }

# Stage mod folder: dist\SimpleFootprints\  (SKSE\Plugins\..., Textures\...)
$mod = Join-Path $root "dist\$name"
$plugins = Join-Path $mod 'SKSE\Plugins'
if (Test-Path $mod) { Remove-Item -Recurse -Force $mod }
Copy-Item -Recurse (Join-Path $root 'data') $mod
New-Item -ItemType Directory -Force $plugins | Out-Null
Copy-Item (Join-Path $buildDir "$name.dll") $plugins
if (Test-Path (Join-Path $buildDir "$name.pdb")) { Copy-Item (Join-Path $buildDir "$name.pdb") $plugins }

$zip = Join-Path $root "dist\$name-$version.zip"
if (Test-Path $zip) { Remove-Item -Force $zip }
# tar writes standard forward-slash zip paths (Compress-Archive in PowerShell 5.1 uses backslashes).
$entries = Get-ChildItem $mod | ForEach-Object Name
& "$env:SystemRoot\System32\tar.exe" -a -c -f $zip -C $mod @entries
if ($LASTEXITCODE) { throw "Packaging failed ($LASTEXITCODE)" }
Write-Host "Built $Config -> $zip"
