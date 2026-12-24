[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$NativeDir,
    [Parameter(Mandatory)][string]$ShellDist,
    [Parameter(Mandatory)][string]$OutputDir,
    [string]$ExpectedTag
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'release-common.ps1')

function Assert-Win32Image([string]$Path) {
    $reader = [IO.BinaryReader]::new([IO.File]::OpenRead($Path))
    try {
        if ($reader.BaseStream.Length -lt 64 -or $reader.ReadUInt16() -ne 0x5A4D) {
            throw "Not a Windows PE image: $Path"
        }
        $reader.BaseStream.Position = 0x3C
        $peOffset = $reader.ReadUInt32()
        if ($peOffset -lt 64 -or $peOffset -gt ($reader.BaseStream.Length - 26)) {
            throw "Invalid PE header offset: $Path"
        }
        $reader.BaseStream.Position = $peOffset
        if ($reader.ReadUInt32() -ne 0x00004550 -or $reader.ReadUInt16() -ne 0x014C) {
            throw "Expected a Win32 x86 PE image: $Path"
        }
        $reader.BaseStream.Position = $peOffset + 20
        $optionalHeaderSize = $reader.ReadUInt16()
        $flags = $reader.ReadUInt16()
        $isDll = ($flags -band 0x2000) -ne 0
        if ($optionalHeaderSize -lt 96 -or
            $peOffset + 24 + $optionalHeaderSize -gt $reader.BaseStream.Length -or
            ($flags -band 0x0002) -eq 0 -or $isDll -ne $Path.EndsWith('.dll', [StringComparison]::OrdinalIgnoreCase) -or
            $reader.ReadUInt16() -ne 0x010B) {
            throw "Expected an executable PE32 image of the declared file type: $Path"
        }
    }
    finally { $reader.Dispose() }
}

function Assert-LauncherResources([string]$Path, [string]$Version) {
    $versionInfo = [Diagnostics.FileVersionInfo]::GetVersionInfo($Path)
    $fileVersion = '{0}.{1}.{2}.{3}' -f $versionInfo.FileMajorPart, $versionInfo.FileMinorPart,
        $versionInfo.FileBuildPart, $versionInfo.FilePrivatePart
    $productVersion = '{0}.{1}.{2}.{3}' -f $versionInfo.ProductMajorPart, $versionInfo.ProductMinorPart,
        $versionInfo.ProductBuildPart, $versionInfo.ProductPrivatePart
    if ($fileVersion -ne "$Version.0" -or $productVersion -ne "$Version.0" -or
        $versionInfo.FileVersion -ne $Version -or $versionInfo.ProductVersion -ne $Version) {
        throw "Launcher version must be $Version ($Version.0 fixed): $Path"
    }
    if (-not ('YuaReleaseResource' -as [type])) {
        Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;

public static class YuaReleaseResource {
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    public static extern IntPtr LoadLibraryEx(string path, IntPtr reserved, uint flags);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
    public static extern IntPtr FindResource(IntPtr image, IntPtr id, IntPtr type);

    [DllImport("kernel32.dll")]
    public static extern uint SizeofResource(IntPtr image, IntPtr resource);

    [DllImport("kernel32.dll")]
    public static extern bool FreeLibrary(IntPtr image);
}
'@
    }

    # Map resources as data and never execute the launcher.
    $image = [YuaReleaseResource]::LoadLibraryEx($Path, [IntPtr]::Zero, 0x22)
    if ($image -eq [IntPtr]::Zero) { throw "Cannot read launcher resources: $Path" }
    try {
        foreach ($resource in @(
            @{ name = 'application icon'; id = 101; type = 14 },
            @{ name = 'native dialog'; id = 102; type = 5 },
            @{ name = 'version'; id = 1; type = 16 },
            @{ name = 'application manifest'; id = 1; type = 24 }
        )) {
            $handle = [YuaReleaseResource]::FindResource($image, [IntPtr]$resource.id, [IntPtr]$resource.type)
            if ($handle -eq [IntPtr]::Zero -or [YuaReleaseResource]::SizeofResource($image, $handle) -eq 0) {
                throw "Missing launcher $($resource.name) resource: $Path"
            }
        }
    }
    finally { [YuaReleaseResource]::FreeLibrary($image) | Out-Null }
}

