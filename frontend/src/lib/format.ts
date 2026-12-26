/** Numbers and times as text. */

const fixed = new Map<number, Intl.NumberFormat>();

export function price(value: number, decimals: number): string {
  let format = fixed.get(decimals);
  if (!format) {
    format = new Intl.NumberFormat("en-US", {
      minimumFractionDigits: decimals,
      maximumFractionDigits: decimals,
    });
    fixed.set(decimals, format);
  }
  return format.format(value);
}

/** Four significant digits, never in scientific notation. */
export function quantity(value: number): string {
  const size = Math.abs(value);
  if (size === 0) return "0";
  if (size >= 999_950) return `${(value / 1e6).toFixed(2)}M`;
  if (size >= 9_999.5) return `${(value / 1e3).toFixed(1)}k`;
  if (size >= 999.95) return value.toFixed(0);
  if (size >= 99.995) return value.toFixed(1);
  if (size >= 9.9995) return value.toFixed(2);
  if (size >= 0.99995) return value.toFixed(3);
  return size < 0.0001 ? "<0.0001" : value.toFixed(4);
}

/** Put a sign on `text`, which shows `value`. Nothing that rounds to zero has one. */
export function signed(value: number, text: string): string {
  if (!/[1-9]/.test(text)) return text.replace("-", "");
  return value > 0 ? `+${text}` : text.replace("-", "−");
}

export const NONE = "–";

export function orNone<T>(value: T | null | undefined, show: (value: T) => string): string {
  return value === null || value === undefined ? NONE : show(value);
}

const pad = (n: number, width = 2) => String(n).padStart(width, "0");

/** Local time of day. */
export function time(ms: number, digits: 0 | 1 | 3 = 0): string {
  const d = new Date(ms);
  const text = `${pad(d.getHours())}:${pad(d.getMinutes())}:${pad(d.getSeconds())}`;
  if (digits === 0) return text;
  return `${text}.${pad(d.getMilliseconds(), 3).slice(0, digits)}`;
}

export function duration(ms: number): string {
  if (ms < 1_000) return `${Math.round(ms)} ms`;
  if (ms < 60_000) return `${(ms / 1_000).toFixed(1)} s`;
  const seconds = Math.round(ms / 1_000);
  if (seconds < 3_600) return `${Math.floor(seconds / 60)}m ${pad(seconds % 60)}s`;
  return `${Math.floor(seconds / 3_600)}h ${pad(Math.floor((seconds % 3_600) / 60))}m`;
}
