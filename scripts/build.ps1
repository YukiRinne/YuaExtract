[CmdletBinding()]
param(
    [ValidateSet('Release', 'Debug')][string]$Configuration = 'Release',
    [string]$Toolset,
    [string]$ExpectedTag,
    [switch]$InstallFrontend
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'release-common.ps1')
$repository = Split-Path -Parent $PSScriptRoot

function Find-MSBuild {
    $command = Get-Command msbuild.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($command) { return $command.Source }
    $vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio/Installer/vswhere.exe'
    if (Test-Path -LiteralPath $vswhere -PathType Leaf) {
        $builds = @(& $vswhere -latest -products '*' -requires Microsoft.Component.MSBuild -find 'MSBuild\Current\Bin\MSBuild.exe')
        if ($builds.Count -gt 0) { return $builds[0] }
    }
    throw 'MSBuild was not found. Install the Visual Studio C++ desktop workload.'
}

function Invoke-Checked([string]$Program, [string[]]$Arguments) {
    & $Program @Arguments | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "$Program exited with code $LASTEXITCODE." }
}

$version = Get-ProductVersion $repository
$tag = "v$version"
if ($ExpectedTag -and ($Configuration -ne 'Release' -or $ExpectedTag -cne $tag)) {
    throw "Expected tag $ExpectedTag does not match a Release build of $tag."
}
$msbuild = Find-MSBuild
$node = (Get-Command node.exe -CommandType Application | Select-Object -First 1).Source
$frontend = Join-Path $repository 'yua-shell'
$dist = Join-Path $frontend 'dist'
$tsc = Join-Path $frontend 'node_modules/typescript/bin/tsc'
$vite = Join-Path $frontend 'node_modules/vite/bin/vite.js'
Push-Location -LiteralPath $frontend
try {
    if ($InstallFrontend -or -not (Test-Path -LiteralPath $tsc) -or -not (Test-Path -LiteralPath $vite)) {
        $npm = Join-Path (Split-Path -Parent $node) 'node_modules/npm/bin/npm-cli.js'
        if (-not (Test-Path -LiteralPath $npm -PathType Leaf)) { throw "npm-cli.js not found: $npm" }
        Invoke-Checked $node @($npm, 'ci')
    }
    Invoke-Checked $node @($tsc, '--noEmit')
    Invoke-Checked $node @($vite, 'build', '--emptyOutDir')
}
finally { Pop-Location }

$solution = Join-Path $repository 'YuaExtract.sln'
$buildArgs = @($solution, '/t:Rebuild', "/p:Configuration=$Configuration", '/p:Platform=x86', '/m', '/v:minimal', '/nologo')
if ($Toolset) { $buildArgs += "/p:PlatformToolset=$Toolset" }
Invoke-Checked $msbuild $buildArgs

$native = Join-Path $repository $Configuration
if ($Configuration -eq 'Release') {
    & (Join-Path $PSScriptRoot 'package-release.ps1') -NativeDir $native -ShellDist $dist -OutputDir (Join-Path $native $tag) -ExpectedTag $ExpectedTag
}
else {
    Get-Item -LiteralPath $native
}
