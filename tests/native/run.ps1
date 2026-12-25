[CmdletBinding()]
param(
    [string]$Toolset,
    [switch]$KeepWork,
    [switch]$DesktopOnly
)

$ErrorActionPreference = 'Stop'
$repository = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../..')).Path
$vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path -LiteralPath $vswhere -PathType Leaf)) {
    throw 'Install Visual Studio 2022 Build Tools with Desktop development with C++ and a Windows SDK.'
}
$vs = & $vswhere -latest -version '[17.0,18.0)' -products '*' -requires Microsoft.Component.MSBuild Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'A Visual Studio 2022 installation with the C++ x86 toolchain and MSBuild was not found.' }
$msbuild = Join-Path $vs 'MSBuild\Current\Bin\MSBuild.exe'
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars32.bat'

function Invoke-Checked([string]$Program, [string[]]$Arguments) {
    & $Program @Arguments | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "$Program exited with code $LASTEXITCODE." }
}

$work = Join-Path ([IO.Path]::GetTempPath()) ('yua-native-tests-' + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $work | Out-Null
$savedEnvironment = @{}
try {
    # Read the VS environment once, then call cl and MSBuild directly from PowerShell.
    $savedEnvironment['YUA_NATIVE_TEST_VCVARS'] = [Environment]::GetEnvironmentVariable('YUA_NATIVE_TEST_VCVARS', 'Process')
    $env:YUA_NATIVE_TEST_VCVARS = $vcvars
    $vsEnvironment = & $env:ComSpec /d /c 'call "%YUA_NATIVE_TEST_VCVARS%" >nul && set'
    if ($LASTEXITCODE -ne 0) { throw 'The Visual Studio x86 environment could not be initialized.' }
    foreach ($entry in $vsEnvironment) {
        if ($entry -match '^([^=]+)=(.*)$') {
            $name, $value = $Matches[1], $Matches[2]
            if (-not $savedEnvironment.ContainsKey($name)) {
                $savedEnvironment[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
            }
            [Environment]::SetEnvironmentVariable($name, $value, 'Process')
        }
    }
    if (-not $env:WindowsSdkDir) { throw 'The Visual Studio x86 toolchain requires a Windows SDK.' }
    $cl = (Get-Command cl.exe -CommandType Application | Select-Object -First 1).Source

    function Build-Project([string]$Name, [string]$Output, [string]$Intermediate) {
        $project = Join-Path $repository "$Name/$Name.vcxproj"
        $options = @($project, '/t:Build', '/p:Configuration=Release', '/p:Platform=Win32',
            '/p:IgnoreWarnIntDirInTempDetected=true',
            "/p:SolutionDir=$repository/", "/p:OutDir=$Output/", "/p:IntDir=$Intermediate/", '/v:minimal', '/nologo')
        if ($Toolset) { $options += "/p:PlatformToolset=$Toolset" }
        Invoke-Checked $msbuild $options
    }

    $coreOutput = Join-Path $work 'core-out'
    $coreObj = Join-Path $work 'core-obj'
    $uiObj = Join-Path $work 'ui-obj'
    $child = Join-Path $work 'child'
    if (!$DesktopOnly) {
        New-Item -ItemType Directory -Path $child | Out-Null
        Build-Project 'CxdecExtractor' $coreOutput $coreObj
        Build-Project 'CxdecExtractorUI' $child $uiObj
    }

    $compilerOptions = @('/nologo', '/std:c++20', '/utf-8', '/EHsc', '/MT', '/DUNICODE', '/D_UNICODE',
        '/D_CRT_SECURE_NO_WARNINGS', "/I$repository", "/I$repository/Common",
        "/I$repository/CxdecExtractorLoader", "/I$repository/CxdecExtractor", "/I$repository/KrkrPlugin")
    function Build-Test([string]$Name, [string[]]$Inputs, [string[]]$Libraries = @()) {
        Invoke-Checked $cl ($compilerOptions + @((Join-Path $PSScriptRoot "$Name.cpp")) + $Inputs +
            @("/Fe:$Name.exe", '/link') + $Libraries)
    }

    Push-Location -LiteralPath $work
    try {
        Write-Host 'Desktop protocol, tasks and workspace probes'
        Build-Test 'desktop-protocol' @()
        $samples = Join-Path $work 'protocol.json'
        Invoke-Checked 'node' @((Join-Path $repository 'yua-shell/tests/protocol.samples.mjs'), $samples)
        Invoke-Checked '.\desktop-protocol.exe' @($samples)
        Build-Test 'desktop-job' @((Join-Path $repository 'CxdecExtractorLoader/DesktopJob.cpp')) @('user32.lib')
        Invoke-Checked '.\desktop-job.exe' @()
        $workspaceSources = @('Common/path.cpp', 'CxdecExtractorLoader/YuaExtractWorkspace.cpp',
            'CxdecExtractorLoader/DesktopWorkspace.cpp', 'CxdecExtractorLoader/WorkspaceProbeService.cpp') |
            ForEach-Object { Join-Path $repository $_ }
        Build-Test 'workspace-probe' $workspaceSources
        Invoke-Checked '.\workspace-probe.exe' @()

        Write-Host 'Desktop settings'
        Build-Test 'desktop-settings' @((Join-Path $repository 'CxdecExtractorLoader/DesktopSettings.cpp'))
        Invoke-Checked '.\desktop-settings.exe' @((Join-Path $work 'settings'))

        if ($DesktopOnly) { return }

        Write-Host 'Host session lifecycle'
        Build-Test 'host-lifecycle' @() @('advapi32.lib', 'user32.lib')
        $fixture = Join-Path $work 'fixture.xp3'
        New-Item -ItemType File -Path $fixture | Out-Null
        foreach ($mode in @('pre-cancel', 'late-start', 'old-message', 'disconnect', 'process-exit', 'rejected')) {
            Invoke-Checked '.\host-lifecycle.exe' @($fixture, $mode)
        }

        Write-Host 'Managed child pipe'
        Push-Location -LiteralPath $child
        try {
            Invoke-Checked $cl ($compilerOptions + @('/LD', (Join-Path $PSScriptRoot 'fake-core.cpp'),
                '/Fe:CxdecExtractor.dll', '/link', "/DEF:$(Join-Path $PSScriptRoot 'fake-core.def')"))
            Build-Test 'child-pipe' @()
            Invoke-Checked '.\child-pipe.exe' @()
        }
        finally { Pop-Location }

        Write-Host 'Extraction cancellation and output contention'
        $coreObjects = @('ExtractCore', 'directory', 'encoding', 'file', 'log', 'path', 'pe',
            'stringhelper', 'util', 'tp_stub') | ForEach-Object { Join-Path $coreObj "$_.obj" }
        Build-Test 'core-cancel' $coreObjects @('/LTCG', 'advapi32.lib', 'ole32.lib', 'user32.lib', 'shell32.lib', 'shlwapi.lib')
        Invoke-Checked '.\core-cancel.exe' @()

        Write-Host 'Restore queue cancellation'
        Build-Test 'restore-stop' @() @('comctl32.lib', 'shell32.lib', 'user32.lib', 'gdi32.lib')
        Invoke-Checked '.\restore-stop.exe' @()
    }
    finally { Pop-Location }
}
finally {
    foreach ($entry in $savedEnvironment.GetEnumerator()) {
        [Environment]::SetEnvironmentVariable($entry.Key, $entry.Value, 'Process')
    }
    if ($KeepWork) {
        Write-Host "Test work directory: $work"
    }
    else {
        $resolved = (Resolve-Path -LiteralPath $work).Path
        if ($resolved -eq [IO.Path]::GetFullPath($work)) {
            Remove-Item -LiteralPath $resolved -Recurse -Force
        }
    }
}
