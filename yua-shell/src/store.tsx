import { createContext, useCallback, useContext, useEffect, useMemo, useReducer, type ReactNode } from "react";
import { createHostBridge, nextReqId, type HostBridge } from "./bridge";
import { DEFAULT_ACCENT_HEX, INK_LIGHT, accentFill, accentText, effectiveInk, parseHex, readInkPreference, toCss, type InkMode } from "./lib/color";
import { targetInteractionBusy } from "./lib/interaction";
import { messages, type Messages } from "./i18n";
import type {
  BatchSnapshot,
  ConfirmSpec,
  DownloadSource,
  ExtractMode,
  ExtensionEntry,
  HostEvent,
  HostInfo,
  HostPayload,
  HostRequest,
  Locale,
  LogEntry,
  OverlayId,
  RemoteExtension,
  RestoreStats,
  RestoreTask,
  SelfCheckItem,
  TabId,
  Theme,
  WorkspaceSnapshot,
} from "./types";

export interface ToastItem {
  id: number;
  level: "debug" | "info" | "warn" | "error";
  title: string;
  body: string;
}

export interface UiState {
  locale: Locale;
  theme: Theme;
  accent: string;
  inkMode: InkMode;
  ink: string;
  tab: TabId;
  mode: ExtractMode;
  info: HostInfo | null;
  workspace: WorkspaceSnapshot;
  library: ExtensionEntry[];
  selectedPublisher: string | null;
  selectedTitle: string | null;
  logs: LogEntry[];
  logOpen: boolean;
  sideWidth: number;
  logHeight: number;
  toasts: ToastItem[];
  overlays: Partial<Record<OverlayId, boolean>>;
  job: { kind: string; status: string; progress: number; text: string; error?: string };
  restoreError?: string;
  restoreTasks: RestoreTask[];
  restoreStats: RestoreStats;
  mining?: string;
  collect: {
    running: boolean;
    uptime: number;
    pid: number;
    dirHit: number;
    dirTotal: number;
    fileHit: number;
    fileTotal: number;
    lines: { dir: string[]; file: string[] };
  };
  batch: BatchSnapshot;
  batchOutputOverride: string;
  remotes: RemoteExtension[];
  remoteBase: string;
  remoteError?: string;
  downloadSources: DownloadSource[];
  selfCheck: SelfCheckItem[];
  notes: string;
  sourceOverride: string;
  testOverride: string;
  lastAction: string;
  dryRunNote: string;
  draftMeta: {
    publisher: string;
    title: string;
    contributor: string;
    version: string;
    date: string;
    comment: string;
  };
  dropping: boolean;
  confirm: ConfirmSpec | null;
  palette: boolean;
}

const emptyWs: WorkspaceSnapshot = {
  exe: null,
  title: null,
  publisher: null,
  workspace: null,
  extractDir: null,
  hashDir: null,
  restoreDir: null,
  reportPath: null,
  staticHashDir: null,
  extractReady: false,
  hashReady: false,
  hashDirEntries: 0,
  hashFileEntries: 0,
  restoreReady: false,
  staticReady: false,
  attribution: "none",
  restoreRate: null,
  restoredCount: 0,
  hashedCount: 0,
  reportReady: false,
};

const initial: UiState = {
  locale: "zh",
  theme: "light",
  accent: DEFAULT_ACCENT_HEX,
  inkMode: "auto",
  ink: INK_LIGHT,
  tab: "home",
  mode: "classic",
  info: null,
  workspace: emptyWs,
  library: [],
  selectedPublisher: null,
  selectedTitle: null,
  logs: [],
  logOpen: false,
  sideWidth: 386,
  logHeight: 220,
  toasts: [],
  overlays: {},
  job: { kind: "idle", status: "idle", progress: 0, text: "" },
  restoreTasks: [],
  restoreStats: {
    total: 0, running: 0, queued: 0, done: 0, failed: 0,
    restored: 0, hashed: 0, kept: 0, discarded: 0, suffixFixed: 0, mined: 0,
    pass1Rate: null, finalRate: null,
  },
  collect: {
    running: false, uptime: 0, pid: 0, dirHit: 0, dirTotal: 0, fileHit: 0, fileTotal: 0,
    lines: { dir: [], file: [] },
  },
  batch: {
    state: "idle",
    tasks: [],
    stats: { total: 0, batch: 0, batchTotal: 0, running: 0, done: 0, failed: 0 },
  },
  batchOutputOverride: "",
  remotes: [],
  remoteBase: "",
  downloadSources: [
    { name: "gh-proxy.com", prefix: "https://gh-proxy.com/", enabled: true },
    { name: "ghproxy.vip", prefix: "https://ghproxy.vip/", enabled: true },
    { name: "GitHub 官方", prefix: "", enabled: true },
  ],
  selfCheck: [],
  notes: "",
  sourceOverride: "",
  testOverride: "",
  lastAction: "",
  dryRunNote: "",
  draftMeta: {
    publisher: "",
    title: "",
    contributor: "",
    version: "1.0.0",
    date: new Date().toISOString().slice(0, 10),
    comment: "",
  },
  dropping: false,
  confirm: null,
  palette: false,
};

