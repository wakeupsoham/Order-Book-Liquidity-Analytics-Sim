/** Round positions for axis labels. */

const TIME_STEPS_S = [1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 900];

export function priceStep(span: number, maxLabels: number, tick: number): number {
  const least = Math.max(span / Math.max(1, maxLabels), tick);
  const unit = 10 ** Math.floor(Math.log10(least) + 1e-9);
  const step = [1, 2, 5, 10].find((m) => m * unit >= least * (1 - 1e-9))! * unit;
  return step;
}

export function timeStep(spanMs: number, maxLabels: number): number {
  const least = spanMs / Math.max(1, maxLabels) / 1e3;
  return (TIME_STEPS_S.find((s) => s >= least) ?? TIME_STEPS_S.at(-1)!) * 1e3;
}

/** Multiples of `step` within the range. */
export function ticks(from: number, to: number, step: number): number[] {
  const out: number[] = [];
  for (let i = Math.ceil(from / step - 1e-9); i * step <= to; i++) out.push(i * step);
  return out;
}
