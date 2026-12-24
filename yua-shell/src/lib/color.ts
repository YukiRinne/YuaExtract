import type { Theme } from "../types";

export type Rgb = [number, number, number];
export type InkMode = "auto" | "custom";

const WHITE: Rgb = [255, 255, 255];
const BLACK: Rgb = [0, 0, 0];
const DARK_TEXT: Rgb = [24, 22, 28];
const DEFAULT_ACCENT: Rgb = [212, 83, 126];
// Panel colours from styles/shell/tokens.css (--base-panel), used for contrast checks.
const PANEL: Record<Theme, Rgb> = { light: [255, 255, 255], dark: [28, 27, 31] };

export const DEFAULT_ACCENT_HEX = "#d4537e";
export const INK_LIGHT = "#1f1d23";
export const INK_DARK = "#ebeaee";
// Earlier versions saved their default colours without recording the mode.
const LEGACY_DEFAULT_INK = new Set(["#2a2440", "#ece6f2", INK_LIGHT, INK_DARK]);

export function parseHex(hex: string, fallback: Rgb = DEFAULT_ACCENT): Rgb {
  const raw = hex.trim().replace(/^#/, "");
  const full = raw.length === 3 ? raw.split("").map((c) => c + c).join("") : raw;
  if (!/^[0-9a-f]{6}$/i.test(full)) return fallback;
  const n = Number.parseInt(full, 16);
  return [(n >> 16) & 255, (n >> 8) & 255, n & 255];
}

export function mix(a: Rgb, b: Rgb, towardB: number): Rgb {
  const c = (i: number) => Math.round(a[i] + (b[i] - a[i]) * towardB);
  return [c(0), c(1), c(2)];
}

export function toCss([r, g, b]: Rgb) {
  return `rgb(${r} ${g} ${b})`;
}

function luminance([r, g, b]: Rgb) {
  const lin = (v: number) => {
    const s = v / 255;
    return s <= 0.03928 ? s / 12.92 : ((s + 0.055) / 1.055) ** 2.4;
  };
  return 0.2126 * lin(r) + 0.7152 * lin(g) + 0.0722 * lin(b);
}

export function contrast(a: Rgb, b: Rgb) {
  const x = luminance(a);
  const y = luminance(b);
  return (Math.max(x, y) + 0.05) / (Math.min(x, y) + 0.05);
}

function normalizeInk(ink: unknown) {
  const value = typeof ink === "string" ? ink.trim().toLowerCase() : "";
  return /^#[0-9a-f]{6}$/.test(value) ? value : undefined;
}

export function readInkPreference(mode: unknown, value: unknown): { inkMode: InkMode; ink: string } {
  const ink = normalizeInk(value);
  if (ink && (mode === "custom" || (mode === undefined && !LEGACY_DEFAULT_INK.has(ink)))) {
    return { inkMode: "custom", ink };
  }
  return { inkMode: "auto", ink: INK_LIGHT };
}

export function effectiveInk(theme: Theme, mode: InkMode, ink: string) {
  const custom = mode === "custom" ? normalizeInk(ink) : undefined;
  return custom ?? (theme === "dark" ? INK_DARK : INK_LIGHT);
}

/**
 * Primary-button fill and its label colour. Prefers white text, darkening the
 * accent by up to 24% to reach 4.5:1; light accents (yellow, mint…) keep their
 * hue and switch to dark text instead.
 */
export function accentFill(accent: Rgb): { fill: Rgb; on: Rgb } {
  for (let i = 0; i <= 6; i++) {
    const fill = mix(accent, BLACK, i * 0.04);
    if (contrast(WHITE, fill) >= 4.5) return { fill, on: WHITE };
  }
  let fill = accent;
  for (let i = 1; i <= 12 && contrast(DARK_TEXT, fill) < 4.5; i++) fill = mix(accent, WHITE, i * 0.05);
  return { fill, on: DARK_TEXT };
}

/** The accent as a text colour on panels, nudged toward black (light) or white (dark) until it reads at 4.5:1. */
export function accentText(accent: Rgb, theme: Theme): Rgb {
  const panel = PANEL[theme];
  const toward = theme === "dark" ? WHITE : BLACK;
  let out = accent;
  for (let i = 1; i <= 16 && contrast(out, panel) < 4.5; i++) out = mix(accent, toward, i * 0.05);
  return out;
}
