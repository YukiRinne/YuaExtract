# YuaExtract WebView2 bridge

The shell exchanges `HostRequest` and `HostEvent` objects with the Win32 loader through `window.chrome.webview`.
Development, demo and test builds can use `src/mock/backend.ts` when WebView2 is missing. Production builds show a no-host diagnostic.

## Transport

```
UI  →  chrome.webview.postMessage({ ...command, protocolVersion: 1 })
C++ →  webview.PostWebMessageAsJson(JSON_UTF16(HostEvent))
```

Components send a `HostPayload` containing `type` and the action fields. The store adds a string `id` to form a `HostCommand`. Both transports add `protocolVersion: 1` to form the `HostRequest`. Pass the plain object to WebView2, which serializes it once. The native reader checks the request type, limits the ID to 1–64 UTF-16 code units and caps the serialized request at 262,144 UTF-8 bytes.

Subscribe before sending `ready`. Every handshake, including a page reload, resets snapshot deduplication and sends `hello`, `batch`, `workspace`, `library` and the complete `uiSync.patch`. Subsequent events carry state changes independently of request IDs.

The full `HostUiState` contains `mode`, `selectedPublisher`, `selectedTitle`, `sourceOverride`, `testOverride`, `draftMeta`, `lastAction` and `dryRunNote`. Missing fields in a partial patch keep their previous values. A `null` selection clears the corresponding field, and an empty string clears a directory override. The shell accepts navigation only as a single-field patch such as `{ "tab": "home" }` or `{ "logOpen": false }`. This preserves the current tab and log drawer when older hosts include navigation in a business snapshot.

The TypeScript definitions live in [src/types.ts](src/types.ts). The native and shell tests share [message samples](tests/protocol.samples.mjs). From the repository root, run `node yua-shell/tests/protocol.test.mjs` for the contract checks or `node yua-shell/tests/run.mjs` for the contract and browser suites.

## Requests the C++ side must handle

