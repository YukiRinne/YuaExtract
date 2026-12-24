import assert from 'node:assert/strict';
import { mkdtemp, readdir, readFile, rm } from 'node:fs/promises';
import { createServer as createSocket } from 'node:net';
import { tmpdir } from 'node:os';
import { fileURLToPath } from 'node:url';
import { join, resolve } from 'node:path';
import { after, before, test } from 'node:test';
import { chromium } from 'playwright';
import { build, createServer, preview } from 'vite';

const root = fileURLToPath(new URL('../', import.meta.url));
const { YUA_BROWSER_CHANNEL: channel, YUA_BROWSER_EXECUTABLE: executablePath, YUA_PROD_DIST } = process.env;
const origin = (server) => 'http://127.0.0.1:' + server.address().port;
let browser;
let dev;
let built;
let temporary;
let production;

async function freePort() {
  const socket = createSocket();
  await new Promise((done, fail) => socket.once('error', fail).listen(0, '127.0.0.1', done));
  const { port } = socket.address();
  await new Promise((done) => socket.close(done));
  return port;
}

before(async () => {
  if (YUA_PROD_DIST) {
    production = resolve(YUA_PROD_DIST);
  } else {
    temporary = await mkdtemp(join(tmpdir(), 'yua-shell-test-'));
    production = join(temporary, 'shell');
    await build({ root, mode: 'production', build: { outDir: production, emptyOutDir: true }, logLevel: 'warn' });
  }
  dev = await createServer({ root, server: { host: '127.0.0.1', port: await freePort(), hmr: false } });
  await dev.listen();
  built = await preview({ root, build: { outDir: production }, preview: { host: '127.0.0.1', port: await freePort() } });
  browser = await chromium.launch(executablePath ? { executablePath } : channel ? { channel } : {});
});

after(async () => {
  await browser?.close();
  await dev?.close();
  if (built?.httpServer.listening) await new Promise((done) => built.httpServer.close(done));
  if (temporary) await rm(temporary, { recursive: true, force: true });
});

async function hostPage(t, { preferences = { locale: 'en' }, ...contextOptions } = {}) {
  const page = await browser.newPage({ reducedMotion: 'reduce', ...contextOptions });
  t.after(() => page.close());
  page.setDefaultTimeout(8000);
  page.setDefaultNavigationTimeout(30000);
  await page.addInitScript((preferences) => {
    const storageKey = 'yua-shell-prefs';
    if (localStorage.getItem(storageKey) === null) localStorage.setItem(storageKey, JSON.stringify(preferences));
    const webview = new EventTarget();
    window.testRequests = [];
    webview.postMessage = (message) => window.testRequests.push({ message });
    webview.postMessageWithAdditionalObjects = (message, objects) => window.testRequests.push({ message, objects });
    window.chrome ??= {};
    window.chrome.webview = webview;
    window.testEmit = (data) => webview.dispatchEvent(new MessageEvent('message', { data }));
  }, preferences);
  await page.goto(origin(dev.httpServer) + '/?nomock=1');
  await page.waitForFunction(() => window.testRequests.some(({ message }) => message.type === 'ready'));
  return page;
}

function emit(page, data) {
  return page.evaluate((data) => window.testEmit(data), data);
}

async function overlay(page, name) {
  await emit(page, { type: 'overlayHint', overlay: name, open: true });
  const dialog = page.locator('[aria-labelledby="' + name + '-title"]');
  await dialog.waitFor();
  return dialog;
}

function lastRequest(page) {
  return page.evaluate(() => window.testRequests.at(-1).message);
}

const initialSources = [
  { name: 'Mirror', prefix: 'https://mirror.example/', enabled: true },
  { name: 'GitHub', prefix: '', enabled: true },
];

