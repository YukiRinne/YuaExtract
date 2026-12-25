# Run from an interactive Windows session with WebView2 Runtime installed.
[CmdletBinding()]
param([string]$AppDir)

$ErrorActionPreference = 'Stop'
if (!$AppDir) {
    $repository = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../..')).Path
    . (Join-Path $repository 'scripts/release-common.ps1')
    $version = Get-ProductVersion $repository
    $AppDir = Join-Path $repository "Release/v$version/app"
}
$AppDir = (Resolve-Path -LiteralPath $AppDir).Path
$sourceExe = Join-Path $AppDir 'YuaExtract.exe'
$sourceShell = Join-Path $AppDir 'shell'
if (!(Test-Path -LiteralPath $sourceExe -PathType Leaf) -or
    !(Test-Path -LiteralPath (Join-Path $sourceShell 'index.html') -PathType Leaf)) {
    throw "Expected YuaExtract.exe and shell/index.html in $AppDir."
}

if (!('YuaDesktopSmoke' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Text;

public static class YuaDesktopSmoke {
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    static extern IntPtr FindWindowEx(IntPtr parent, IntPtr after, string className, string title);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr window, out uint process);
    [DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr parent, int id);
    [DllImport("user32.dll")] static extern IntPtr GetWindow(IntPtr window, int command);
    [DllImport("user32.dll")] static extern bool PostMessageW(IntPtr window, uint message, int wParam, IntPtr lParam);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    static extern IntPtr SendMessageTimeout(IntPtr window, uint message, int wParam, StringBuilder text,
                                           int flags, int timeout, out IntPtr result);

    public static IntPtr Find(int process, string className, IntPtr parent) {
        IntPtr window = IntPtr.Zero;
        while ((window = FindWindowEx(parent, window, className, null)) != IntPtr.Zero) {
            uint owner;
            GetWindowThreadProcessId(window, out owner);
            if (owner == process) return window;
        }
        return IntPtr.Zero;
    }

    public static string Text(IntPtr window) {
        var buffer = new StringBuilder(1024);
        IntPtr result;
        if (SendMessageTimeout(window, 0x000D, buffer.Capacity, buffer, 2, 3000, out result) == IntPtr.Zero)
            throw new Exception("WM_GETTEXT timed out");
        return buffer.ToString();
    }

    public static void EditTarget(IntPtr main, string path) {
        IntPtr edit = GetDlgItem(main, 4021), result;
        if (SendMessageTimeout(edit, 0x000C, 0, new StringBuilder(path), 2, 3000, out result) == IntPtr.Zero ||
            result == IntPtr.Zero || !PostMessageW(main, 0x0111, (0x0200 << 16) | 4021, edit))
            throw new Exception("Failed to update target and notify EN_KILLFOCUS");
    }

    public static void DismissError(IntPtr main, IntPtr dialog) {
        // MessageBox can use different button IDs on different Windows versions.
        if (main == IntPtr.Zero || GetWindow(dialog, 4) != main || Text(dialog) != "YuaExtract" ||
            !PostMessageW(dialog, 0x0010, 0, IntPtr.Zero))
            throw new Exception("Unexpected desktop dialog");
    }

    public static void Close(IntPtr window) {
        if (!PostMessageW(window, 0x0010, 0, IntPtr.Zero)) throw new Exception("WM_CLOSE failed");
    }
}
'@
}

