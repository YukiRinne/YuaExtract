import { mkdir } from 'node:fs/promises';
import { dirname, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { chromium } from 'playwright';
import { createServer } from 'vite';

const root = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const scenes = [
  'home-idle', 'home-loaded', 'home-running', 'home-error',
  'make-set', 'make-set-empty', 'library', 'library-empty', 'about',
  'restore-idle', 'restore-running', 'restore-done', 'collect-console',
  'batch-extractor', 'batch-empty', 'online-update', 'online-error',
  'meta-edit', 'legacy', 'command-palette', 'palette-over-restore',
  'restore-after-extract', 'toast-over-restore', 'logs-open',
  'light-home', 'dark-home', 'dark-library', 'settings', 'en-home', 'notes',
];
const [label = 'local', ...requested] = process.argv.slice(2);
if (!/^[a-zA-Z0-9][a-zA-Z0-9_-]*$/.test(label)) {
  throw new Error('Screenshot label must contain only letters, numbers, underscores or hyphens.');
}
const selected = requested.length ? requested : scenes;
for (const scene of selected) {
  if (!scenes.includes(scene)) throw new Error(`Unknown scene: ${scene}`);
}
const output = resolve(root, 'shots', label);
await mkdir(output, { recursive: true });

// Start an isolated demo server; production previews intentionally have no mock.
const server = await createServer({ root, mode: 'demo', server: { host: '127.0.0.1', port: 0 } });
let browser;
try {
  await server.listen();
  const port = server.httpServer.address().port;
  browser = await chromium.launch({
    ...(process.env.YUA_BROWSER_CHANNEL ? { channel: process.env.YUA_BROWSER_CHANNEL } : {}),
    ...(process.env.YUA_BROWSER_EXECUTABLE ? { executablePath: process.env.YUA_BROWSER_EXECUTABLE } : {}),
  });
  for (const scene of selected) {
    const page = await browser.newPage({ viewport: { width: 1440, height: 900 }, reducedMotion: 'reduce' });
    try {
      await page.goto(`http://127.0.0.1:${port}/?qa=1`, { waitUntil: 'networkidle' });
      await page.waitForFunction(() => window.__YUA_MOCK__ === true && typeof window.__YUA_SHOT__ === 'function');
      await page.evaluate(async name => { await window.__YUA_SHOT__(name); }, scene);
      await page.evaluate(() => document.fonts.ready);
      await page.screenshot({ path: resolve(output, `${scene}.png`), animations: 'disabled' });
      console.log(`Saved ${label}/${scene}.png`);
    } finally { await page.close(); }
  }
} finally {
  await browser?.close();
  await server.close();
}
