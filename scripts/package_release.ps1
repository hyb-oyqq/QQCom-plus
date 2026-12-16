param(
    [Parameter(Mandatory = $true)]
    [string] $BinaryDir,
    [Parameter(Mandatory = $true)]
    [ValidatePattern('^\d+\.\d+\.\d+$')]
    [string] $Version,
    [Parameter(Mandatory = $true)]
    [ValidatePattern('^https://')]
    [string] $BaseUrl,
    [string] $OutputDir = "build/ota",
    [ValidateSet('stable', 'beta')]
    [string] $Channel = 'stable',
    [switch] $IncludeGraphicsRuntime
)

$ErrorActionPreference = 'Stop'

function Get-ReleaseNotes {
    param(
        [Parameter(Mandatory = $true)]
        [string] $Version,
        [string] $NotesPath
    )

    if ($NotesPath -and (Test-Path -LiteralPath $NotesPath -PathType Leaf)) {
        $text = [System.IO.File]::ReadAllText($NotesPath).TrimEnd()
        if ($text.Length -gt 0) { return $text + "`r`n" }
    }

    $placeholder = '# QQCom-plus-' + $Version + '-win64' + "`r`n`r`n" + ([System.Text.Encoding]::UTF8.GetString([byte[]](0xE6,0x9C,0xAC,0xE6,0xAC,0xA1,0xE5,0x8F,0x91,0xE5,0xB8,0x83)))
    return $placeholder + "`r`n"
}

$binaryRoot = (Resolve-Path -LiteralPath $BinaryDir).Path
$exePath = Join-Path $binaryRoot 'QQCom-plus.exe'
if (-not (Test-Path -LiteralPath $exePath -PathType Leaf)) {
    throw "QQCom-plus.exe was not found in release directory: $binaryRoot"
}

if ([System.IO.Path]::IsPathRooted($OutputDir)) {
    $outputRoot = [System.IO.Path]::GetFullPath($OutputDir)
} else {
    $outputRoot = [System.IO.Path]::GetFullPath((Join-Path (Get-Location) $OutputDir))
}
# Reject the compiler output directory instead of shipping object files or generated sources.
$intermediate = Get-ChildItem -LiteralPath $binaryRoot -File -Recurse -Force |
    Where-Object { $_.Extension -in '.obj', '.pdb', '.ilk', '.exp', '.res', '.cpp', '.h', '.tlog' } |
    Select-Object -First 1
if ($intermediate) { throw "Use a clean release-runtime directory. Build file: $($intermediate.FullName)" }
if (($outputRoot.TrimEnd('\', '/') + '\').StartsWith(($binaryRoot.TrimEnd('\', '/') + '\'), [StringComparison]::OrdinalIgnoreCase)) {
    throw 'OutputDir must be outside BinaryDir.'
}
New-Item -ItemType Directory -Force -Path $outputRoot | Out-Null

$packageName = "QQCom-plus-$Version-win64.zip"
$packagePath = Join-Path $outputRoot $packageName
if (Test-Path -LiteralPath $packagePath) { Remove-Item -LiteralPath $packagePath -Force }

$stage = Join-Path $outputRoot ("stage-" + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force -Path $stage | Out-Null
# windeployqt does not remove old optional files from an existing deployment.
# Filter only these root DLLs; do not delete anything from the input or the user's installation.
$graphicsDlls = @('opengl32sw.dll', 'd3dcompiler_47.dll', 'dxcompiler.dll', 'dxil.dll')
foreach ($item in Get-ChildItem -LiteralPath $binaryRoot) {
    if (-not $IncludeGraphicsRuntime -and -not $item.PSIsContainer -and $item.Name -in $graphicsDlls) { continue }
    Copy-Item -LiteralPath $item.FullName -Destination $stage -Recurse -Force
}
$updaterSource = Join-Path $PSScriptRoot 'qqcom-plus-updater.ps1'
Copy-Item -LiteralPath $updaterSource -Destination (Join-Path $stage 'qqcom-plus-updater.ps1') -Force
# GBK treats 0xB4 as a line-continuation lead byte, so build the name from safe decimals.
# The notes keep the changelog's own file name, in the package and beside it.
$notesName = -join ([char]0x66F4, [char]0x65B0, [char]0x8BB0, [char]0x5F55) + '.md'
$recordPath = Join-Path (Split-Path -Parent $PSScriptRoot) $notesName
$notesText = Get-ReleaseNotes -Version $Version -NotesPath $recordPath
$utf8NoBom = New-Object System.Text.UTF8Encoding($false)
$notesPath = Join-Path $stage $notesName
[System.IO.File]::WriteAllText($notesPath, $notesText, $utf8NoBom)
# The copy beside the package has the changelog's own name: never write it over the source file.
$externalNotes = Join-Path $outputRoot $notesName
$sameFile = [string]::Equals([System.IO.Path]::GetFullPath($externalNotes), [System.IO.Path]::GetFullPath($recordPath), [System.StringComparison]::OrdinalIgnoreCase)
if (-not $sameFile) { [System.IO.File]::WriteAllText($externalNotes, $notesText, $utf8NoBom) }
Compress-Archive -Path (Join-Path $stage '*') -DestinationPath $packagePath -CompressionLevel Optimal
Remove-Item -LiteralPath $stage -Recurse -Force
$packageInfo = Get-Item -LiteralPath $packagePath
$hash = (Get-FileHash -LiteralPath $packagePath -Algorithm SHA256).Hash.ToLowerInvariant()
$manifest = [ordered]@{
    schema = 1
    product = 'QQCom-plus'
    channel = $Channel
    version = $Version
    releaseDate = [DateTime]::UtcNow.ToString('o')
    mandatory = $false
    download = [ordered]@{
        type = 'zip'
        url = "$($BaseUrl.TrimEnd('/'))/$packageName"
        size = [int64]$packageInfo.Length
        sha256 = $hash
    }
    notesUrl = "https://github.com/hyb-oyqq/QQCom-plus/releases/tag/v$Version"
}

Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = [System.IO.Compression.ZipFile]::OpenRead($packagePath)
try {
    $names = @($zip.Entries | ForEach-Object { $_.FullName.Replace('\', '/') })
} finally {
    $zip.Dispose()
}
if ($names -notcontains 'QQCom-plus.exe') {
    throw 'Package does not contain QQCom-plus.exe at the archive root.'
}
if ($names -notcontains $notesName) {
    throw 'Package does not contain the release notes at the archive root.'
}
foreach ($name in $names) {
    $parts = $name.Split('/')
    if ($name.StartsWith('/') -or $name.Contains(':') -or ($parts -contains '..')) {
        throw "Unsafe package entry: $name"
    }
}

$manifestPath = Join-Path $outputRoot 'manifest.json'
$json = $manifest | ConvertTo-Json -Depth 8
[System.IO.File]::WriteAllText($manifestPath, $json + [Environment]::NewLine, (New-Object System.Text.UTF8Encoding($false)))

Write-Host "Package:  $packagePath"
Write-Host "Manifest: $manifestPath"
Write-Host "Notes:    $externalNotes"
Write-Host "SHA-256:  $hash"
