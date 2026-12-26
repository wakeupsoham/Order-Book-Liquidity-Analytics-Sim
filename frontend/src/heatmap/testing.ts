/** Helpers for tests. */

import type { Column } from "./column.ts";

export interface Rows {
  first: number;
  average: number[];
  peak?: number[];
}

export function makeColumn(start: number, end: number, bids: Rows, asks: Rows, bin = 1): Column {
  return {
    start,
    end,
    bin,
    bidFirst: bids.first,
    bidRows: bids.average.length,
    askFirst: asks.first,
    askRows: asks.average.length,
    bestBid: (bids.first + bids.average.length - 1) * bin,
    bestAsk: asks.first * bin,
    cells: new Float32Array([
      ...bids.average,
      ...(bids.peak ?? bids.average),
      ...asks.average,
      ...(asks.peak ?? asks.average),
    ]),
  };
}

/** The documented binary layout, written independently of the backend. */
export function encodeColumn(c: Column, index = 0): ArrayBuffer {
  const buffer = new ArrayBuffer(72 + 4 * c.cells.length);
  const view = new DataView(buffer);
  view.setUint16(0, 1, true);
  view.setUint16(2, c.bidRows, true);
  view.setUint16(4, c.askRows, true);
  view.setUint32(8, index, true);
  view.setUint32(12, buffer.byteLength, true);
  const numbers = [c.start, c.end, c.bin, c.bidFirst * c.bin, c.askFirst * c.bin];
  [...numbers, c.bestBid, c.bestAsk].forEach((v, i) => view.setFloat64(16 + 8 * i, v, true));
  new Float32Array(buffer, 72).set(c.cells);
  return buffer;
}

export function join(...buffers: ArrayBuffer[]): ArrayBuffer {
  const out = new Uint8Array(buffers.reduce((n, b) => n + b.byteLength, 0));
  let at = 0;
  for (const b of buffers) {
    out.set(new Uint8Array(b), at);
    at += b.byteLength;
  }
  return out.buffer;
}

/** Repeatable random numbers from 0 to 1. */
export function random(seed: number): () => number {
  let state = seed;
  return () => {
    state = (Math.imul(state, 1664525) + 1013904223) >>> 0;
    return state / 2 ** 32;
  };
}
