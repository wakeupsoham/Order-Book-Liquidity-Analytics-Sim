/** One WebSocket that keeps itself connected. */

/** With no message for this long, whatever is on screen is stale. The server
 *  sends something on every channel at least once a second. */
export const SILENCE_MS = 3_000;
/** With no message for this long, the connection is presumed dead. */
const GIVE_UP_MS = 8_000;
const FIRST_RETRY_MS = 250;
const LAST_RETRY_MS = 10_000;

export interface StreamHandlers {
  /** Connected, or connected again: anything in between was missed. */
  onOpen(): void;
  onMessage(data: string | ArrayBuffer): void;
}

export class Stream {
  private socket: WebSocket | null = null;
  private retry: ReturnType<typeof setTimeout> | undefined;
  private watchdog: ReturnType<typeof setTimeout> | undefined;
  private failures = 0;
  private readonly url: string;
  private readonly handlers: StreamHandlers;

  constructor(url: string, handlers: StreamHandlers) {
    this.url = url;
    this.handlers = handlers;
    this.connect();
  }

  /** Nothing can reconnect after this: every timer and handler is gone. */
  stop(): void {
    clearTimeout(this.retry);
    this.drop();
  }

  private connect(): void {
    const socket = new WebSocket(this.url);
    socket.binaryType = "arraybuffer";
    this.socket = socket;
    this.watch();
    socket.onopen = () => this.handlers.onOpen();
    socket.onmessage = (event: MessageEvent<string | ArrayBuffer>) => {
      this.watch();
      this.failures = 0;
      this.handlers.onMessage(event.data);
    };
    socket.onclose = () => this.reconnect();
  }

  private watch(): void {
    clearTimeout(this.watchdog);
    this.watchdog = setTimeout(() => this.reconnect(), GIVE_UP_MS);
  }

  private reconnect(): void {
    this.drop();
    // Random, so that many clients do not return at the same moment.
    const delay = Math.min(LAST_RETRY_MS, FIRST_RETRY_MS * 2 ** this.failures);
    this.failures += 1;
    this.retry = setTimeout(() => this.connect(), delay * (0.5 + Math.random() / 2));
  }

  private drop(): void {
    clearTimeout(this.watchdog);
    const socket = this.socket;
    this.socket = null;
    if (!socket) return;
    socket.onopen = socket.onmessage = socket.onclose = null;
    socket.close();
  }
}
