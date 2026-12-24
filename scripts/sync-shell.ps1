[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$ShellDist,
    [Parameter(Mandatory)][string]$Destination
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'release-common.ps1')

$dist = (Get-LocalPath $ShellDist).TrimEnd('\', '/')
$destinationPath = (Get-LocalPath $Destination).TrimEnd('\', '/')
if ((Split-Path -Leaf $destinationPath) -ne 'shell') {
    throw "Shell destination must be a directory named shell: $destinationPath"
}
if ($dist.Equals($destinationPath, [StringComparison]::OrdinalIgnoreCase) -or
    $dist.StartsWith($destinationPath + '\', [StringComparison]::OrdinalIgnoreCase) -or
    $destinationPath.StartsWith($dist + '\', [StringComparison]::OrdinalIgnoreCase)) {
    throw 'Frontend source and destination must be separate directories.'
}
$files = @(Get-ShellFiles $dist)
$parent = Split-Path -Parent $destinationPath
$stage = Join-Path $parent ('.shell-' + [Guid]::NewGuid().ToString('n'))
[IO.Directory]::CreateDirectory($stage) | Out-Null
try {
    foreach ($relative in $files) {
        $out = Join-Path $stage $relative
        [IO.Directory]::CreateDirectory((Split-Path -Parent $out)) | Out-Null
        Copy-Item -LiteralPath (Join-Path $dist $relative) -Destination $out
    }
    Move-StagedDirectory $stage $destinationPath
}
finally {
    Remove-StageDirectory $stage $parent
}