test('download source edits wait for a valid native save or reset receipt', async (t) => {
  const page = await hostPage(t);
  await emit(page, {
    type: 'hello',
    info: {
      product: 'YuaExtract', version: 'test', loaderDir: '', moduleDir: '', logDir: '',
      libraryRoot: '', onlineBase: '', fingerprint: { fileName: '', size: 0, modified: '', sha256: '' },
      downloadSources: initialSources,
    },
  });
  let dialog = await overlay(page, 'online');
  const summary = () => dialog.locator('.source-summary b').textContent();
  const names = () => dialog.locator('.source-name').allTextContents();
  await dialog.locator('.source-bar-head button').click();
  await dialog.getByRole('button', { name: 'Down' }).first().click();
  await dialog.getByRole('button', { name: 'Save sources' }).click();
  assert.deepEqual((await lastRequest(page)).sources, [...initialSources].reverse());
  assert.equal(await summary(), 'Mirror → GitHub');
  await emit(page, { type: 'toast', level: 'error', title: 'Save failed', body: 'Cannot write settings' });
  await page.getByText('Cannot write settings', { exact: true }).waitFor();
  for (const invalid of [undefined, [], [null], [{ name: 'Wrong', prefix: '', enabled: 'yes' }]]) {
    await emit(page, { type: 'downloadSources', sources: invalid });
  }
  assert.deepEqual(await names(), ['GitHub', 'Mirror']);
  assert.equal(await summary(), 'Mirror → GitHub');

  const normalized = [initialSources[1], { ...initialSources[0], name: 'Normalized mirror' }];
  await dialog.getByRole('button', { name: 'Save sources' }).click();
  await emit(page, JSON.stringify({ type: 'downloadSources', sources: normalized }));
  await dialog.getByText('Normalized mirror', { exact: true }).waitFor();
  assert.equal(await summary(), 'GitHub → Normalized mirror');
  await dialog.locator('header button').click();
  await dialog.waitFor({ state: 'hidden' });
  dialog = await overlay(page, 'online');
  await dialog.locator('.source-bar-head button').click();
  assert.deepEqual(await names(), ['GitHub', 'Normalized mirror']);

  await dialog.getByRole('button', { name: 'Reset defaults' }).click();
  assert.equal((await lastRequest(page)).type, 'resetDownloadSources');
  assert.equal(await summary(), 'GitHub → Normalized mirror');
  await emit(page, { type: 'downloadSources', sources: initialSources });
  await dialog.getByText('Mirror', { exact: true }).waitFor();
  assert.deepEqual(await names(), ['Mirror', 'GitHub']);
});

test('each drop on the home card sends exactly one command', async (t) => {
  const page = await hostPage(t);
  const drop = (name) => page.locator('.col-main .drop-stage').evaluate((node, fileName) => {
    const transfer = new DataTransfer();
    transfer.items.add(new File(['sample'], fileName));
    const start = window.testRequests.length;
    node.dispatchEvent(new DragEvent('drop', { bubbles: true, cancelable: true, dataTransfer: transfer }));
    return window.testRequests.slice(start).map(({ message }) => message.type);
  }, name);
  assert.deepEqual(await drop('example.exe'), ['setTarget']);
  assert.deepEqual(await drop('example.xp3'), ['enqueueXp3']);
});

