Set-StrictMode -Version Latest

function Get-LocalPath([string]$Path) {
    $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Path)
}

function Get-ProductVersion([string]$Repository) {
    $header = Get-Content -LiteralPath (Join-Path $Repository 'Common/ProductVersion.h') -Raw
    $pattern = '(?m)^\s*#define\s+YUA_PRODUCT_VERSION\(F\)\s+F\((\d+),\s*(\d+),\s*(\d+)\)\s*$'
    $matches = [regex]::Matches($header, $pattern)
    if ($matches.Count -ne 1) { throw 'Common/ProductVersion.h must define one YUA_PRODUCT_VERSION(F).' }
    $parts = 1..3 | ForEach-Object { $matches[0].Groups[$_].Value }
    $parts -join '.'
}

function Assert-NoReparsePoint([string]$Path) {
    $item = Get-Item -LiteralPath $Path -Force
    if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) {
        throw "Reparse point is not permitted in build output: $Path"
    }
}

function Get-ShellFiles([string]$Dist) {
    if (-not (Test-Path -LiteralPath $Dist -PathType Container)) {
        throw "Frontend build missing: $Dist. Build the production shell first."
    }
    Assert-NoReparsePoint $Dist
    foreach ($name in 'index.html', 'brand/ameto.png', 'brand/yua.png') {
        $path = Join-Path $Dist $name
        if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { throw "Missing frontend file: $path" }
    }
    foreach ($folder in 'assets', 'brand') {
        $path = Join-Path $Dist $folder
        if (-not (Test-Path -LiteralPath $path -PathType Container)) { throw "Missing frontend directory: $path" }
        Assert-NoReparsePoint $path
    }
    $indexPath = Join-Path $Dist 'index.html'
    Assert-NoReparsePoint $indexPath
    $index = Get-Content -LiteralPath $indexPath -Raw -Encoding UTF8
    $references = [regex]::Matches($index, '(?:src|href)="(\./[^"]+)"')
    $hasScript = $false
    foreach ($reference in $references) {
        $relative = $reference.Groups[1].Value.Substring(2)
        if ($relative -notmatch '^(assets|brand)/[a-zA-Z0-9][a-zA-Z0-9._/-]*$' -or
            ($relative.Split('/') -contains '..') -or
            -not (Test-Path -LiteralPath (Join-Path $Dist $relative) -PathType Leaf)) {
            throw "Invalid or missing frontend reference in index.html: $relative"
        }
        if ($relative -match '^assets/.+\.js$') { $hasScript = $true }
    }
    if (-not $hasScript) { throw "Missing frontend script reference in $indexPath." }
    $hasDiagnostic = $false
    $shellFiles = [Collections.Generic.List[string]]::new()
    $shellFiles.Add('index.html')
    foreach ($folder in 'assets', 'brand') {
        $files = @(Get-ChildItem -LiteralPath (Join-Path $Dist $folder) -Force -Recurse)
        foreach ($file in $files) {
            if ($file.Attributes -band [IO.FileAttributes]::ReparsePoint) {
                throw "Reparse point is not permitted in the frontend: $($file.FullName)"
            }
            if ($file.PSIsContainer) { continue }
            if ($file.Extension -in '.map', '.pdb', '.lib', '.exp', '.zip', '.exe', '.dll') {
                throw "Unexpected frontend file: $($file.FullName)"
            }
            if ($file.Extension -eq '.js') {
                $script = Get-Content -LiteralPath $file.FullName -Raw -Encoding UTF8
                foreach ($demoMarker in '__YUA_SHOT__', 'yua-host-request', 'attachMockBackend') {
                    if ($script.Contains($demoMarker)) {
                        throw "Demo frontend cannot be packaged: $($file.FullName) contains $demoMarker."
                    }
                }
                if ($script.Contains('Host bridge unavailable')) { $hasDiagnostic = $true }
            }
            $shellFiles.Add($file.FullName.Substring($Dist.Length + 1).Replace('\', '/'))
        }
    }
    if (-not $hasDiagnostic) { throw 'Production frontend is missing the no-host diagnostic.' }
    $shellFiles
}

function Get-MissingReleaseAssets([string[]]$Paths, [object[]]$Assets) {
    $missing = @()
    foreach ($path in $Paths) {
        $name = Split-Path -Leaf $path
        $found = @($Assets | Where-Object { $_.name -ceq $name })
        if ($found.Count -eq 0) {
            $missing += $path
            continue
        }
        $hash = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash
        if ($found.Count -ne 1 -or $found[0].state -ne 'uploaded' -or $found[0].digest -ne "sha256:$hash") {
            throw "Existing release asset '$name' differs or could not be verified."
        }
    }
    return $missing
}

function Assert-ReplaceableRelease([string]$Path, [string]$Tag) {
    if (-not (Test-Path -LiteralPath $Path)) { return }
    Assert-NoReparsePoint $Path
    $manifestPath = Join-Path $Path 'artifact-manifest.json'
    if (-not (Test-Path -LiteralPath $manifestPath -PathType Leaf)) {
        throw "Refusing to replace an output without a release manifest: $Path"
    }
    Assert-NoReparsePoint $manifestPath
    $previous = Get-Content -LiteralPath $manifestPath -Raw -Encoding UTF8 | ConvertFrom-Json
    $archive = "YuaExtract-$Tag.zip"
    if (-not $previous -or $previous.schema -cne 'yuaextract.release.v1' -or $previous.version -cne $Tag -or
        $previous.appDirectory -cne 'app' -or $previous.archive -cne $archive -or
        $previous.archiveSHA256 -notmatch '^[0-9a-f]{64}$' -or
        -not $previous.files -or $previous.fileCount -ne $previous.files.Count) {
        throw "Existing output was not produced by this packager for $Tag ($Path)."
    }

    # Derive allowed directories from the old manifest, including parents of nested assets.
    $directories = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    [void]$directories.Add('app')
    $hashes = [Collections.Generic.Dictionary[string,string]]::new([StringComparer]::Ordinal)
    $hashes.Add($archive, $previous.archiveSHA256)
    foreach ($file in $previous.files) {
        $parts = $file.relativePath.Split('/')
        if ($parts -contains '' -or $parts -contains '.' -or $parts -contains '..' -or
            $file.relativePath -match '[\\:]' -or $file.sha256 -notmatch '^[0-9a-f]{64}$') {
            throw "Invalid file entry in $manifestPath"
        }
        $directory = 'app'
        for ($i = 0; $i -lt $parts.Length - 1; $i++) {
            $directory += '/' + $parts[$i]
            [void]$directories.Add($directory)
        }
        $hashes.Add("app/$($file.relativePath)", $file.sha256)
    }

    # Only open files actually found under the release, never paths supplied by the manifest.
    foreach ($item in Get-ChildItem -LiteralPath $Path -Force -Recurse) {
        $relative = $item.FullName.Substring($Path.Length + 1).Replace('\', '/')
        if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) {
            throw "Reparse point inside $Tag output: $relative"
        }
        if ($item.PSIsContainer) {
            if ($directories.Contains($relative)) { continue }
        }
        elseif ($relative -ceq 'artifact-manifest.json') { continue }
        elseif ($hashes.ContainsKey($relative) -and
            (Get-FileHash -LiteralPath $item.FullName -Algorithm SHA256).Hash -eq $hashes[$relative]) { continue }
        throw "Refusing to replace $Tag because '$relative' was added or modified. Move it out of the release directory before rebuilding."
    }
}

function Remove-StageDirectory([string]$Path, [string]$Parent) {
    $full = [IO.Path]::GetFullPath($Path)
    if (-not [string]::Equals([IO.Path]::GetDirectoryName($full), $Parent, [StringComparison]::OrdinalIgnoreCase)) {
        throw "Staging directory escaped its output directory: $full"
    }
    if (Test-Path -LiteralPath $full -PathType Container) {
        Assert-NoReparsePoint $full
        if (Get-ChildItem -LiteralPath $full -Force -Recurse -Attributes ReparsePoint) {
            throw "Reparse point inside staging directory: $full"
        }
        Remove-Item -LiteralPath $full -Recurse -Force
    }
}

function Move-StagedDirectory([string]$Stage, [string]$Destination, [string]$ReleaseTag) {
    $stagedPath = [IO.Path]::GetFullPath($Stage)
    $destinationPath = [IO.Path]::GetFullPath($Destination)
    $parent = [IO.Path]::GetDirectoryName($destinationPath)
    if (-not [string]::Equals([IO.Path]::GetDirectoryName($stagedPath), $parent, [StringComparison]::OrdinalIgnoreCase)) {
        throw "Staging directory must be a sibling of $destinationPath."
    }
    $backup = Join-Path $parent ('.previous-' + [Guid]::NewGuid().ToString('n'))
    if (Test-Path -LiteralPath $destinationPath) {
        if (-not (Test-Path -LiteralPath $destinationPath -PathType Container)) {
            throw "Output path is not a directory: $destinationPath"
        }
        Assert-NoReparsePoint $destinationPath
        if (Get-ChildItem -LiteralPath $destinationPath -Force -Recurse -Attributes ReparsePoint) {
            throw "Reparse point inside output directory: $destinationPath"
        }
        [IO.Directory]::Move($destinationPath, $backup)
    }
    try {
        # Recheck the isolated old tree in case a user saved files during packaging.
        if ($ReleaseTag) { Assert-ReplaceableRelease $backup $ReleaseTag }
        [IO.Directory]::Move($stagedPath, $destinationPath)
    }
    catch {
        if (Test-Path -LiteralPath $backup) {
            if (Test-Path -LiteralPath $destinationPath) {
                throw "Output was recreated during replacement. Previous contents preserved at $backup."
            }
            [IO.Directory]::Move($backup, $destinationPath)
        }
        throw
    }
    Remove-StageDirectory $backup $parent
}
