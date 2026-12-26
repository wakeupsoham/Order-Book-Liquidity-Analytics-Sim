import type { OrderBook } from "../types/api.ts";
import { SILENCE_MS } from "./stream.ts";

export type State = OrderBook["state"];

/** The fields every JSON message carries. */
export interface MessageStatus {
  state: State;
  valid: boolean;
  data_age_ms: number | null;
  server_ts_us: number;
}

/** The last status heard on a channel, and when, on the browser's own clock. */
export interface Heard {
  status: MessageStatus;
  at: number;
}

export interface LinkStatus {
  /** DISCONNECTED is the browser's own: the server has gone quiet. */
  state: State | "DISCONNECTED";
  /** Only if true may data be shown as live. */
  valid: boolean;
  ageMs: number | null;
}

export function linkStatus(heard: Heard | null, now: number): LinkStatus {
  if (!heard) return { state: "CONNECTING", valid: false, ageMs: null };
  const silence = Math.max(0, now - heard.at); // `now` may be a moment old
  const { state, valid, data_age_ms: age } = heard.status;
  const ageMs = age === null ? null : age + silence;
  if (silence > SILENCE_MS) return { state: "DISCONNECTED", valid: false, ageMs };
  return { state, valid, ageMs };
}