| type | When the UI sends it | Expected host work | Events to push |
|---|---|---|---|
| `ready` | Every page subscription, including reload | Reset snapshot deduplication and send the current state | `hello`, `batch`, `workspace`, `library`, `uiSync` |
| `browseExe` | 「选择」 | Native open-file dialog (`*.exe`) | `picked {kind:exe}` + `workspace` |
| `setTarget` | Drop, type or clear a path | Validate the target and select its workspace. An empty `path` clears the target. | `workspace`, `uiSync` |
| `setMode` | Mode pills | Confirm the effective mode, including on rejection | `uiSync` with `mode` |
| `selectExtension` | Publisher / title lists | Confirm the effective selection after refreshing the list or rejecting a change | `uiSync` with `selectedPublisher` and `selectedTitle` |
| `runStep` | 步骤 1/2/3 | Mode-dependent (see below) | `job`, `overlayHint`, `log`, `workspace` |
| `checkStatus` | 检查状态 | Probe output dirs / mapping counts | `workspace`, `toast` |
| `openWorkspace` / `openRestoreDir` / `openRestoreReport` | Aux buttons | `ShellExecute` the path | `toast` on failure |
| `cleanDirs` | 清理目录 | Delete Extractor / Hash / Restore outputs when idle | `workspace`, `toast` |
| `cancelJob` | 取消 | Cooperative cancel of generate / static-table / dry-run / online | `job {cancelling→idle}` |
| `generateSet` | 生成当前游戏扩展集 | Merge mapping logs → `rules.int` | `job`, `log` |
| `saveMeta` | 编辑信息 OK | Store publisher/title/contributor/version/date/comment | `uiSync` with the accepted `draftMeta`, `toast` |
| `dryRunSet` | 测试当前扩展集 | Read-only restore projection | `job` |
| `installSet` | 安装到扩展集库 | Copy archive into `ExtensionLibrary\<会社>\<作品>\` | `library`, `toast` |
| `openDraftDir` / `openLibraryRoot` / `openSelectedSet` | Directory buttons | Explorer | `toast` on miss |
| `pickSourceDir` / `pickTestDir` | Choose or clear a directory override | Open the folder picker, or clear the override directly when `clear: true` | `picked` with kind `source` or `test` and the resulting path (empty after clearing) |
| `refreshLibrary` | 刷新列表 | Rescan library + manifest | `library` |
| `selfCheck` | 运行环境自检 | Seven read-only checks | `selfCheck` |
| `readNotes` | 扩展集留言 | Decode META comment (do not decode archive on every paint) | `notes` |
| `fetchIndex` | 拉取索引 | Fetches `catalog.json` (GitHub Releases, with `index.txt` compatibility fallback) via ordered HTTPS download sources (`gh-proxy.com` → `ghproxy.vip` → direct) | `remoteIndex` or error |
| `downloadRemote` | 下载并安装选中 | Downloads `.int` archive (bounded HTTPS-only redirects + source failover) → verifies sha256 against index → confirms on `local-richer` unless `force` → upserts library | `job`, `library`, `remoteIndex`, `toast` |
| `saveDownloadSources` / `resetDownloadSources` | 保存 / 恢复下载源 | Validates HTTPS prefixes and saves ordered mirror fallback chain to `YuaExtract.ini` | `downloadSources`, `toast` |
| `startRestore` | 还原窗口「开始」 | Offline restore via hidden `YuaRestoreWindow` engine, N threads, optional keep/infer | `restoreTasks`, `job`, `workspace` |
| `stopRestore` | Close / abort | Cooperative stop, keep copied files | `restoreTasks`, `job` |
| `startCollectDemo` / `stopGame` / `clearCollectFiles` / `openCollectDir` | Collect console | Game process control + mapping logs | `collect` |
| `enqueueXp3` | Batch picker / drop | Native multiselect or trusted WebView2 File objects; preserve full XP3 paths | `batch` |
| `startBatch` / `stopBatch` | Batch extractor window | Start a managed single-worker session / cancel after the current resource completes | `batch` |
| `openLegacy` | 原版功能 | Open upstream loader dialog (`extractor`/`dumper`/`hashRestore`/`keyStatic`/`repack`) | `overlayHint {legacy}` |
| `confirmReply` | The user answers a `hostConfirm` dialog | Echo its `action` with the boolean `accepted` decision | Depends on the action |
| `windowControl` | Titlebar drag / resize / min / max / close | Native Win32 window state & `WM_SYSCOMMAND` move/resize | — |
| `failDemo` | Screenshot / QA only | The production host rejects this request | `toast` |

### `runStep` semantics

**Mode `extension` (该作扩展集提取)**

1. Load selected `rules.int`, expand static tables into `StaticHash_Output` (no game launch). May prompt: extract static key → retry, or force unverified use.
2. Launch game + inject the original `CxdecExtractorUI.dll` dialog (same as classic step 1). The main shell's batch entry uses the separate managed flow described below.
3. Open restore window (`overlayHint: restore`) using `StaticHash_Output` as the map directory.

**Mode `studio` (该会社合集撞新作)** — reserved for phase 2. UI already disables the steps; host should no-op with an explanatory toast.

**Mode `classic` (传统动态模式)**

1. Anti-tamper precheck (`EnsureTargetReadyForLaunch`); auto-switch to `*_crack.exe` when produced; inject extractor UI.
2. Launch + inject `CxdecStringDumper.dll` with `CXDEC_HASH_COLLECT_ONLY=1`; `overlayHint: collect`.
3. Offline restore window using `StringHashDumper_Output` (+ every `*.lst`).

## Events the host should push

| type | Payload | Notes |
|---|---|---|
| `hello` | `info: HostInfo` | Product, paths, build fingerprint, online base + `defaultOnlineBase` + `downloadSources` |
| `downloadSources` | `{ sources: DownloadSource[] }` | Pushed after saving or resetting mirror sources |
| `workspace` | `workspace: WorkspaceSnapshot` | Target, dirs, readiness flags, attribution, restore rate |
| `library` | `entries: ExtensionEntry[]` | Installed archive metadata. Selection arrives in `uiSync`. |
| `remoteIndex` | items + base + optional error | Diff classes: `new` / `same` / `update` / `local-richer` |
| `job` | kind, status, 0–1 progress, text, error | Drives the shared progress rail |
| `log` | `entry` containing level, source, message, ts | The shell assigns the log ID. |
| `toast` | level, title, body | Transient |
| `restoreTasks` | `tasks`, `stats: RestoreStats` and optional `mining` | The shell clears the mining line when `mining` is absent or `null`. |
| `collect` | pid, uptime, two counters, two log tails | Tails may be last ~1000 lines |
| `batch` | tasks, stats, sessionId, batchId, state, busy, error, outputDir | Independent from `job`; `busy` remains true while interrupted writes may still be active |
| `selfCheck` | 7 items | Read-only; never mutate disk except a temp probe file that is deleted |
| `notes` | `text` and optional `contributor`, `version`, `date`, `comment` | The notes dialog displays `text`. |
| `picked` | kind + path | Dialog results |
| `overlayHint` | overlay id + open | Host asks the shell to show restore/collect/batch/legacy |
| `hostConfirm` | `action` + `title` + `body` + `ok` + `cancel` + optional `danger` | The shell displays the confirmation dialog and sends `confirmReply`. |
| `uiSync` | `patch: UiSyncPatch` | Host-confirmed state or an explicit navigation command. See [Transport](#transport). |

## Managed batch extraction

- `enqueueXp3 { names: [] }` opens the native multiselect picker. A drop sends `enqueueXp3 { names, fromDrop: true }` through `postMessageWithAdditionalObjects(message, File[])`. Names are preview text only; native code gets full paths from `ICoreWebView2File`. Missing File objects are rejected rather than guessed from names.
- `startBatch { outputDir: string }` has no thread setting. Extraction uses one worker. An empty string selects the game's default `Extractor_Output`; a relative path resolves under the selected game directory. A custom directory is an independent export and does not become the restore or cleanup workspace.
- The host validates paths, skips duplicates, rejects identical package basenames from different directories, and caps the queue at 128 packages. When no game is selected, starting may open the native target picker.
- States are `idle`, `preparing`, `running`, `cancelling`, `completed`, `failed`, `cancelled`, and `interrupted`. Progress comes from actual worker resource counts. Generic `job` events do not replace batch state. Target changes and conflicting writes are blocked while `busy` is true, including an interrupted session awaiting quiescence.
- `stopBatch` clears queued work and waits for the active resource to finish. Closing the overlay only hides it. Closing the application requests cancellation and keeps the host alive until writing stops. A terminal batch can retry the full selected queue.
- The host creates a current-user-only pipe, rejects remote clients, verifies the child PID, and passes the endpoint only to that child through `YUA_BATCH_PIPE`. `Common/BatchIpc.h` defines the bounded binary protocol. A quiescence event keeps host controls locked across a disconnected pipe until the worker stops or the child exits. A healthy child session can serve subsequent batches.

## Security notes (must stay on the C++ side)

- Online updates: Public HTTPS only (`OnlineHostPolicy` rejects `localhost`, `127.0.0.0/8`, `::1`, link-local, private, and reserved addresses before connecting on every hop; DNS-resolved `198.18.0.0/15`, `fc00::/18`, and `fdfe:dcba:9876::/64` TUN Fake-IP addresses are allowed for domain hosts while numeric literals remain blocked), bounded HTTPS-only redirects (`kMaxRedirects = 5`, no HTTP downgrade), ordered mirror failover, triple timeouts, size cap, sha256 must match the index/catalog, refuse on any container/CRC/digest failure with zero local writes.
- Never auto-load a downloaded archive; installing ≠ using. Attribution still happens on homepage mode-1 step 1.
- The archive stores names, not hash layers; the tool cannot prove names are “correct” — restore rate is the ground truth.

## Hosting the shell

Ship `dist/*` in `<LoaderDir>\shell\` next to `YuaExtract.exe`. `YuaWebViewBridge.inl` maps virtual host `https://yua.local/` to `<LoaderDir>\shell\` via `SetVirtualHostNameToFolderMapping` and navigates to `https://yua.local/index.html`. Production builds (`vite build`) tree-shake `src/mock/backend.ts` out of `shell/assets/`; if `window.chrome.webview` is absent in a production bundle, the UI fails closed.
