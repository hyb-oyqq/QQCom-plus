param(
    [Parameter(Mandatory = $true)]
    [string] $Binary,
    [string] $QtBin = "C:\MyProgram\Qt\6.10.1\msvc2022_64\bin",
    [ValidateSet("Debug", "Release")]
    [string] $Configuration = "Release",
    [switch] $IncludeOffscreen,
    [switch] $IncludeGraphicsRuntime
)

$ErrorActionPreference = "Stop"

$binaryPath = (Resolve-Path -LiteralPath $Binary).Path
$windeployqt = Join-Path $QtBin "windeployqt.exe"
$qtRoot = Split-Path -Parent $QtBin

if (-not (Test-Path -LiteralPath $windeployqt)) {
    throw "Cannot find windeployqt.exe: $windeployqt. Specify the Qt kit bin directory with -QtBin."
}

$deployMode = "--" + $Configuration.ToLowerInvariant()
# The application uses raster QWidget rendering, not Quick, OpenGL or shader compilation.
$graphicsOptions = @()
if ($Configuration -eq 'Release' -and -not $IncludeGraphicsRuntime) {
    $graphicsOptions = @('--no-opengl-sw', '--no-system-d3d-compiler', '--no-system-dxc-compiler')
}
& $windeployqt $deployMode --qtpaths (Join-Path $QtBin "qtpaths.exe") --no-translations --no-compiler-runtime @graphicsOptions $binaryPath
if ($LASTEXITCODE -ne 0) {
    throw "windeployqt failed with exit code $LASTEXITCODE."
}

if ($IncludeOffscreen) {
    $platformDir = Join-Path (Split-Path -Parent $binaryPath) "platforms"
    New-Item -ItemType Directory -Force -Path $platformDir | Out-Null
    $offscreenName = if ($Configuration -eq "Debug") { "qoffscreend.dll" } else { "qoffscreen.dll" }
    $offscreen = Join-Path $qtRoot "plugins\platforms\$offscreenName"
    if (-not (Test-Path -LiteralPath $offscreen)) {
        throw "Cannot find the Qt offscreen plugin: $offscreen"
    }
    Copy-Item -LiteralPath $offscreen -Destination (Join-Path $platformDir $offscreenName) -Force
}

$updater = Join-Path $PSScriptRoot 'qqcom-plus-updater.ps1'
if (-not (Test-Path -LiteralPath $updater -PathType Leaf)) {
    throw "Cannot find the updater script: $updater"
}
Copy-Item -LiteralPath $updater -Destination (Join-Path (Split-Path -Parent $binaryPath) 'qqcom-plus-updater.ps1') -Force

if ([System.IO.Path]::GetFileName($binaryPath) -ieq 'QQCom-plus.exe') {
    $cliLauncher = Join-Path $PSScriptRoot 'qqcom-plus-cli.cmd'
    $aiGuide = Join-Path (Split-Path -Parent $PSScriptRoot) 'AI_ACCESS.md'
    Copy-Item -LiteralPath $cliLauncher -Destination (Join-Path (Split-Path -Parent $binaryPath) 'qqcom-plus-cli.cmd') -Force
    Copy-Item -LiteralPath $aiGuide -Destination (Join-Path (Split-Path -Parent $binaryPath) 'AI_ACCESS.md') -Force
}

Write-Host "Qt $Configuration runtime deployed to $((Split-Path -Parent $binaryPath))"
