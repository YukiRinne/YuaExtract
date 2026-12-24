import { PROTOCOL_VERSION, type DownloadSource, type DraftMeta, type HostCommand, type HostEvent, type HostRequest, type UiSyncPatch } from "./types";

export { PROTOCOL_VERSION };

// Demo/mock code is a build-time property, not a runtime query flag: a production
// `vite build` compiles IS_DEMO_BUILD to `false`, so no query flag can turn the
// mock backend on inside the shipped shell (only `?nomock=1` can turn it off in
// dev/demo/test builds).
export const IS_DEMO_BUILD = Boolean(import.meta.env.DEV || import.meta.env.MODE === "demo" || import.meta.env.MODE === "test");

export type HostBridgeMode = "webview2" | "mock" | "unavailable";

export interface HostBridge {
  available: boolean;
  mode: HostBridgeMode;
  post(msg: HostCommand, files?: File[]): void;
  subscribe(fn: (ev: HostEvent) => void): () => void;
}

declare global {
  interface Window {
    chrome?: { webview?: WebView2 };
    __YUA_MOCK__?: boolean;
    __YUA_SHOT__?: (name: string) => Promise<void> | void;
    __YUA_STATE__?: unknown;
  }
}

interface WebView2 {
  postMessage: (data: unknown) => void;
  postMessageWithAdditionalObjects?: (data: unknown, additionalObjects: File[]) => void;
  addEventListener: (type: "message", fn: (ev: { data: unknown }) => void) => void;
  removeEventListener: (type: "message", fn: (ev: { data: unknown }) => void) => void;
}

const EVENT_TYPES: Record<HostEvent["type"], true> = {
  hello: true,
  workspace: true,
  library: true,
  remoteIndex: true,
  downloadSources: true,
  job: true,
  log: true,
  toast: true,
  restoreTasks: true,
  collect: true,
  batch: true,
  selfCheck: true,
  notes: true,
  picked: true,
  overlayHint: true,
  hostConfirm: true,
  uiSync: true,
};

function isRecord(value: unknown): value is Record<string, unknown> {
  return value !== null && typeof value === "object" && !Array.isArray(value);
}

function isDownloadSources(value: unknown): value is DownloadSource[] {
  if (!Array.isArray(value)) return false;
  for (const item of value as unknown[]) {
    if (!isRecord(item) || typeof item.name !== "string" ||
        typeof item.prefix !== "string" || typeof item.enabled !== "boolean") return false;
  }
  return true;
}

function isDraftMeta(value: unknown): value is DraftMeta {
  return isRecord(value) && typeof value.publisher === "string" && typeof value.title === "string" &&
    typeof value.contributor === "string" && typeof value.version === "string" &&
    typeof value.date === "string" && typeof value.comment === "string";
}

function readUiPatch(raw: Record<string, unknown>): UiSyncPatch {
  // Older hosts include Win32 navigation in every snapshot. Only standalone
  // navigation commands can change the current shell tab or log drawer.
  const { tab, logOpen, mode, selectedPublisher, selectedTitle, draftMeta } = raw;
  if (Object.keys(raw).length === 1) {
    if (tab === "home" || tab === "make" || tab === "library" || tab === "about") return { tab };
    if (typeof logOpen === "boolean") return { logOpen };
  }
  const patch: UiSyncPatch = {};
  if (mode === "classic" || mode === "extension" || mode === "studio") patch.mode = mode;
  if (selectedPublisher === null || typeof selectedPublisher === "string") patch.selectedPublisher = selectedPublisher;
  if (selectedTitle === null || typeof selectedTitle === "string") patch.selectedTitle = selectedTitle;
  if (isDraftMeta(draftMeta)) patch.draftMeta = draftMeta;
  for (const key of ["sourceOverride", "testOverride", "lastAction", "dryRunNote"] as const) {
    if (typeof raw[key] === "string") patch[key] = raw[key];
  }
  return patch;
}

function parseEvent(data: unknown): HostEvent | null {
  try {
    const raw: unknown = typeof data === "string" ? JSON.parse(data) : data;
    if (!isRecord(raw)) return null;
    const { type } = raw;
    if (typeof type !== "string" || !Object.prototype.hasOwnProperty.call(EVENT_TYPES, type)) return null;
    if (type === "uiSync") return isRecord(raw.patch) ? { type, patch: readUiPatch(raw.patch) } : null;
    if (type === "downloadSources" && (!isDownloadSources(raw.sources) || !raw.sources.length)) return null;
    if (type === "hello" && (!isRecord(raw.info) ||
        (raw.info.downloadSources !== undefined && !isDownloadSources(raw.info.downloadSources)))) return null;
    return raw as unknown as HostEvent;
  } catch {
    return null;
  }
}

function request(command: HostCommand): HostRequest {
  return { ...command, protocolVersion: PROTOCOL_VERSION };
}

export function createHostBridge(): HostBridge {
  const wv = window.chrome?.webview;
  // Raw compile-time expression (not the IS_DEMO_BUILD constant) so that a
  // production `vite build` folds it to `false` and statically eliminates the
  // mock bridge branch below from the shipped bundle.
  const allowMock = (import.meta.env.DEV || import.meta.env.MODE === "demo" || import.meta.env.MODE === "test") && !wv && new URLSearchParams(window.location.search).get("nomock") !== "1";

  if (wv) {
    return {
      available: true,
      mode: "webview2",
      post(msg, files) {
        const data = request(msg);
        if (files?.length && wv.postMessageWithAdditionalObjects) {
          try {
            wv.postMessageWithAdditionalObjects(data, files);
            return;
          } catch { /* Let the host report that it received no file objects. */ }
        }
        wv.postMessage(data);
      },
      subscribe(fn) {
        const handler = (ev: { data: unknown }) => {
          const parsed = parseEvent(ev.data);
          if (parsed) fn(parsed);
        };
        wv.addEventListener("message", handler);
        return () => wv.removeEventListener("message", handler);
      },
    };
  }

  if (!allowMock) {
    // Fail-closed: no host, no fabricated replies. Nothing is posted or emitted.
    return {
      available: false,
      mode: "unavailable",
      post() {},
      subscribe() {
        return () => {};
      },
    };
  }

  // Mock path is installed by mock/backend.ts
  return {
    available: false,
    mode: "mock",
    post(msg) {
      window.dispatchEvent(new CustomEvent("yua-host-request", { detail: request(msg) }));
    },
    subscribe(fn) {
      const handler = (ev: Event) => {
        const parsed = parseEvent((ev as CustomEvent<unknown>).detail);
        if (parsed) fn(parsed);
      };
      window.addEventListener("yua-host-event", handler);
      return () => window.removeEventListener("yua-host-event", handler);
    },
  };
}

export function emitHostEvent(ev: HostEvent) {
  window.dispatchEvent(new CustomEvent("yua-host-event", { detail: ev }));
}

export function nextReqId() {
  return `r_${Date.now().toString(36)}_${Math.random().toString(36).slice(2, 8)}`;
}
