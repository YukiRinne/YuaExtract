$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '../../scripts/release-common.ps1')

$tag = 'v0.0.1'
$archive = "YuaExtract-$tag.zip"
$temp = (Resolve-Path -LiteralPath ([IO.Path]::GetTempPath())).ProviderPath.TrimEnd('\', '/')
$work = Join-Path $temp ('yua-release-test-' + [Guid]::NewGuid().ToString('n'))
$output = Join-Path $work $tag
$stage = Join-Path $work '.release-test'

function New-TestRelease([string]$Path, [string]$Text) {
    $asset = Join-Path $Path 'app/shell/assets/test.txt'
    [void][IO.Directory]::CreateDirectory((Split-Path -Parent $asset))
    [IO.File]::WriteAllText($asset, $Text)
    $zip = Join-Path $Path $archive
    [IO.File]::WriteAllText($zip, 'simulated archive')
    @{
        schema = 'yuaextract.release.v1'
        version = $tag
        appDirectory = 'app'
        archive = $archive
        archiveSHA256 = (Get-FileHash -LiteralPath $zip).Hash
        fileCount = 1
        files = @(@{ relativePath = 'shell/assets/test.txt'; sha256 = (Get-FileHash -LiteralPath $asset).Hash })
    } | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $Path 'artifact-manifest.json') -Encoding UTF8
}

try {
    New-TestRelease $stage 'old'
    Move-StagedDirectory $stage $output -ReleaseTag $tag
    Assert-ReplaceableRelease $output $tag
    New-TestRelease $stage 'new'
    Move-StagedDirectory $stage $output -ReleaseTag $tag
    $asset = Join-Path $output 'app/shell/assets/test.txt'
    if ([IO.File]::ReadAllText($asset) -cne 'new') { throw 'Clean replacement failed.' }

    $zip = Join-Path $output $archive
    $manifest = Join-Path $output 'artifact-manifest.json'
    $existing = [pscustomobject]@{
        name = $archive
        state = 'uploaded'
        digest = 'sha256:' + (Get-FileHash -LiteralPath $zip).Hash.ToLowerInvariant()
    }
    $missing = @(Get-MissingReleaseAssets -Paths @($zip, $manifest) -Assets @($existing))
    if ($missing.Count -ne 1 -or $missing[0] -cne $manifest) { throw 'Expected only the missing manifest.' }
    if (@(Get-MissingReleaseAssets -Paths @($zip) -Assets @($existing)).Count) { throw 'Expected a clean retry.' }
    $existing.digest = 'sha256:' + ('0' * 64)
    try {
        Get-MissingReleaseAssets -Paths @($manifest, $zip) -Assets @($existing)
        throw 'Unexpectedly accepted a different archive.'
    }
    catch {
        if (-not $_.Exception.Message.Contains("'$archive' differs")) { throw }
    }

    foreach ($relative in 'notes.txt', 'app/settings.ini', 'app/empty', 'app/shell/assets/test.txt', $archive) {
        New-TestRelease $stage 'next'
        Assert-ReplaceableRelease $output $tag
        $extra = Join-Path $output $relative
        if ($relative -eq 'app/empty') { [void][IO.Directory]::CreateDirectory($extra) }
        else { [IO.File]::WriteAllText($extra, 'own') }
        try {
            Move-StagedDirectory $stage $output -ReleaseTag $tag
            throw "Unexpectedly replaced $relative"
        }
        catch {
            if (-not $_.Exception.Message.Contains("'$relative' was added or modified")) { throw }
        }
        if ($relative -eq 'app/empty') {
            if (-not [IO.Directory]::Exists($extra)) { throw 'Lost empty directory.' }
        }
        elseif ([IO.File]::ReadAllText($extra) -cne 'own') { throw "Lost changes in $relative" }
        if ([IO.File]::ReadAllText($asset) -ceq 'next') { throw 'Unexpectedly installed staged files.' }
        Remove-StageDirectory $output $work
        New-TestRelease $output 'new'
    }
    Write-Host 'Release data preservation tests passed.'
}
finally { Remove-StageDirectory $work $temp }
