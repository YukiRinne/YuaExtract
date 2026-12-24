# YuaExtract shell

WebView2 front-end shell for [YuaExtract](https://github.com/YukiRinne/YuaExtract). Chinese-first UI with an English toggle. The mock backend is available in development and demo builds. Production builds require the native WebView2 host and show a diagnostic page when it is absent.

## Run

From the `yua-shell` directory (Node.js 22):

```powershell
npm ci
node node_modules/vite/bin/vite.js --host 127.0.0.1 --port 5173
```

Type checking and production build:

```powershell
node node_modules/typescript/bin/tsc --noEmit
node node_modules/vite/bin/vite.js build
```

Direct Node commands also work in Windows project paths containing `&`, where `npm run` command shims can fail. For the complete native build and versioned package, run `./scripts/build.ps1` from the repository root.

## Screenshots

The script starts and closes its own demo server and browser. It uses `__YUA_SHOT__` to select scenes, and saves 1440×900 images under `shots/<label>/`. No separate preview server is needed.

```powershell
node node_modules/playwright/cli.js install chromium # once
node scripts/shots.mjs v1                          # all scenes
node scripts/shots.mjs local home-loaded batch-extractor settings
```

Set `YUA_BROWSER_CHANNEL=msedge` to use installed Edge, or `YUA_BROWSER_EXECUTABLE` to an explicit browser executable. Production `vite preview` intentionally cannot be used for mock screenshots; query parameters do not enable the mock in production.

## Regression tests

```powershell
node tests/run.mjs
```

The suite starts isolated servers, exercises the WebView2 message path with a host stub, and checks production resources and the no-host diagnostic. These tests do not inject a real game. Native synthetic tests are in `../tests/native/`.

## Bridge

See [BRIDGE.md](BRIDGE.md) and `src/bridge.ts` / `src/types.ts`. The C++ loader should host `dist/` and speak JSON over `chrome.webview`.
