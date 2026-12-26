import { useMemo } from "react";
import { causeText, EVENT_KINDS, EVENT_NAMES, type EventKind, KIND_OF } from "../lib/events.ts";
import { duration, price, quantity, time } from "../lib/format.ts";
import type { Settings } from "../lib/settings.ts";
import type { Market } from "../services/market.ts";
import { useStore } from "../services/store.ts";
import type { LiquidityEvent } from "../types/api.ts";
import { Choice, Panel, Toggle } from "./ui.tsx";

const SHOWN = 100;

export function detail(e: LiquidityEvent, decimals: number): string {
  const cause = causeText(e.cause);
  switch (e.type) {
    case "LARGE_WALL":
      return `standing ${duration(e.duration_us / 1e3)}`;
    case "WALL_ENDED":
      return `${cause}, stood ${duration(e.duration_us / 1e3)}`;
    case "LIQUIDITY_WITHDRAWAL":
      return e.emptied ? `${cause}, emptied` : cause;
    case "POSSIBLE_MIGRATION":
      return e.to_price === null ? "" : `to ${price(e.to_price, decimals)}`;
    case "POTENTIAL_SPOOFING_LIKE_PATTERN":
      return `${e.count} times, strength ${(e.score ?? 0).toFixed(2)}`;
    case "LIQUIDITY_ABSORPTION":
      return `${quantity(e.executed_qty)} traded into it`;
    case "LIQUIDITY_ADDITION":
      return "";
  }
}

export function EventsPanel(props: {
  market: Market;
  bucket: number | null;
  settings: Settings;
  onSettings: (change: Partial<Settings>) => void;
  onSelect: (event: LiquidityEvent) => void;
}) {
  const { market, bucket, settings } = props;
  const { kinds } = settings;
  const events = useStore(market.events);
  const decimals = market.info.price_decimals;
  const shown = useMemo(() => {
    const out: LiquidityEvent[] = [];
    for (let i = events.length - 1; i >= 0 && out.length < SHOWN; i--) {
      const e = events[i]!;
      if (e.bucket_ticks === bucket && kinds.includes(KIND_OF[e.type])) out.push(e);
    }
    return out;
  }, [events, bucket, kinds]);
  return (
    <Panel
      title="Liquidity events"
      extra={
        <span
          className="truncate text-faint"
          title="Public data shows totals at each price. It does not show who placed an order, or why it changed."
        >
          inferred from public data
        </span>
      }
    >
      <div className="flex shrink-0 flex-wrap items-center gap-1 border-b border-rule px-1.5 py-1">
        {(Object.keys(EVENT_KINDS) as EventKind[]).map((kind) => (
          <Toggle
            key={kind}
            text={`${EVENT_KINDS[kind].glyph} ${EVENT_KINDS[kind].name}`}
            help={EVENT_KINDS[kind].help}
            on={kinds.includes(kind)}
            onChange={(on) =>
              props.onSettings({ kinds: on ? [...kinds, kind] : kinds.filter((k) => k !== kind) })
            }
          />
        ))}
        <Choice
          label="Watch"
          value={settings.detector}
          options={[
            { value: "bucket", text: "Price buckets" },
            { value: "level", text: "Single prices" },
          ]}
          onChange={(detector) => props.onSettings({ detector })}
        />
      </div>
      <div className="min-h-0 flex-1 overflow-y-auto">
        <table className="w-full border-collapse">
          <tbody>
            {shown.map((e) => (
              <tr key={e.id} className="hover:bg-raised">
                <td className="py-px pl-2 align-top text-soft">{time(e.at_us / 1e3)}</td>
                <td className="px-2">
                  <button
                    type="button"
                    title={`${EVENT_KINDS[KIND_OF[e.type]].help} Select to show it on the heat map.`}
                    onClick={() => props.onSelect(e)}
                    className="cursor-pointer text-left hover:underline"
                  >
                    <span aria-hidden className="inline-block w-4 text-center">
                      {EVENT_KINDS[KIND_OF[e.type]].glyph}
                    </span>
                    {EVENT_NAMES[e.type]}
                  </button>
                </td>
                <td
                  className={`text-right whitespace-nowrap ${e.side === "bid" ? "text-bid" : "text-ask"}`}
                >
                  {e.side} {price(e.price, decimals)}
                </td>
                <td className="px-2 text-right">{quantity(e.qty)}</td>
                <td className="pr-2 text-soft">{detail(e, decimals)}</td>
              </tr>
            ))}
          </tbody>
        </table>
        {shown.length === 0 && (
          <p className="p-2 text-soft">
            None yet. Detection starts after 30 seconds of a valid book.
          </p>
        )}
      </div>
    </Panel>
  );
}
