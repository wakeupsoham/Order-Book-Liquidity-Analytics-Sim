/** Heat map columns: decoding the binary format of docs/API.md, and merging. */

const HEADER_BYTES = 72;
const VERSION = 1;
/** Columns closer than this in time are treated as touching. */
export const TOUCH_MS = 1;

export interface Column {
  /** Milliseconds since 1970. */
  start: number;
  end: number;
  /** Height of a row, in price. A row's index is its lower price / `bin`. */
  bin: number;
  bidFirst: number;
  bidRows: number;
  askFirst: number;
  askRows: number;
  bestBid: number;
  bestAsk: number;
  /** Bid averages, bid peaks, ask averages, ask peaks. NaN is unknown. */
  cells: Float32Array;
}

export interface Cell {
  average: number;
  peak: number;
}

/** Decode columns laid end to end. The result refers to `buffer`. */
export function decodeColumns(buffer: ArrayBuffer): Column[] {
  const view = new DataView(buffer);
  const out: Column[] = [];
  let at = 0;
  while (at < buffer.byteLength) {
    if (at + HEADER_BYTES > buffer.byteLength) throw new Error("heat map column is cut short");
    const version = view.getUint16(at, true);
    if (version !== VERSION) throw new Error(`unknown heat map format ${version}`);
    const bidRows = view.getUint16(at + 2, true);
    const askRows = view.getUint16(at + 4, true);
    const length = view.getUint32(at + 12, true);
    const count = 2 * (bidRows + askRows);
    if (length !== HEADER_BYTES + 4 * count || at + length > buffer.byteLength) {
      throw new Error("heat map column has a wrong length");
    }
    const f64 = (offset: number) => view.getFloat64(at + offset, true);
    const bin = f64(32);
    out.push({
      start: f64(16),
      end: f64(24),
      bin,
      bidFirst: Math.round(f64(40) / bin),
      bidRows,
      askFirst: Math.round(f64(48) / bin),
      askRows,
      bestBid: f64(56),
      bestAsk: f64(64),
      cells: new Float32Array(buffer, at + HEADER_BYTES, count),
    });
    at += length;
  }
  return out;
}

/** What one side displayed in a row. Null if it is unknown. Between the best
 *  prices and the covered rows a side is known to be empty. */
export function cellAt(column: Column, side: "bid" | "ask", row: number): Cell | null {
  const bid = side === "bid";
  const first = bid ? column.bidFirst : column.askFirst;
  const rows = bid ? column.bidRows : column.askRows;
  if (rows === 0) return null;
  const i = row - first;
  if (bid ? i < 0 : i >= rows) return null; // beyond the band
  if (bid ? i >= rows : i < 0) return { average: 0, peak: 0 };
  const offset = bid ? 0 : 2 * column.bidRows;
  const average = column.cells[offset + i]!;
  if (Number.isNaN(average)) return null;
  return { average, peak: column.cells[offset + rows + i]! };
}

/** What a row displayed, on whichever side had more. Null if it is unknown. */
export function rowAt(column: Column, row: number): (Cell & { side: "bid" | "ask" }) | null {
  const bid = cellAt(column, "bid", row);
  const ask = cellAt(column, "ask", row);
  if ((bid?.peak ?? 0) === 0 && (ask?.peak ?? 0) === 0) {
    if ((!bid && column.bidRows > 0) || (!ask && column.askRows > 0)) return null;
    if (!bid && !ask) return null;
  }
  const askLarger = (ask?.average ?? 0) > (bid?.average ?? 0);
  return askLarger || !bid ? { ...ask!, side: "ask" } : { ...bid, side: "bid" };
}

/** One column covering several touching ones: averages weighted by time, and the
 *  largest peak. Time in which a row was unknown is left out of its average. */
export function mergeColumns(columns: readonly Column[]): Column {
  const first = columns[0]!;
  const last = columns.at(-1)!;
  if (columns.length === 1) return first;
  const extent = (side: "bid" | "ask"): [number, number] => {
    let low = Infinity;
    let high = -Infinity;
    for (const c of columns) {
      const [from, rows] = side === "bid" ? [c.bidFirst, c.bidRows] : [c.askFirst, c.askRows];
      if (rows === 0) continue;
      low = Math.min(low, from);
      high = Math.max(high, from + rows);
    }
    return high > low ? [low, high - low] : [0, 0];
  };
  const [bidFirst, bidRows] = extent("bid");
  const [askFirst, askRows] = extent("ask");
  const cells = new Float32Array(2 * (bidRows + askRows));
  const fill = (side: "bid" | "ask", from: number, rows: number, offset: number) => {
    for (let i = 0; i < rows; i++) {
      let area = 0;
      let time = 0;
      let peak = NaN;
      for (const c of columns) {
        const cell = cellAt(c, side, from + i);
        if (!cell) continue;
        const duration = c.end - c.start;
        area += cell.average * duration;
        time += duration;
        peak = Number.isNaN(peak) ? cell.peak : Math.max(peak, cell.peak);
      }
      cells[offset + i] = time > 0 ? area / time : NaN;
      cells[offset + rows + i] = peak;
    }
  };
  fill("bid", bidFirst, bidRows, 0);
  fill("ask", askFirst, askRows, 2 * bidRows);
  return {
    start: first.start,
    end: last.end,
    bin: first.bin,
    bidFirst,
    bidRows,
    askFirst,
    askRows,
    bestBid: last.bestBid,
    bestAsk: last.bestAsk,
    cells,
  };
}