type Action =
  | { type: "patch"; patch: Partial<UiState> }
  | { type: "overlay"; id: OverlayId; open: boolean }
  | { type: "dismissToast"; id: number }
  | { type: "event"; ev: HostEvent };

let logSeq = 1;
let toastSeq = 1;

function reducer(state: UiState, action: Action): UiState {
  if (action.type === "patch") return { ...state, ...action.patch };
  if (action.type === "overlay") {
    return {
      ...state,
      overlays: { ...state.overlays, [action.id]: action.open },
      palette: action.id === "palette" ? action.open : state.palette,
    };
  }
  if (action.type === "dismissToast") {
    return { ...state, toasts: state.toasts.filter((t) => t.id !== action.id) };
  }
  const ev = action.ev;
  switch (ev.type) {
    case "hello":
      return {
        ...state,
        info: ev.info,
        remoteBase: ev.info.onlineBase,
        downloadSources: ev.info.downloadSources?.length ? ev.info.downloadSources : state.downloadSources,
      };
    case "workspace":
      return { ...state, workspace: ev.workspace };
    case "library":
      // Selection comes from the host's uiSync receipt, including after a rescan.
      return { ...state, library: ev.entries };
    case "remoteIndex":
      return { ...state, remotes: ev.items, remoteBase: ev.base, remoteError: ev.error, lastAction: ev.error ? `索引失败：${ev.error}` : `索引拉取成功：共 ${ev.items.length} 条` };
    case "downloadSources":
      return { ...state, downloadSources: ev.sources };
    case "job": {
      let restoreError = state.restoreError;
      if (ev.kind === "restore") {
        if (ev.status === "error") restoreError = ev.error || ev.text;
        else if (ev.status === "running" || ev.status === "success") restoreError = undefined;
      }
      return {
        ...state,
        job: { kind: ev.kind, status: ev.status, progress: ev.progress, text: ev.text, error: ev.error },
        restoreError,
        lastAction: ev.text || state.lastAction,
        dryRunNote: ev.kind === "dry-run" && ev.status === "success" ? ev.text : state.dryRunNote,
      };
    }
    case "log": {
      const recent = state.logs.slice(-4);
      if (recent.some((x) => x.message === ev.entry.message && x.source === ev.entry.source && x.level === ev.entry.level)) {
        return state;
      }
      return { ...state, logs: [...state.logs, { id: logSeq++, ...ev.entry }].slice(-5000) };
    }
    case "toast": {
      const next = { id: toastSeq++, ...ev };
      const filtered = state.toasts.filter((x) => x.title !== ev.title);
      return { ...state, toasts: [...filtered, next].slice(-3) };
    }
    case "restoreTasks":
      return { ...state, restoreTasks: ev.tasks, restoreStats: ev.stats, mining: ev.mining };
    case "collect":
      return { ...state, collect: ev };
    case "batch": {
      const { tasks, stats, busy, sessionId, batchId, error, outputDir } = ev;
      return {
        ...state,
        batch: { tasks, stats, busy, sessionId, batchId, error, outputDir, state: ev.state ?? (stats.running > 0 ? "running" : "idle") },
      };
    }
    case "selfCheck":
      return { ...state, selfCheck: ev.items };
    case "notes":
      return { ...state, notes: ev.text, overlays: { ...state.overlays, notes: true } };
    case "picked":
      if (ev.kind === "source") return { ...state, sourceOverride: ev.path };
      if (ev.kind === "test") return { ...state, testOverride: ev.path };
      return state;
    case "overlayHint":
      return { ...state, overlays: { ...state.overlays, [ev.overlay]: ev.open } };
    case "hostConfirm":
      return {
        ...state,
        confirm: {
          title: ev.title,
          body: ev.body,
          ok: ev.ok,
          cancel: ev.cancel,
          danger: ev.danger,
          resolve: (ok) => {
            if (!bridgeRef) bridgeRef = createHostBridge();
            bridgeRef.post({ id: nextReqId(), type: "confirmReply", action: ev.action, accepted: ok });
          },
        },
      };
    case "uiSync": {
      // Explicit navigation arrives as a single field. Older hosts also send
      // the Win32 tab and log drawer state in unrelated business snapshots.
      if (Object.keys(ev.patch).length === 1) return { ...state, ...ev.patch };
      const { tab, logOpen, ...patch } = ev.patch;
      return { ...state, ...patch };
    }
    default:
      return state;
  }
}

