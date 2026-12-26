const KEPT = 600;
const EVERY = 10;

/** The typical time from an exchange timestamp to local receipt, including any
 *  clock difference. A median, because network pauses of seconds are common and
 *  must not move everything drawn with it. */
export class LagEstimate {
  /** Milliseconds. Negative if the local clock is behind the exchange's. */
  value = 0;
  private samples: number[] = [];
  private seen = 0;

  add(lagMs: number): void {
    this.samples[this.seen % KEPT] = lagMs;
    this.seen += 1;
    if (this.seen > EVERY && this.seen % EVERY !== 0) return;
    const sorted = [...this.samples].sort((a, b) => a - b);
    this.value = sorted[sorted.length >> 1]!;
  }
}