test('mode changes respect busy state and wait for host confirmation', async (t) => {
  const page = await hostPage(t);
  await emit(page, {
    type: 'workspace',
    workspace: {
      exe: 'C:/Example/sample.exe', title: 'Example', publisher: null, workspace: 'C:/Example',
      extractDir: null, hashDir: null, restoreDir: null, reportPath: null, staticHashDir: null,
      extractReady: false, hashReady: false, hashDirEntries: 0, hashFileEntries: 0,
      restoreReady: false, staticReady: false, attribution: 'none', restoreRate: null,
      restoredCount: 0, hashedCount: 0, reportReady: false,
    },
  });
  const extension = page.getByRole('radio', { name: 'Extension set' });
  const classic = page.getByRole('radio', { name: 'Classic' });
  const stats = { total: 1, batch: 0, batchTotal: 1, running: 1, done: 0, failed: 0 };
  await emit(page, { type: 'batch', state: 'running', busy: true, tasks: [], stats });
  const dialog = await overlay(page, 'batch');
  await dialog.locator('header button').click();
  await dialog.waitFor({ state: 'hidden' });

  // The card's aria-disabled alone can hide a clickable child from Playwright's actionability checks.
  assert.equal(await extension.evaluate((button) => button.disabled), true);
  const box = await extension.boundingBox();
  assert.ok(box);
  await page.mouse.click(box.x + box.width / 2, box.y + box.height / 2);
  assert.equal(await page.evaluate(() => window.testRequests.some(({ message }) => message.type === 'setMode')), false);
  assert.equal(await classic.getAttribute('aria-checked'), 'true');

  await emit(page, {
    type: 'batch', state: 'completed', busy: false, tasks: [], stats: { ...stats, batch: 1, running: 0, done: 1 },
  });
  await extension.click();
  const request = await lastRequest(page);
  assert.equal(request.type, 'setMode');
  assert.equal(request.mode, 'extension');
  assert.equal(await classic.getAttribute('aria-checked'), 'true');
  await emit(page, { type: 'uiSync', patch: { mode: 'extension' } });
  await page.getByRole('radio', { name: 'Extension set', checked: true }).waitFor();

  await classic.click();
  assert.equal((await lastRequest(page)).mode, 'classic');
  assert.equal(await extension.getAttribute('aria-checked'), 'true');
  await emit(page, { type: 'uiSync', patch: { mode: 'extension' } });
  assert.equal(await classic.getAttribute('aria-checked'), 'false');
});

test('host snapshots refresh business fields without changing the active tab or log drawer', async (t) => {
  const page = await hostPage(t);
  const make = page.getByRole('tab', { name: 'Make set' });
  const log = page.locator('.log-h');
  await make.click();
  await log.click();
  assert.equal(await log.getAttribute('aria-expanded'), 'true');
  await emit(page, {
    type: 'uiSync',
    patch: { tab: 'home', logOpen: false, sourceOverride: 'C:/Source', testOverride: 'C:/Test' },
  });
  await page.getByTitle('C:/Source', { exact: true }).waitFor();
  assert.ok(await page.getByTitle('C:/Test', { exact: true }).isVisible());
  assert.equal(await make.getAttribute('aria-selected'), 'true');
  assert.equal(await log.getAttribute('aria-expanded'), 'true');
  await emit(page, { type: 'uiSync', patch: { tab: 'home' } });
  await emit(page, { type: 'uiSync', patch: { logOpen: false } });
  await page.getByRole('tab', { name: 'Home', selected: true }).waitFor();
  assert.equal(await log.getAttribute('aria-expanded'), 'false');
});

test('a library selection becomes active only after the host confirms it', async (t) => {
  const page = await hostPage(t);
  const entry = {
    id: 'Studio/Example', publisher: 'Studio', title: 'Example', path: 'C:/Library/Example',
    contributor: '', version: '1.0', date: '', comment: '', dirCount: 1, fileCount: 2, exceptions: 0,
    archiveSha: '', targetSha: '', siblingSha: '', saltSha: '', generatedAt: '', installedAt: '', source: '',
  };
  await emit(page, { type: 'library', entries: [entry] });
  await page.getByRole('tab', { name: 'Library' }).click();
  const item = page.locator('.title-item').filter({ hasText: 'Example' });
  await item.click();
  assert.equal((await lastRequest(page)).type, 'selectExtension');
  assert.equal(await item.getAttribute('aria-selected'), 'false');
  await emit(page, { type: 'uiSync', patch: { selectedPublisher: 'Studio', selectedTitle: 'Example' } });
  await page.locator('.title-item[aria-selected="true"]').waitFor();
  await emit(page, { type: 'library', entries: [entry] });
  await emit(page, { type: 'uiSync', patch: { selectedPublisher: null, selectedTitle: null } });
  await page.locator('.title-item[aria-selected="false"]').waitFor();
});