$repository = Split-Path -Parent $PSScriptRoot
$version = Get-ProductVersion $repository
$tag = "v$version"
if ($ExpectedTag -and $ExpectedTag -cne $tag) { throw "Tag $ExpectedTag does not match product version $tag." }
$native = (Get-LocalPath $NativeDir).TrimEnd('\', '/')
$dist = (Get-LocalPath $ShellDist).TrimEnd('\', '/')
$destination = (Get-LocalPath $OutputDir).TrimEnd('\', '/')
if ((Split-Path -Leaf $destination) -cne $tag) { throw "Output directory must be named $tag ($destination)." }
foreach ($inputRoot in $native, $dist) {
    if ($inputRoot.Equals($destination, [StringComparison]::OrdinalIgnoreCase) -or
        $inputRoot.StartsWith($destination + '\', [StringComparison]::OrdinalIgnoreCase)) {
        throw "Output directory contains an input: $destination"
    }
}
Assert-ReplaceableRelease $destination $tag
$parent = Split-Path -Parent $destination
if (Test-Path -LiteralPath $parent) { Assert-NoReparsePoint $parent }
Assert-NoReparsePoint $native
Assert-NoReparsePoint (Join-Path $native 'CxdecExtractordll')
$baseSha = & git -C $repository rev-parse HEAD
if ($LASTEXITCODE -ne 0 -or $baseSha -notmatch '^[0-9a-f]{40,64}$') { throw 'Cannot read the source commit.' }
$changes = & git -C $repository status --porcelain=v1 --untracked-files=normal
if ($LASTEXITCODE -ne 0) { throw 'Cannot read the source worktree state.' }
$dirty = [bool]$changes
if ($ExpectedTag -and $dirty) { throw "Tagged release $ExpectedTag requires a clean working tree." }

$binaries = @(
    'YuaExtract.exe',
    'CxdecExtractordll/CxdecAntiMalform.dll',
    'CxdecExtractordll/CxdecCli.exe',
    'CxdecExtractordll/CxdecExtractor.dll',
    'CxdecExtractordll/CxdecExtractorUI.dll',
    'CxdecExtractordll/CxdecHashRestore.dll',
    'CxdecExtractordll/CxdecKeyDumper.dll',
    'CxdecExtractordll/CxdecKeyStatic.dll',
    'CxdecExtractordll/CxdecPeUnpacker.dll',
    'CxdecExtractordll/CxdecRepacker.dll',
    'CxdecExtractordll/CxdecStringDumper.dll'
)
$licenses = @('LICENSE', 'CxdecRepacker/third_party/zlib/LICENSE', 'third_party/webview2/LICENSE.txt')
$shellFiles = @(Get-ShellFiles $dist)
$sources = @{}
foreach ($relative in $binaries) {
    $path = Join-Path $native $relative
    Assert-NoReparsePoint $path
    Assert-Win32Image $path
    $sources[$relative] = $path
}
foreach ($relative in $licenses) { $sources[$relative] = Join-Path $repository $relative }
foreach ($relative in $shellFiles) { $sources["shell/$relative"] = Join-Path $dist $relative }
Assert-LauncherResources $sources['YuaExtract.exe'] $version

$stage = Join-Path $parent ('.release-' + [Guid]::NewGuid().ToString('n'))
$app = Join-Path $stage 'app'
$archive = "YuaExtract-$tag.zip"
$zip = Join-Path $stage $archive
Add-Type -AssemblyName System.IO.Compression.FileSystem
[IO.Directory]::CreateDirectory($app) | Out-Null
try {
    $files = @(
        foreach ($relative in ($sources.Keys | Sort-Object)) {
            $source = $sources[$relative]
            $target = Join-Path $app $relative
            Assert-NoReparsePoint $source
            [IO.Directory]::CreateDirectory((Split-Path -Parent $target)) | Out-Null
            Copy-Item -LiteralPath $source -Destination $target
            $hash = (Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash
            if ($hash -ne (Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash) {
                throw "Staged copy differs from build input: $relative"
            }
            [ordered]@{ relativePath = $relative; sizeBytes = (Get-Item -LiteralPath $target).Length; sha256 = $hash }
        }
    )
    [IO.Compression.ZipFile]::CreateFromDirectory($app, $zip, [IO.Compression.CompressionLevel]::Optimal, $false)
    $entries = [IO.Compression.ZipFile]::OpenRead($zip)
    try {
        $byPath = [Collections.Generic.Dictionary[string,IO.Compression.ZipArchiveEntry]]::new([StringComparer]::Ordinal)
        foreach ($entry in $entries.Entries) { $byPath.Add($entry.FullName, $entry) }
        if ($byPath.Count -ne $files.Count) { throw 'ZIP file count differs from the staged app.' }
        foreach ($file in $files) {
            $key = $file.relativePath
            if (-not $byPath.ContainsKey($key) -or $byPath[$key].Length -ne $file.sizeBytes) {
                throw "Missing or invalid ZIP entry: $key"
            }
            $stream = $byPath[$key].Open()
            try {
                if ((Get-FileHash -InputStream $stream -Algorithm SHA256).Hash -ne $file.sha256) {
                    throw "ZIP entry differs from the staged app: $key"
                }
            }
            finally { $stream.Dispose() }
        }
    }
    finally { $entries.Dispose() }

    [ordered]@{
        schema = 'yuaextract.release.v1'
        version = $tag
        baseSHA = $baseSha
        dirty = $dirty
        archive = $archive
        archiveSHA256 = (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash
        archiveSizeBytes = (Get-Item -LiteralPath $zip).Length
        appDirectory = 'app'
        fileCount = $files.Count
        frontEndFileCount = $shellFiles.Count
        files = $files
    } | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $stage 'artifact-manifest.json') -Encoding utf8
    Move-StagedDirectory $stage $destination -ReleaseTag $tag
    Get-Item -LiteralPath $destination
}
finally { Remove-StageDirectory $stage $parent }
