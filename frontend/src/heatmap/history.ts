import { type Column, mergeColumns, TOUCH_MS } from "./column.ts";

/** A bounded run of columns. Slot `sequence % capacity` holds each one, which is
 *  also its place in the GPU texture. */
export class Level {
  /** Sequence number after the newest column. */
  count = 0;
  /** Changes when earlier columns were replaced, so everything must be redrawn. */
  generation = 0;
  /** Changes with every push or replacement. */
  revision = 0;
  readonly capacity: number;
  private slots: (Column | undefined)[] = [];

  constructor(capacity: number) {
    this.capacity = capacity;
  }

  get first(): number {
    return Math.max(0, this.count - this.capacity);
  }

  get newest(): Column | undefined {
    return this.count > 0 ? this.at(this.count - 1) : undefined;
  }

  at(sequence: number): Column {
    return this.slots[sequence % this.capacity]!;
  }

  push(column: Column): void {
    this.slots[this.count % this.capacity] = column;
    this.count += 1;
    this.revision += 1;
  }

  replaceNewest(column: Column): void {
    this.slots[(this.count - 1) % this.capacity] = column;
    this.revision += 1;
  }

  clear(): void {
    this.slots = [];
    this.count = 0;
    this.generation += 1;
    this.revision += 1;
  }

  /** Sequence number of the first column ending after `time`. */
  search(time: number): number {
    let low = this.first;
    let high = this.count;
    while (low < high) {
      const middle = (low + high) >> 1;
      if (this.at(middle).end > time) high = middle;
      else low = middle + 1;
    }
    return low;
  }

  /** The column covering `time`, if any. */
  covering(time: number): Column | null {
    const sequence = this.search(time);
    if (sequence >= this.count) return null;
    const column = this.at(sequence);
    return column.start <= time ? column : null;
  }

  *between(from: number, to: number): Generator<Column> {
    for (let i = this.search(from); i < this.count; i++) {
      const column = this.at(i);
      if (column.start >= to) return;
      yield column;
    }
  }
}

/** Columns per merged column at each level. */
const FACTORS = [1, 4, 16] as const;

/** Recent columns at several time resolutions, so that a long window can be drawn
 *  without skipping any. Merged columns never span an outage. */
export class HeatmapHistory {
  readonly levels: readonly Level[];
  readonly columnMs: number;
  private groups: { key: number; columns: Column[] }[] = [];

  constructor(historyMs: number, columnMs: number) {
    this.columnMs = columnMs;
    // Outages cut columns short, so a level can hold more than its time suggests.
    this.levels = FACTORS.map((f) => new Level(Math.ceil((historyMs / (columnMs * f)) * 1.05) + 8));
    this.reset();
  }

  /** Add columns in any order. Repeats are ignored. */
  merge(columns: readonly Column[]): void {
    const raw = this.levels[0]!;
    const newest = raw.newest;
    const added = columns.filter((c) => c.end > c.start);
    if (added.length === 0) return;
    let previous = newest?.start ?? -Infinity;
    const inOrder = added.every((c) => {
      const later = c.start > previous;
      previous = c.start;
      return later;
    });
    if (inOrder) {
      for (const c of added) this.append(c);
      return;
    }
    const byStart = new Map<number, Column>();
    if (newest && newest.bin === added.at(-1)!.bin) {
      for (let i = raw.first; i < raw.count; i++) byStart.set(raw.at(i).start, raw.at(i));
    }
    let fresh = byStart.size === 0;
    for (const c of added) {
      if (!byStart.has(c.start)) fresh = true;
      byStart.set(c.start, c);
    }
    if (!fresh) return;
    this.reset();
    for (const c of [...byStart.values()].sort((a, b) => a.start - b.start)) this.append(c);
  }

  /** The most detailed level whose columns are at least a pixel wide. */
  levelFor(msPerPixel: number): Level {
    const index = FACTORS.findIndex((f) => f * this.columnMs >= msPerPixel);
    return this.levels[index === -1 ? FACTORS.length - 1 : index]!;
  }

  private reset(): void {
    for (const level of this.levels) level.clear();
    this.groups = FACTORS.map(() => ({ key: NaN, columns: [] }));
  }

  private append(column: Column): void {
    const newest = this.levels[0]!.newest;
    // Rows of another height cannot be drawn on the same grid.
    if (newest && newest.bin !== column.bin) this.reset();
    const touching = newest !== undefined && Math.abs(column.start - newest.end) < TOUCH_MS;
    FACTORS.forEach((factor, i) => {
      const level = this.levels[i]!;
      if (factor === 1) {
        level.push(column);
        return;
      }
      const group = this.groups[i]!;
      // Half a column early, because clocks jitter around the boundary.
      const key = Math.floor((column.start + this.columnMs / 2) / (this.columnMs * factor));
      if (key === group.key && touching) {
        group.columns.push(column);
        level.replaceNewest(mergeColumns(group.columns));
      } else {
        this.groups[i] = { key, columns: [column] };
        level.push(column);
      }
    });
  }
}