test('batch forwards File objects once, holds the lock after interruption, and retries the same queue', async (t) => {
  const page = await hostPage(t);
  let dialog = await overlay(page, 'batch');
  await dialog.locator('.batch-drop').evaluate((node) => {
    const transfer = new DataTransfer();
    transfer.items.add(new File(['archive'], 'first.xp3'));
    transfer.items.add(new File(['unrelated'], 'game.exe'));
    node.dispatchEvent(new DragEvent('drop', { bubbles: true, dataTransfer: transfer }));
  });
  const uploads = await page.evaluate(() => window.testRequests.filter(({ message }) => message.type === 'enqueueXp3')
    .map(({ message, objects }) => ({
      fromDrop: message.fromDrop, names: message.names,
      files: objects?.map((file) => [file instanceof File, file.name, file.size]),
    })));
  assert.deepEqual(uploads, [{ fromDrop: true, names: ['first.xp3'], files: [[true, 'first.xp3', 7]] }]);

  const batch = (state, busy, status) => emit(page, {
    type: 'batch', state, busy, tasks: [{ id: '1', file: 'first.xp3', status, progress: 0, detail: '', size: '' }],
    stats: { total: 1, batch: 0, batchTotal: 1, running: 0, done: 0, failed: 0 },
  });
  const start = () => dialog.getByRole('button', { name: 'Start', exact: true });
  await batch('idle', false, 'queued');
  await dialog.locator('input.field').fill('BatchOutput');
  await start().click();
  assert.equal((await lastRequest(page)).outputDir, 'BatchOutput');
  await batch('running', true, 'running');
  await dialog.getByRole('button', { name: 'Cancel', exact: true }).click();
  assert.equal((await lastRequest(page)).type, 'stopBatch');
  await batch('interrupted', true, 'failed');
  await start().waitFor();
  assert.equal(await start().isDisabled(), true);
  assert.equal(await dialog.locator('input.field').isDisabled(), true);
  await dialog.locator('header button').click();
  await dialog.waitFor({ state: 'hidden' });
  dialog = await overlay(page, 'batch');
  assert.equal(await dialog.locator('input.field').inputValue(), 'BatchOutput');
  await batch('interrupted', false, 'failed');
  await start().click();
  assert.equal((await lastRequest(page)).type, 'startBatch');
  assert.equal(await dialog.locator('.pack-row b').textContent(), 'first.xp3');
});

const stockInk = ['#1f1d23', '#ebeaee', '#2a2440', '#ece6f2'];

async function checkInk(page, inkMode, ink, effective) {
  await page.waitForFunction(({ inkMode, ink, effective }) => {
    const saved = JSON.parse(localStorage.getItem('yua-shell-prefs') || '{}');
    return saved.inkMode === inkMode && saved.ink === ink && document.documentElement.style.getPropertyValue('--ink') === effective;
  }, { inkMode, ink, effective });
}

test('text color migrates old settings and persists explicit choices across reload and theme changes', async (t) => {
  const page = await hostPage(t);
  for (const legacy of [...stockInk, 'invalid', '#12AB34']) {
    await page.evaluate((ink) => localStorage.setItem('yua-shell-prefs', JSON.stringify({ locale: 'en', theme: 'dark', ink })), legacy);
    await page.reload();
    if (legacy === '#12AB34') await checkInk(page, 'custom', '#12ab34', '#12ab34');
    else await checkInk(page, 'auto', '#1f1d23', '#ebeaee');
  }
  let settings = await overlay(page, 'settings');
  const picker = () => settings.getByLabel('Text color');
  const dark = () => settings.getByRole('switch', { name: 'Dark mode' });
  for (const shade of stockInk) {
    await picker().fill(shade);
    await checkInk(page, 'custom', shade, shade);
  }
  await page.reload();
  await checkInk(page, 'custom', '#ece6f2', '#ece6f2');
  settings = await overlay(page, 'settings');
  await dark().click();
  await checkInk(page, 'custom', '#ece6f2', '#ece6f2');
  const follow = settings.getByRole('button', { name: 'Follow theme', exact: true });
  await follow.click();
  await checkInk(page, 'auto', '#1f1d23', '#1f1d23');
  await follow.click();
  await checkInk(page, 'custom', '#1f1d23', '#1f1d23');
  await dark().click();
  await checkInk(page, 'custom', '#1f1d23', '#1f1d23');
  await settings.getByRole('button', { name: 'Reset', exact: true }).click();
  await checkInk(page, 'auto', '#1f1d23', '#ebeaee');
});