interface Store extends UiState {
  t: Messages;
  interactionBusy: boolean;
  send: (msg: HostPayload, files?: File[]) => void;
  set: (patch: Partial<UiState>) => void;
  openOverlay: (id: OverlayId, open?: boolean) => void;
  dismissToast: (id: number) => void;
  ask: (spec: Omit<ConfirmSpec, "resolve">) => Promise<boolean>;
  notify: (title: string, body?: string, level?: ToastItem["level"]) => void;
}

const Ctx = createContext<Store | null>(null);
const PREFS_KEY = "yua-shell-prefs";
let bridgeRef: HostBridge | null = null;

function withSavedPrefs(base: UiState): UiState {
  // Read before the persistence effect, including when StrictMode remounts it.
  try {
    const saved = localStorage.getItem(PREFS_KEY);
    if (!saved) return base;
    const prefs = JSON.parse(saved);
    if (!prefs || typeof prefs !== "object") return base;
    return {
      ...base,
      theme: prefs.theme === "dark" || prefs.theme === "light" ? prefs.theme : base.theme,
      locale: prefs.locale === "en" || prefs.locale === "zh" ? prefs.locale : base.locale,
      accent: typeof prefs.accent === "string" ? prefs.accent : base.accent,
      ...readInkPreference(prefs.inkMode, prefs.ink),
    };
  } catch {
    return base;
  }
}

export function StoreProvider({ children }: { children: ReactNode }) {
  const [state, dispatch] = useReducer(reducer, initial, withSavedPrefs);

  useEffect(() => {
    // Only the accent-dependent colours that need a contrast check are computed
    // here; styles/shell/tokens.css derives every surface from --accent and --ink.
    const root = document.documentElement;
    root.dataset.theme = state.theme;
    root.lang = state.locale === "en" ? "en" : "zh-CN";
    const accent = parseHex(state.accent);
    const { fill, on } = accentFill(accent);
    root.style.setProperty("--accent", toCss(accent));
    root.style.setProperty("--accent-fill", toCss(fill));
    root.style.setProperty("--accent-on", toCss(on));
    root.style.setProperty("--accent-text", toCss(accentText(accent, state.theme)));
    root.style.setProperty("--ink", effectiveInk(state.theme, state.inkMode, state.ink));
  }, [state.theme, state.locale, state.accent, state.inkMode, state.ink]);

  useEffect(() => {
    const { theme, locale, accent, inkMode, ink } = state;
    try {
      localStorage.setItem(PREFS_KEY, JSON.stringify({ theme, locale, accent, inkMode, ink }));
    } catch { /* Preferences remain usable for this run if storage is unavailable. */ }
  }, [state.theme, state.locale, state.accent, state.inkMode, state.ink]);

  useEffect(() => {
    if (!bridgeRef) bridgeRef = createHostBridge();
    const unsub = bridgeRef.subscribe((ev) => dispatch({ type: "event", ev }));
    bridgeRef.post({ id: nextReqId(), type: "ready" });
    return unsub;
  }, []);

  const send = useCallback((msg: HostPayload, files?: File[]) => {
    if (!bridgeRef) bridgeRef = createHostBridge();
    bridgeRef.post(Object.assign({ id: nextReqId() }, msg) as HostRequest, files);
  }, []);

  const set = useCallback((patch: Partial<UiState>) => dispatch({ type: "patch", patch }), []);

  const openOverlay = useCallback((id: OverlayId, open = true) => {
    dispatch({ type: "overlay", id, open });
  }, []);

  const dismissToast = useCallback((id: number) => {
    dispatch({ type: "dismissToast", id });
  }, []);

  const notify = useCallback((title: string, body = "", level: ToastItem["level"] = "info") => {
    dispatch({ type: "event", ev: { type: "toast", level, title, body } });
  }, []);

  const ask = useCallback((spec: Omit<ConfirmSpec, "resolve">) => {
    return new Promise<boolean>((resolve) => {
      dispatch({
        type: "patch",
        patch: {
          confirm: {
            ...spec,
            resolve: (ok) => {
              dispatch({ type: "patch", patch: { confirm: null } });
              resolve(ok);
            },
          },
        },
      });
    });
  }, []);

  const value = useMemo<Store>(() => ({
    ...state,
    t: messages(state.locale),
    interactionBusy: targetInteractionBusy({
      jobStatus: state.job.status,
      restoreTasks: state.restoreTasks,
      batch: state.batch,
    }),
    send,
    set,
    openOverlay,
    dismissToast,
    ask,
    notify,
  }), [state, send, set, openOverlay, dismissToast, ask, notify]);

  useEffect(() => {
    window.__YUA_STATE__ = state;
  }, [state]);

  return <Ctx.Provider value={value}>{children}</Ctx.Provider>;
}

export function useStore() {
  const s = useContext(Ctx);
  if (!s) throw new Error("store");
  return s;
}
