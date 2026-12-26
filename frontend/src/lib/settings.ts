import { useCallback, useState } from "react";
import type { ChartSettings } from "../heatmap/chart.ts";
import { EVENT_KINDS, type EventKind } from "./events.ts";

export type Settings = Omit<ChartSettings, "bucket"> & {
  /** Events from price buckets, or from single price levels. */
  detector: "bucket" | "level";
  spanMs: number;
  halfBps: number;
};

export const DEFAULTS: Settings = {
  palette: "sides",
  curve: "sqrt",
  measure: "average",
  saturation: 0.99,
  strip: "volume",
  quotes: true,
  trades: true,
  events: true,
  kinds: Object.keys(EVENT_KINDS) as EventKind[],
  detector: "bucket",
  spanMs: 5 * 60_000,
  halfBps: 10,
};

const ALLOWED: { [K in keyof Settings]?: readonly Settings[K][] } = {
  palette: ["sides", "thermal"],
  curve: ["linear", "sqrt", "log"],
  measure: ["average", "peak"],
  strip: ["volume", "imbalance", "ofi", "volatility", "none"],
  detector: ["bucket", "level"],
};

/** Saved settings may be from another version, so take only what still makes sense. */
export function restore(saved: string | null): Settings {
  let parsed: unknown;
  try {
    parsed = JSON.parse(saved ?? "null");
  } catch {
    return DEFAULTS;
  }
  if (typeof parsed !== "object" || parsed === null) return DEFAULTS;
  const out: Record<string, unknown> = { ...DEFAULTS };
  for (const [name, value] of Object.entries(parsed)) {
    if (!(name in DEFAULTS)) continue;
    const key = name as keyof Settings;
    const allowed = ALLOWED[key] as readonly unknown[] | undefined;
    if (key === "kinds") {
      if (Array.isArray(value)) out.kinds = value.filter((k) => k in EVENT_KINDS);
    } else if (allowed ? allowed.includes(value) : typeof value === typeof DEFAULTS[key]) {
      out[key] = value;
    }
  }
  const settings = out as unknown as Settings;
  const sane =
    settings.saturation > 0 &&
    settings.saturation <= 1 &&
    settings.spanMs > 0 &&
    settings.halfBps > 0;
  return sane ? settings : DEFAULTS;
}

const KEY = "obl-settings";

export function useSettings(): [Settings, (change: Partial<Settings>) => void] {
  const [settings, set] = useState(() => {
    try {
      return restore(localStorage.getItem(KEY));
    } catch {
      return DEFAULTS; // storage is blocked in this browser
    }
  });
  const change = useCallback((changes: Partial<Settings>) => {
    set((old) => {
      const next = { ...old, ...changes };
      try {
        localStorage.setItem(KEY, JSON.stringify(next));
      } catch {
        // Not remembered, which is harmless.
      }
      return next;
    });
  }, []);
  return [settings, change];
}