test('restore failure preserves and copies complete multiline diagnostics', async (t) => {
  const page = await hostPage(t);
  const diagnostic = ['Cannot write output', ...Array.from({ length: 24 }, (_, i) => 'Entry ' + i)].join('\n');
  await overlay(page, 'restore');
  await emit(page, { type: 'job', kind: 'restore', status: 'error', progress: 0, text: 'Restore failed', error: diagnostic });
  const dialog = page.locator('[aria-labelledby="restore-title"]');
  const field = dialog.getByRole('textbox', { name: 'Restore error details' });
  await field.waitFor();
  assert.equal(await dialog.locator('.ring small').textContent(), 'Failed');
  assert.equal(await field.inputValue(), diagnostic);
  assert.ok(await field.evaluate((node) => node.scrollHeight > node.clientHeight && getComputedStyle(node).userSelect === 'text'));
  await emit(page, { type: 'job', kind: 'online-index', status: 'success', progress: 1, text: 'Index fetched' });
  await dialog.locator('header button').click();
  await dialog.waitFor({ state: 'hidden' });
  await overlay(page, 'restore');
  assert.equal(await field.inputValue(), diagnostic);
  await page.evaluate(() => Object.defineProperty(navigator, 'clipboard', {
    configurable: true,
    value: { writeText: async (text) => { window.testCopied = text; } },
  }));
  const copy = dialog.getByRole('button', { name: 'Copy error' });
  await copy.click();
  assert.equal(await page.evaluate(() => window.testCopied), diagnostic);
  await page.evaluate(() => {
    navigator.clipboard.writeText = async () => { throw new Error('Clipboard permission denied'); };
    document.execCommand = () => false;
  });
  await copy.click();
  await page.getByText("Couldn't copy automatically. Copy the selected text manually.", { exact: true }).waitFor();
  assert.deepEqual(await field.evaluate((node) => [node.selectionStart, node.selectionEnd]), [0, diagnostic.length]);
  await emit(page, { type: 'job', kind: 'restore', status: 'running', progress: 0, text: 'Starting' });
  await field.waitFor({ state: 'hidden' });
});

test('production shell loads its packaged assets and shows the no-host diagnostic', async (t) => {
  const page = await browser.newPage();
  t.after(() => page.close());
  const url = origin(built.httpServer);
  const errors = [];
  const unloaded = [];
  page.on('pageerror', (error) => errors.push(error.message));
  page.on('requestfailed', (request) => unloaded.push(request.url()));
  page.on('response', (response) => { if (response.status() >= 400) unloaded.push(response.url()); });
  await page.goto(url + '/?qa=1&mock=1');
  await page.getByRole('heading', { name: '无法连接宿主 / Host bridge unavailable' }).waitFor();
  assert.ok(await page.locator('.bridge-diag-card').isVisible());
  assert.equal(await page.locator('.titlebar').count(), 0);
  assert.deepEqual(await page.evaluate(() => [window.__YUA_MOCK__, window.__YUA_SHOT__]), [undefined, undefined]);
  assert.deepEqual(errors, []);
  assert.deepEqual(unloaded, []);
  const html = await readFile(join(production, 'index.html'), 'utf8');
  const refs = [...html.matchAll(/(?:src|href)="(\.\/(?:assets|brand)\/[^"]+)"/g)].map((match) => match[1]);
  assert.ok(refs.some((ref) => ref.endsWith('.js')), 'index.html references a JavaScript bundle');
  for (const ref of [...refs, './brand/ameto.png', './brand/yua.png']) {
    const response = await page.request.get(url + '/' + ref.slice(2));
    assert.ok(response.ok(), ref);
    const contentType = response.headers()['content-type'];
    assert.match(contentType, ref.endsWith('.png') ? /^image\/png/ : ref.endsWith('.css') ? /^text\/css/ : /javascript/);
  }
  const assets = join(production, 'assets');
  for (const name of (await readdir(assets)).filter((name) => name.endsWith('.js'))) {
    const bundle = await readFile(join(assets, name), 'utf8');
    assert.doesNotMatch(bundle, /yua-host-request|attachMockBackend|__YUA_SHOT__/, name);
  }
});

