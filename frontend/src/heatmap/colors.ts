/** Colour ramps, interpolated in OKLab so that equal steps look equal. */

export type Palette = "sides" | "thermal";
export type Curve = "linear" | "sqrt" | "log";
type Rgb = [number, number, number];

/** Plain background where the book is known to be empty. */
export const EMPTY = "#0b0d10";
/** Where nothing is known: outages, and prices beyond the recorded band. */
export const NO_DATA = "#1b1f25";

const RAMPS: Record<"bid" | "ask" | "thermal", string[]> = {
  bid: [EMPTY, "#0e2c55", "#1757ac", "#338ced", "#84b9f3", "#e4f1ff"],
  ask: [EMPTY, "#4a1d08", "#94400f", "#e76624", "#f7a57a", "#ffeee2"],
  thermal: [EMPTY, "#33204f", "#7b2a68", "#cf4a4b", "#f59d3d", "#fdf3b8"],
};
const STEPS = 256;

const channels = (hex: string): Rgb => [
  parseInt(hex.slice(1, 3), 16),
  parseInt(hex.slice(3, 5), 16),
  parseInt(hex.slice(5, 7), 16),
];

function toOklab(hex: string): Rgb {
  const [r, g, b] = channels(hex).map((v) => {
    const c = v / 255;
    return c <= 0.04045 ? c / 12.92 : ((c + 0.055) / 1.055) ** 2.4;
  }) as Rgb;
  const l = Math.cbrt(0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b);
  const m = Math.cbrt(0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b);
  const s = Math.cbrt(0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b);
  return [
    0.2104542553 * l + 0.793617785 * m - 0.0040720468 * s,
    1.9779984951 * l - 2.428592205 * m + 0.4505937099 * s,
    0.0259040371 * l + 0.7827717662 * m - 0.808675766 * s,
  ];
}

function fromOklab([L, a, b]: Rgb): Rgb {
  const l = (L + 0.3963377774 * a + 0.2158037573 * b) ** 3;
  const m = (L - 0.1055613458 * a - 0.0638541728 * b) ** 3;
  const s = (L - 0.0894841775 * a - 1.291485548 * b) ** 3;
  const linear: Rgb = [
    4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s,
    -1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s,
    -0.0041960863 * l - 0.7034186147 * m + 1.707614701 * s,
  ];
  return linear.map((v) => {
    const c = v <= 0.0031308 ? 12.92 * v : 1.055 * Math.max(v, 0) ** (1 / 2.4) - 0.055;
    return Math.round(255 * Math.min(1, Math.max(0, c)));
  }) as Rgb;
}

export const lightness = (rgb: Rgb): number =>
  toOklab(`#${rgb.map((v) => v.toString(16).padStart(2, "0")).join("")}`)[0];

/** `STEPS` RGBA colours for bids, then as many for asks. */
export function colorTable(palette: Palette): Uint8Array {
  const out = new Uint8Array(2 * STEPS * 4);
  (["bid", "ask"] as const).forEach((side, row) => {
    const stops = RAMPS[palette === "sides" ? side : "thermal"].map(toOklab);
    for (let i = 0; i < STEPS; i++) {
      const x = (i / (STEPS - 1)) * (stops.length - 1);
      const k = Math.min(stops.length - 2, Math.floor(x));
      const mix = stops[k]!.map((v, c) => v + (stops[k + 1]![c]! - v) * (x - k)) as Rgb;
      out.set([...fromOklab(mix), 255], 4 * (row * STEPS + i));
    }
  });
  return out;
}

export function cssColor(table: Uint8Array, side: "bid" | "ask", intensity: number): string {
  const at = 4 * ((side === "ask" ? STEPS : 0) + Math.round(intensity * (STEPS - 1)));
  return `rgb(${table[at]!} ${table[at + 1]!} ${table[at + 2]!})`;
}

export const LOG_STRENGTH = 100;

/** Quantity to a position on the ramp, 0 to 1. The shader does the same. */
export function intensity(quantity: number, max: number, curve: Curve): number {
  if (!(quantity > 0) || !(max > 0)) return 0;
  const x = Math.min(1, quantity / max);
  if (curve === "sqrt") return Math.sqrt(x);
  if (curve === "log") return Math.log1p(LOG_STRENGTH * x) / Math.log1p(LOG_STRENGTH);
  return x;
}

/** Round up to two digits, so that the scale does not flicker. */
export function niceCeil(x: number): number {
  if (!(x > 0)) return 0;
  const unit = 10 ** (Math.floor(Math.log10(x)) - 1);
  return Math.ceil(x / unit - 1e-9) * unit;
}
