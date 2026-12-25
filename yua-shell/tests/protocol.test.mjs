import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { fileURLToPath } from 'node:url';
import { test } from 'node:test';
import ts from 'typescript';
import { createServer } from 'vite';
import { byType, events, navigation, requests } from './protocol.samples.mjs';

const root = fileURLToPath(new URL('../', import.meta.url));
const samplesPath = fileURLToPath(new URL('./protocol.fixtures.mjs', import.meta.url));
const native = (file) => readFile(new URL('../../CxdecExtractorLoader/' + file, import.meta.url), 'utf8');
const names = (values) => new Set(values.map(({ type }) => type));
const matches = (text, pattern) => new Set([...text.matchAll(pattern)].map((match) => match[1]));

test('shared protocol examples cover every TypeScript request, event and native handler', async () => {
  // The @satisfies maps in the samples require exactly one correctly shaped message for every union member.
  const program = ts.createProgram([samplesPath], {
    allowJs: true, checkJs: true, noEmit: true, skipLibCheck: true, strict: true,
    target: ts.ScriptTarget.ES2022, module: ts.ModuleKind.ESNext, moduleResolution: ts.ModuleResolutionKind.Bundler,
  });
  const errors = ts.getPreEmitDiagnostics(program);
  assert.equal(errors.length, 0, ts.formatDiagnostics(errors, {
    getCurrentDirectory: () => root, getCanonicalFileName: (path) => path, getNewLine: () => '\n',
  }));
  const [header, bridge, batch] = await Promise.all([
    native('DesktopProtocol.h'), native('YuaWebViewBridge.inl'), native('YuaBatchBridge.inl'),
  ]);
  const version = Number(header.match(/kProtocolVersion\s*=\s*(\d+)/)?.[1]);
  for (const request of requests) assert.equal(request.protocolVersion, version);
  const known = header.match(/kTypes\[\]\s*=\s*\{([^}]+)\}/)?.[1];
  assert.ok(known);
  assert.deepEqual(matches(known, /L"(\w+)"/g), names(requests));
  assert.deepEqual(matches(bridge, /\btype\s*==\s*L"(\w+)"/g), names(requests));
  assert.deepEqual(matches(header + bridge + batch, /"type"\s*,\s*JsonString\(L"(\w+)"\)/g), names(events));
  assert.deepEqual(matches(bridge, /patch\.emplace_back\("(\w+)"/g), new Set([
    ...Object.keys(byType.uiSync.patch), ...navigation.flatMap(({ patch }) => Object.keys(patch)),
  ]));
});

test('WebView and mock transports exchange the same versioned objects and reload snapshots', async (t) => {
  const server = await createServer({
    root, mode: 'test', configFile: false, logLevel: 'error', server: { middlewareMode: true, hmr: false, watch: null },
    // This SSR-only server must not invalidate the browser suite's prebundled React modules.
    optimizeDeps: { noDiscovery: true },
  });
  t.after(() => server.close());
  const { createHostBridge } = await server.ssrLoadModule('/src/bridge.ts');
  const { attachMockBackend } = await server.ssrLoadModule('/src/mock/backend.ts');
  const webview = new EventTarget();
  const posted = [];
  webview.postMessage = (message) => posted.push(message);
  globalThis.window = Object.assign(new EventTarget(), { chrome: { webview }, location: { search: '' } });
  t.after(() => { delete globalThis.window; });
  const host = createHostBridge();
  const received = [];
  const unsubscribe = host.subscribe((event) => received.push(event));
  const emit = (data) => webview.dispatchEvent(new MessageEvent('message', { data }));
  const commands = requests.map(({ protocolVersion, ...command }) => command);
  for (const command of commands) host.post(command);
  assert.deepEqual(posted, requests);
  for (const event of [...events, ...navigation]) emit(JSON.stringify(event));
  assert.deepEqual(received, [...events, ...navigation]);
  emit({ type: 'uiSync', patch: { mode: 'classic', tab: 'make', logOpen: true, draftMeta: {} } });
  assert.deepEqual(received.at(-1).patch, { mode: 'classic' });
  emit({ type: 'uiSync', patch: { selectedPublisher: null, testOverride: '', job: 'bad' } });
  assert.deepEqual(received.at(-1).patch, { selectedPublisher: null, testOverride: '' });
  received.length = 0;
  for (const invalid of [null, 'text', { type: 'constructor' }, { type: 'uiSync', patch: [] }]) emit(invalid);
  unsubscribe();
  emit(byType.hello);
  assert.deepEqual(received, []);

  delete window.chrome;
  const mock = createHostBridge();
  assert.equal(mock.mode, 'mock');
  const outgoing = [];
  window.addEventListener('yua-host-request', (event) => outgoing.push(event.detail));
  for (const command of commands) mock.post(command);
  assert.deepEqual(outgoing, requests);
  attachMockBackend();
  const stop = mock.subscribe((event) => received.push(event));
  const send = (type, patch = {}) => mock.post({ ...commands.find((item) => item.type === type), ...patch });
  const ready = requests.find(({ type }) => type === 'ready');
  for (const invalid of [{ protocolVersion: 2 }, { id: '' }, { id: 'x'.repeat(65) }, { text: '字'.repeat(90000) }]) {
    window.dispatchEvent(new CustomEvent('yua-host-request', { detail: { ...ready, ...invalid } }));
  }
  assert.deepEqual(received, []);
  send('setTarget');
  send('saveMeta');
  send('saveDownloadSources');
  send('pickTestDir', { clear: false });
  send('pickSourceDir', { clear: false });
  send('pickSourceDir');
  send('setMode');
  for (let load = 0; load < 2; load++) {
    received.length = 0;
    send('ready');
    assert.deepEqual(received.slice(0, 5).map(({ type }) => type), ['hello', 'batch', 'workspace', 'library', 'uiSync']);
    assert.deepEqual(received[0].info.downloadSources, byType.downloadSources.sources);
    const { patch } = received[4];
    assert.deepEqual(Object.keys(patch).sort(), Object.keys(byType.uiSync.patch).sort());
    assert.equal(patch.mode, 'extension');
    assert.equal(patch.sourceOverride, '');
    assert.ok(patch.testOverride);
    assert.deepEqual(patch.draftMeta, byType.uiSync.patch.draftMeta);
  }
  send('setTarget', { path: '' });
  assert.equal(received.findLast(({ type }) => type === 'workspace').workspace.exe, null);
  const cleared = received.findLast(({ type }) => type === 'uiSync').patch;
  assert.equal(cleared.testOverride, '');
  assert.equal(cleared.draftMeta.title, '');
  assert.equal(cleared.draftMeta.comment, '');
  stop();
});