# Delay subscription until startup events have drained. Only the second page may close the
# host, and only after both pages actually received all five snapshots from native code.
function New-ReloadPage([switch]$DuplicateReady) {
    $repeat = if ($DuplicateReady) { 'true' } else { 'false' }
    $page = @'
<!doctype html><meta charset="utf-8"><script>
setTimeout(() => {
    const bridge = window.chrome.webview;
    const received = new Set();
    const repeat = REPEAT_READY;
    const secondPage = !!sessionStorage.loaded;
    let saving = false;
    let receipts = 0;
    const send = (type, fields = {}) => bridge.postMessage({ type, ...fields, protocolVersion: 1, id: type });
    bridge.addEventListener("message", function onMessage({data}) {
        const source = secondPage || saving ? "updated" : "original";
        if (data.type === "hello" && data.info?.product === "YuaExtract" &&
            data.info.downloadSources?.[0]?.name === source) received.add("hello");
        if (data.type === "downloadSources" && data.sources?.[0]?.name === "updated") ++receipts;
        if (!received.has("hello") && !(saving && !repeat)) return;
        if (data.type === "workspace" && data.workspace?.exe?.endsWith("\\initial.exe")) received.add("workspace");
        if (data.type === "library" && Array.isArray(data.entries)) received.add("library");
        if (data.type === "uiSync" && data.patch?.mode === "classic" &&
            data.patch?.draftMeta?.title === "initial") received.add("uiSync");
        if (data.type === "batch") received.add("batch");
        if (secondPage) {
            if (received.size !== 5 || receipts !== 0) return;
            bridge.removeEventListener("message", onMessage);
            send("windowControl", { action: "close" });
        } else if (!saving && received.size === 5) {
            saving = true;
            received.clear();
            send("saveDownloadSources", { sources: [{ name: "updated", prefix: "", enabled: true }] });
            // A same-page ready must preserve the pending receipt AND resend all five snapshots.
            if (repeat) send("ready");
        } else if (saving && receipts === 1 && (!repeat || received.size === 5)) {
            bridge.removeEventListener("message", onMessage);
            sessionStorage.loaded = "yes";
            location.reload();
        }
    });
    send("ready");
}, 250);
</script>
'@
    return $page.Replace('REPEAT_READY', $repeat)
}

# The first page receives a mode acknowledgement. The next page never subscribes.
$failedReloadPage = @'
<!doctype html><meta charset="utf-8"><script>
if (!sessionStorage.changed) {
    const bridge = window.chrome.webview;
    bridge.addEventListener("message", ({data}) => {
        if (data.type === "hello") {
            bridge.postMessage({type: "setMode", mode: "extension", protocolVersion: 1, id: "mode"});
        }
        if (data.type === "uiSync" && data.patch?.mode === "extension") {
            sessionStorage.changed = "yes";
            location.reload();
        }
    });
    bridge.postMessage({type: "ready", protocolVersion: 1, id: "ready"});
}
</script>
'@

function Test-LegacyTarget($MainWindow, $Directory) {
    $edit = [YuaDesktopSmoke]::GetDlgItem($MainWindow, 4021)
    foreach ($name in 'first', 'second') {
        $folder = New-Item -ItemType Directory -Path (Join-Path $Directory "$name workspace")
        $target = (New-Item -ItemType File -Path (Join-Path $folder.FullName "$name.exe")).FullName
        [YuaDesktopSmoke]::EditTarget($MainWindow, $target)
        $timer = [Diagnostics.Stopwatch]::StartNew()
        while (![YuaDesktopSmoke]::Text($MainWindow).EndsWith(" - $name.exe")) {
            if ($timer.ElapsedMilliseconds -gt 3000) { throw "Stale caption after editing $target." }
            Start-Sleep -Milliseconds 25
        }
        if ([YuaDesktopSmoke]::Text($edit) -cne $target) { throw "Stale target after editing $target." }
    }
}