const titlebarLabels = {
  zh: {
    tabs: ['首页', '制作扩展集', '扩展集', '关于'],
    search: '搜索命令…', settings: '设置', windowButtons: ['最小化', '最大化 / 还原', '关闭'],
  },
  en: {
    tabs: ['Home', 'Make set', 'Library', 'About'],
    search: 'Search commands…', settings: 'Settings', windowButtons: ['Minimize', 'Maximize', 'Close'],
  },
};

for (const { width, height, locale, theme } of [
  { width: 1180, height: 840, locale: 'en', theme: 'light' },
  { width: 720, height: 480, locale: 'zh', theme: 'dark' },
  { width: 560, height: 376, locale: 'en', theme: 'dark' },
  { width: 480, height: 320, locale: 'zh', theme: 'light' },
]) {
  test('title bar controls and dragging work at ' + width + 'px (' + locale + ', ' + theme + ')', async (t) => {
    const page = await hostPage(t, { preferences: { locale, theme }, viewport: { width, height } });
    const names = titlebarLabels[locale];
    const header = page.locator('.titlebar');
    await header.waitFor();
    const geometry = await header.evaluate((bar) => {
      const box = bar.getBoundingClientRect();
      const left = bar.querySelector('.brand').getBoundingClientRect().right;
      const right = bar.querySelector('.title-right').getBoundingClientRect().left;
      const drag = { x: Math.floor((left + right) / 2), y: Math.floor(box.top + box.height / 2) };
      const buttonsHit = [...bar.querySelectorAll('button')].every((button) => {
        const { left, right, top, bottom, width, height } = button.getBoundingClientRect();
        if (left < box.left || right > box.right || top < box.top || bottom > box.bottom || width < 24 || height < 24) return false;
        const inset = button.classList.contains('win-btn') ? 1 : 3;
        const xs = [left + inset, (left + right) / 2, right - inset];
        const ys = [top + inset, (top + bottom) / 2, bottom - inset];
        return xs.every((x) => ys.every((y) => document.elementFromPoint(x, y)?.closest('button') === button));
      });
      return { gap: right - left, drag, dragHit: document.elementFromPoint(drag.x, drag.y) === bar, buttonsHit };
    });
    assert.ok(geometry.buttonsHit, 'Button hit areas fit without overlapping');
    assert.ok(geometry.dragHit && geometry.gap >= 12, 'There is a visible drag area');
    for (const name of [...names.tabs.slice(1), names.tabs[0]]) {
      const tab = header.getByRole('tab', { name, exact: true });
      await tab.click();
      assert.equal(await tab.getAttribute('aria-selected'), 'true');
    }
    for (const name of [names.search, names.settings]) {
      await header.getByRole('button', { name, exact: true }).click();
      const dialog = page.getByRole('dialog', { name, exact: true });
      await dialog.waitFor();
      await page.keyboard.press('Escape');
      await dialog.waitFor({ state: 'hidden' });
    }
    const windowActions = () => page.evaluate(() => window.testRequests.map(({ message }) => message)
      .filter((message) => message.type === 'windowControl').map((message) => message.action));
    assert.deepEqual(await windowActions(), []);
    for (const name of names.windowButtons) {
      const box = await header.getByRole('button', { name, exact: true }).boundingBox();
      await page.mouse.click(box.x + box.width - 2, box.y + 2);
    }
    await page.mouse.move(geometry.drag.x, geometry.drag.y);
    await page.mouse.down();
    await page.mouse.move(geometry.drag.x + 7, geometry.drag.y);
    await page.mouse.up();
    assert.deepEqual(await windowActions(), ['minimize', 'maximize', 'close', 'drag']);
    await page.mouse.dblclick(geometry.drag.x, geometry.drag.y);
    assert.deepEqual((await windowActions()).slice(-3), ['drag', 'drag', 'maximize']);
    await page.mouse.click(width - 2, 2);
    const { action, edge } = await lastRequest(page);
    assert.deepEqual([action, edge], ['resize', 'ne']);
  });
}
