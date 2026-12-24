// Shared by the native JSON reader, the shell and the contract tests.
/** @typedef {import('../src/types.js').HostRequest} HostRequest */
/** @typedef {import('../src/types.js').HostPayload} HostPayload */
/** @typedef {import('../src/types.js').HostEvent} HostEvent */

const sources = [
  { name: 'Mirror', prefix: 'https://mirror.example/', enabled: true },
  { name: 'GitHub', prefix: '', enabled: true },
];
const meta = {
  publisher: 'Studio', title: 'Example', contributor: '测试', version: '1.0', date: '2026-12-24',
  comment: 'A "quoted" line.\n下一行',
};
const entry = {
  ...meta, id: 'Studio/Example', path: 'C:/Library/Example',
  entryCount: 3, dirCount: 1, fileCount: 2, exceptions: 0,
  archiveSha: '', targetSha: '', siblingSha: '', saltSha: '', generatedAt: '', installedAt: '', source: '',
};

/** @satisfies {import('../src/types.js').HostUiState} */
const snapshot = {
  mode: 'extension', selectedPublisher: entry.publisher, selectedTitle: entry.title,
  sourceOverride: 'C:/Source', testOverride: 'C:/Test', lastAction: '', dryRunNote: '', draftMeta: meta,
};

/** @satisfies {{ [K in HostPayload['type']]: Extract<HostPayload, { type: K }> }} */
const payloads = {
  ready: { type: 'ready' },
  browseExe: { type: 'browseExe' },
  setTarget: { type: 'setTarget', path: 'C:/Example/sample.exe' },
  setMode: { type: 'setMode', mode: 'extension' },
  selectExtension: { type: 'selectExtension', publisher: entry.publisher, title: entry.title },
  runStep: { type: 'runStep', step: 1 },
  checkStatus: { type: 'checkStatus' },
  openWorkspace: { type: 'openWorkspace' },
  openRestoreDir: { type: 'openRestoreDir' },
  openRestoreReport: { type: 'openRestoreReport' },
  cleanDirs: { type: 'cleanDirs' },
  cancelJob: { type: 'cancelJob' },
  generateSet: { type: 'generateSet' },
  saveMeta: { type: 'saveMeta', meta },
  dryRunSet: { type: 'dryRunSet' },
  installSet: { type: 'installSet' },
  openDraftDir: { type: 'openDraftDir' },
  openLibraryRoot: { type: 'openLibraryRoot' },
  openSelectedSet: { type: 'openSelectedSet' },
  pickSourceDir: { type: 'pickSourceDir', clear: true },
  pickTestDir: { type: 'pickTestDir', clear: true },
  refreshLibrary: { type: 'refreshLibrary' },
  selfCheck: { type: 'selfCheck' },
  readNotes: { type: 'readNotes' },
  fetchIndex: { type: 'fetchIndex', endpoint: 'https://example.org/catalog.json' },
  downloadRemote: { type: 'downloadRemote', entryId: entry.id, force: false },
  saveDownloadSources: { type: 'saveDownloadSources', sources },
  resetDownloadSources: { type: 'resetDownloadSources' },
  startRestore: {
    type: 'startRestore', opts: { outputDir: 'C:/Example/Results', threads: 4, keepUnresolved: false, inferNames: false },
  },
  stopRestore: { type: 'stopRestore' },
  startCollectDemo: { type: 'startCollectDemo' },
  stopGame: { type: 'stopGame' },
  clearCollectFiles: { type: 'clearCollectFiles' },
  openCollectDir: { type: 'openCollectDir' },
  enqueueXp3: { type: 'enqueueXp3', names: ['example.xp3'], fromDrop: true },
  startBatch: { type: 'startBatch', outputDir: '' },
  stopBatch: { type: 'stopBatch' },
  openLegacy: { type: 'openLegacy', action: 'dialog' },
  confirmReply: { type: 'confirmReply', action: 'close', accepted: false },
  failDemo: { type: 'failDemo' },
  windowControl: { type: 'windowControl', action: 'resize', edge: 'ne' },
};

/** @type {HostRequest[]} */
export const requests = Object.values(payloads).map((payload, index) => ({
  ...payload, id: 'sample-' + (index + 1), protocolVersion: 1,
}));

/** @satisfies {{ [K in HostEvent['type']]: Extract<HostEvent, { type: K }> }} */
export const byType = {
  hello: {
    type: 'hello',
    info: {
      product: 'YuaExtract', version: 'test', loaderDir: '', moduleDir: '', logDir: '', libraryRoot: '',
      onlineBase: '', defaultOnlineBase: '', downloadSources: sources,
      fingerprint: { fileName: '', size: 0, modified: '', sha256: '' },
    },
  },
  workspace: {
    type: 'workspace',
    workspace: {
      exe: payloads.setTarget.path, title: 'Example', publisher: null, workspace: 'C:/Example',
      extractDir: null, hashDir: null, restoreDir: null, reportPath: null, staticHashDir: null,
      extractReady: false, hashReady: false, hashDirEntries: 0, hashFileEntries: 0,
      restoreReady: false, staticReady: false, attribution: 'none', restoreRate: null,
      restoredCount: 0, hashedCount: 0, reportReady: false,
    },
  },
  library: { type: 'library', entries: [entry] },
  remoteIndex: {
    type: 'remoteIndex', base: payloads.fetchIndex.endpoint,
    items: [{ ...entry, status: 'same', remoteEntryCount: 3, localEntryCount: 3, remoteDirCount: 1,
      remoteFileCount: 2, remoteSize: 100, remoteUrl: '', remoteSha: '' }],
  },
  downloadSources: { type: 'downloadSources', sources },
  job: { type: 'job', kind: 'idle', status: 'idle', progress: 0, text: 'Idle' },
  log: { type: 'log', entry: { ts: 1700000000000, level: 'info', source: 'YuaExtract', message: 'Ready' } },
  toast: { type: 'toast', level: 'info', title: 'Saved', body: '' },
  restoreTasks: {
    type: 'restoreTasks', tasks: [], mining: null,
    stats: { total: 0, running: 0, queued: 0, done: 0, failed: 0, restored: 0, hashed: 0, kept: 0,
      discarded: 0, suffixFixed: 0, mined: 0, pass1Rate: null, finalRate: null },
  },
  collect: {
    type: 'collect', running: false, uptime: 0, pid: 0, dirHit: 0, dirTotal: 0,
    fileHit: 0, fileTotal: 0, lines: { dir: [], file: [] },
  },
  batch: {
    type: 'batch', state: 'idle', busy: false, sessionId: '', batchId: '0', error: '', outputDir: '', tasks: [],
    stats: { total: 0, batch: 0, batchTotal: 0, running: 0, done: 0, failed: 0 },
  },
  selfCheck: { type: 'selfCheck', items: [{ id: '1', title: 'Host', ok: true, detail: '' }] },
  notes: {
    type: 'notes', text: 'Example', contributor: meta.contributor, version: meta.version, date: meta.date, comment: meta.comment,
  },
  picked: { type: 'picked', kind: 'source', path: 'C:/Source' },
  overlayHint: { type: 'overlayHint', overlay: 'meta', open: true },
  hostConfirm: {
    type: 'hostConfirm', action: payloads.confirmReply.action, title: 'Close?', body: '', ok: 'Yes', cancel: 'No', danger: false,
  },
  uiSync: { type: 'uiSync', patch: snapshot },
};

export const events = Object.values(byType);

/** @satisfies {HostEvent[]} */
export const navigation = [
  { type: 'uiSync', patch: { tab: 'home' } },
  { type: 'uiSync', patch: { logOpen: false } },
];