function Test-Desktop([string]$Name, [string]$Expected) {
    Write-Host "Desktop smoke: $Name"
    $dir = (New-Item -ItemType Directory -Path (Join-Path $work $Name)).FullName
    Copy-Item -LiteralPath $sourceExe -Destination $dir
    $shell = Join-Path $dir 'shell'
    $reload = $Name -in 'reload', 'duplicate-ready'
    if ($reload -or $Name -in 'timeout', 'reload-timeout', 'early-close') {
        New-Item -ItemType Directory -Path $shell | Out-Null
        $page = switch ($Name) {
            'reload' { New-ReloadPage }
            'duplicate-ready' { New-ReloadPage -DuplicateReady }
            'reload-timeout' { $failedReloadPage }
            default { '<!doctype html><title>No handshake</title>' }
        }
        [IO.File]::WriteAllText((Join-Path $shell 'index.html'), $page)
    } elseif ($Name -ne 'missing') {
        Copy-Item -LiteralPath $sourceShell -Destination $shell -Recurse
    }
    $config = Join-Path $dir 'YuaExtract.ini'
    if ($reload) {
        $ini = "[other]`nuser=preserve`n[online]`nsource_count=1`nsource_0_name=original`nsource_0_prefix=`nsource_0_enabled=1`n"
        [IO.File]::WriteAllText($config, $ini, [Text.Encoding]::Unicode)
    } elseif ($Name -eq 'environment') {
        [IO.File]::WriteAllBytes($config, [byte[]](255, 254, 20))
    }

    $start = [Diagnostics.ProcessStartInfo]::new((Join-Path $dir 'YuaExtract.exe'))
    $start.WorkingDirectory = $dir
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.WindowStyle = 'Hidden'
    foreach ($key in @($start.EnvironmentVariables.Keys)) {
        if ($key -like 'WEBVIEW2_*') { $start.EnvironmentVariables.Remove($key) }
    }
    $start.EnvironmentVariables['WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS'] = '--disable-background-networking --disable-component-update --host-resolver-rules="MAP * ~NOTFOUND"'
    $start.EnvironmentVariables['YUA_LEGACY_WIN32'] = if ($Name -eq 'environment') { '1' } else { '0' }
    $start.EnvironmentVariables.Remove('YUAEXT_ENDPOINT')
    $initial = $null
    if ($reload -or $Name -in 'timeout', 'reload-timeout', 'command') {
        $initial = (New-Item -ItemType File -Path (Join-Path $dir 'initial.exe')).FullName
        if ($Name -eq 'command') { $start.ArgumentList.Add('--legacy-win32') }
        $start.ArgumentList.Add($initial)
    }

    $logPath = Join-Path $dir 'Log/YuaExtract.log'
    $fallback = $Name -in 'missing', 'timeout', 'reload-timeout'
    $dismissed = [IntPtr]::Zero
    $sawWebHost = $false
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $process = [Diagnostics.Process]::Start($start)
    try {
        while (!$process.HasExited) {
            if ($timer.Elapsed.TotalSeconds -gt 40) { throw "Timed out waiting for $Name." }
            $main = [YuaDesktopSmoke]::Find($process.Id, 'YuaExtractMainWindow', [IntPtr]::Zero)
            $popup = [YuaDesktopSmoke]::Find($process.Id, '#32770', [IntPtr]::Zero)
            if ($popup -ne [IntPtr]::Zero) {
                if (!$fallback) { throw "Unexpected dialog during $Name." }
                if ($popup -ne $dismissed -and [YuaDesktopSmoke]::Text($popup) -ceq 'YuaExtract') {
                    # The 15s handshake deadline applies to both startup and reload.
                    if ($Name -in 'timeout', 'reload-timeout' -and $timer.Elapsed.TotalSeconds -lt 14) {
                        throw "Premature fallback during $Name."
                    }
                    if ($dismissed -ne [IntPtr]::Zero) { throw 'Repeated fallback dialog.' }
                    [YuaDesktopSmoke]::DismissError($main, $popup)
                    $dismissed = $popup
                }
            } elseif ($main -ne [IntPtr]::Zero) {
                $web = [YuaDesktopSmoke]::Find($process.Id, 'YuaExtractWebHostWindow', $main) -ne [IntPtr]::Zero
                $sawWebHost = $sawWebHost -or $web
                if ($Name -eq 'early-close' -and $web) { break }
                if ($Expected -and (Test-Path -LiteralPath $logPath) -and
                    ([string](Get-Content -LiteralPath $logPath -Raw -Encoding utf8)).Contains("[desktop] $Expected") -and
                    (!$fallback -or $dismissed -ne [IntPtr]::Zero)) {
                    if ($web -ne ($Name -eq 'production')) { throw "Incorrect WebView2 host state for $Name." }
                    foreach ($id in 4001, 4021, 4032, 4083) {
                        $exists = [YuaDesktopSmoke]::GetDlgItem($main, $id) -ne [IntPtr]::Zero
                        if ($exists -eq $web) { throw "Incorrect legacy control $id for $Name." }
                    }
                    if ($Name -in 'timeout', 'reload-timeout' -and !$sawWebHost) {
                        throw 'Missing web host before delayed fallback.'
                    }
                    if ($initial -and [YuaDesktopSmoke]::Text([YuaDesktopSmoke]::GetDlgItem($main, 4021)) -cne $initial) {
                        throw "The initial target was lost during $Name."
                    }
                    if ($Name -eq 'reload-timeout' -and
                        ![YuaDesktopSmoke]::Text([YuaDesktopSmoke]::GetDlgItem($main, 4050)).Contains('Hash')) {
                        throw 'The selected mode was lost during fallback.'
                    }
                    if (!$web) { Test-LegacyTarget $main $dir }
                    break
                }
            }
            Start-Sleep -Milliseconds 20
        }
        if (!$reload) {
            if ($process.HasExited) { throw "Unexpected exit during $Name." }
            [YuaDesktopSmoke]::Close($main)
        }
        if (!$process.WaitForExit(7000) -or $process.ExitCode -ne 0) { throw "Unclean exit during $Name." }
        $log = [IO.File]::ReadAllText($logPath)
        $failures = [regex]::Matches($log, '\[desktop\] fallback ').Count
        if ($failures -ne [int]$fallback) { throw "Unexpected fallback count $failures during $Name." }
        if (!$log.Contains("[desktop] config $config")) { throw 'Wrong settings path.' }
        if ($Name -eq 'environment' -and (!$log.Contains('[desktop] config-read-failed') -or
            [BitConverter]::ToString([IO.File]::ReadAllBytes($config)) -ne 'FF-FE-14')) {
            throw 'Invalid settings were overwritten or not diagnosed.'
        }
        if ($reload) {
            $saved = [IO.File]::ReadAllLines($config)
            if ($saved -cnotcontains 'user=preserve' -or $saved -cnotcontains 'source_0_name=updated' -or
                $saved -ccontains 'source_0_name=original') {
                throw 'Saving sources failed to replace the old value or preserve unrelated keys.'
            }
        }
        $expectedReady = switch ($Name) {
            { $reload } { 2 }
            'reload-timeout' { 1 }
            'production' { 1 }
            default { 0 }
        }
        $ready = [regex]::Matches($log, '\[desktop\] web-ready').Count
        if ($ready -ne $expectedReady) {
            throw "Expected $expectedReady handshake(s) during $Name, saw $ready."
        }
        Write-Host "PASS $Name, handshakes=$ready, fallbacks=$failures, exit 0"
    } catch {
        if (Test-Path -LiteralPath $logPath) { Get-Content -LiteralPath $logPath -Encoding utf8 -Tail 12 | Out-Host }
        throw
    } finally {
        if (!$process.HasExited) { $process.Kill(); $process.WaitForExit(5000) | Out-Null }
        $process.Dispose()
    }
}

$work = Join-Path ([IO.Path]::GetTempPath()) ('yua-desktop-' + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $work | Out-Null
try {
    Test-Desktop 'command' 'legacy-forced'
    Test-Desktop 'environment' 'legacy-forced'
    Test-Desktop 'missing' 'fallback missing-shell'
    Test-Desktop 'production' 'web-ready'
    Test-Desktop 'reload'
    Test-Desktop 'duplicate-ready'
    Test-Desktop 'early-close'
    Test-Desktop 'timeout' 'fallback ready-timeout'
    Test-Desktop 'reload-timeout' 'fallback ready-timeout'
} finally {
    # WebView2 may keep profile files open briefly after the host has exited.
    $resolved = (Resolve-Path -LiteralPath $work).Path
    if ($resolved -ne [IO.Path]::GetFullPath($work)) { throw "Unexpected test directory: $resolved" }
    for ($attempt = 0; $attempt -lt 50; ++$attempt) {
        try {
            Remove-Item -LiteralPath $resolved -Recurse -Force -ErrorAction Stop
            break
        } catch {
            if ($attempt -eq 49) { throw }
            Start-Sleep -Milliseconds 200
        }
    }
}
