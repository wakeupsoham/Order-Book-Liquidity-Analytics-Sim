const RETRY_MS = 5_000;

/** Joins a live stream to history fetched over HTTP. Items that arrive while the
 *  history is being fetched wait for it, so nothing is lost or out of order. */
export class Backfill<T> {
  private waiting: T[] | null = null;
  private request = 0;
  private retry: ReturnType<typeof setTimeout> | undefined;
  private readonly fetchHistory: () => Promise<T[]>;
  private readonly onHistory: (items: T[]) => void;
  private readonly onLive: (items: T[]) => void;
  private readonly onError: (error: unknown) => void;

  constructor(options: {
    fetchHistory: () => Promise<T[]>;
    onHistory: (items: T[]) => void;
    onLive: (items: T[]) => void;
    onError: (error: unknown) => void;
  }) {
    this.fetchHistory = options.fetchHistory;
    this.onHistory = options.onHistory;
    this.onLive = options.onLive;
    this.onError = options.onError;
  }

  live(items: T[]): void {
    if (this.waiting) this.waiting.push(...items);
    else this.onLive(items);
  }

  /** Call on connecting, and whenever items are known to be missing. */
  async sync(): Promise<void> {
    clearTimeout(this.retry);
    const request = ++this.request;
    this.waiting ??= [];
    let history: T[] | null = null;
    let failure: unknown;
    try {
      history = await this.fetchHistory();
    } catch (error) {
      failure = error;
    }
    if (request !== this.request) return; // a newer call took over
    const waiting = this.waiting;
    this.waiting = null;
    if (history) this.onHistory(history);
    this.onLive(waiting);
    if (!history) {
      this.onError(failure);
      this.retry = setTimeout(() => void this.sync(), RETRY_MS);
    }
  }

  stop(): void {
    clearTimeout(this.retry);
    this.request += 1;
    this.waiting = null;
  }
}
