import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";
import { Backfill } from "./backfill.ts";
import { LagEstimate } from "./lag.ts";
import { appendNewer } from "./market.ts";
import { linkStatus, type MessageStatus } from "./status.ts";
import { SILENCE_MS, Stream } from "./stream.ts";

const LIVE: MessageStatus = { state: "LIVE", valid: true, data_age_ms: 40, server_ts_us: 0 };

describe("linkStatus", () => {
  it("ages the last message, and stops trusting it after silence", () => {
    const heard = { status: LIVE, at: 1000 };
    expect(linkStatus(heard, 1100)).toEqual({ state: "LIVE", valid: true, ageMs: 140 });
    expect(linkStatus(heard, 1000 + SILENCE_MS + 1)).toMatchObject({
      state: "DISCONNECTED",
      valid: false,
    });
    expect(linkStatus(null, 0).valid).toBe(false);
  });

  it("repeats what the server says about the exchange", () => {
    const status: MessageStatus = { ...LIVE, state: "STALE", valid: false, data_age_ms: null };
    expect(linkStatus({ status, at: 0 }, 5)).toEqual({ state: "STALE", valid: false, ageMs: null });
  });
});

describe("LagEstimate", () => {
  it("is available at once, and ignores pauses", () => {
    const lag = new LagEstimate();
    lag.add(-200);
    expect(lag.value).toBe(-200);
    for (let i = 0; i < 200; i++) lag.add(-200 + (i % 5));
    for (let i = 0; i < 40; i++) lag.add(2000);
    expect(lag.value).toBeLessThan(-190);
  });

  it("follows a lasting change", () => {
    const lag = new LagEstimate();
    for (let i = 0; i < 600; i++) lag.add(10);
    for (let i = 0; i < 400; i++) lag.add(90);
    expect(lag.value).toBe(90);
  });
});

describe("appendNewer", () => {
  it("drops repeats and keeps the newest", () => {
    const id = (n: number) => n;
    expect(appendNewer([1, 2, 3], [2, 3, 4, 5], id, 4)).toEqual([2, 3, 4, 5]);
    const same = [1, 2];
    expect(appendNewer(same, [1], id, 4)).toBe(same);
  });
});

describe("Backfill", () => {
  const setup = (fetchHistory: () => Promise<number[]>) => {
    const log: [string, number[]][] = [];
    const errors: unknown[] = [];
    const backfill = new Backfill<number>({
      fetchHistory,
      onHistory: (items) => log.push(["history", items]),
      onLive: (items) => log.push(["live", items]),
      onError: (e) => errors.push(e),
    });
    return { backfill, log, errors };
  };

  it("holds live items until the history before them has arrived", async () => {
    let answer!: (items: number[]) => void;
    const { backfill, log } = setup(() => new Promise((resolve) => (answer = resolve)));
    const done = backfill.sync();
    backfill.live([4]);
    backfill.live([5]);
    expect(log).toEqual([]);
    answer([1, 2, 3, 4]);
    await done;
    backfill.live([6]);
    expect(log).toEqual([
      ["history", [1, 2, 3, 4]],
      ["live", [4, 5]],
      ["live", [6]],
    ]);
  });

  it("uses only the latest of overlapping requests, and loses nothing", async () => {
    const answers: ((items: number[]) => void)[] = [];
    const { backfill, log } = setup(() => new Promise((resolve) => answers.push(resolve)));
    const first = backfill.sync();
    backfill.live([7]);
    const second = backfill.sync();
    backfill.live([8]);
    answers[1]!([6, 7]);
    answers[0]!([1]);
    await Promise.all([first, second]);
    expect(log).toEqual([
      ["history", [6, 7]],
      ["live", [7, 8]],
    ]);
  });

  it("shows live items if the history fails, reports it, and tries again", async () => {
    vi.useFakeTimers();
    const fetchHistory = vi
      .fn<() => Promise<number[]>>()
      .mockRejectedValueOnce(new Error("down"))
      .mockResolvedValue([1]);
    const { backfill, log, errors } = setup(fetchHistory);
    const done = backfill.sync();
    backfill.live([2]);
    await done;
    expect(log).toEqual([["live", [2]]]);
    expect(errors).toHaveLength(1);
    await vi.advanceTimersByTimeAsync(5_000);
    expect(log[1]).toEqual(["history", [1]]);
    backfill.stop();
    vi.useRealTimers();
  });
});

class FakeSocket {
  static all: FakeSocket[] = [];
  binaryType = "blob";
  onopen: (() => void) | null = null;
  onmessage: ((e: { data: string }) => void) | null = null;
  onclose: (() => void) | null = null;
  closed = false;
  constructor() {
    FakeSocket.all.push(this);
  }
  close() {
    this.closed = true;
  }
}

describe("Stream", () => {
  beforeEach(() => {
    vi.useFakeTimers();
    vi.stubGlobal("WebSocket", FakeSocket);
    FakeSocket.all = [];
  });
  afterEach(() => {
    vi.useRealTimers();
    vi.unstubAllGlobals();
  });
  const count = () => FakeSocket.all.length;

  it("reconnects, waiting longer after each failure", () => {
    vi.spyOn(Math, "random").mockReturnValue(1);
    const onOpen = vi.fn();
    const stream = new Stream("ws://x", { onOpen, onMessage: vi.fn() });
    const delays: number[] = [];
    for (let i = 0; i < 8; i++) {
      FakeSocket.all.at(-1)!.onclose!();
      const before = count();
      let waited = 0;
      while (count() === before) {
        vi.advanceTimersByTime(50);
        waited += 50;
      }
      delays.push(waited);
    }
    expect(delays).toEqual([250, 500, 1000, 2000, 4000, 8000, 10_000, 10_000]);
    FakeSocket.all.at(-1)!.onopen!();
    FakeSocket.all.at(-1)!.onmessage!({ data: "x" });
    FakeSocket.all.at(-1)!.onclose!();
    vi.advanceTimersByTime(250); // a working connection starts the count again
    expect(count()).toBe(10);
    expect(onOpen).toHaveBeenCalledTimes(1);
    stream.stop();
    vi.restoreAllMocks();
  });

  it("gives up on a connection that is open but silent", () => {
    const stream = new Stream("ws://x", { onOpen: vi.fn(), onMessage: vi.fn() });
    const [first] = FakeSocket.all;
    for (let i = 0; i < 5; i++) {
      vi.advanceTimersByTime(5_000);
      first!.onmessage!({ data: "x" });
    }
    expect(first!.closed).toBe(false);
    vi.advanceTimersByTime(8_300);
    expect(first!.closed).toBe(true);
    expect(count()).toBe(2);
    stream.stop();
  });

  it("stays closed once stopped", () => {
    const stream = new Stream("ws://x", { onOpen: vi.fn(), onMessage: vi.fn() });
    stream.stop();
    vi.advanceTimersByTime(60_000);
    expect(count()).toBe(1);
    expect(FakeSocket.all[0]!.closed).toBe(true);

    const waiting = new Stream("ws://x", { onOpen: vi.fn(), onMessage: vi.fn() });
    FakeSocket.all[1]!.onclose!();
    waiting.stop(); // while waiting to reconnect
    vi.advanceTimersByTime(60_000);
    expect(count()).toBe(2);
  });
});
