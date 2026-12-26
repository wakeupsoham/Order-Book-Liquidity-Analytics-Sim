import type { LiquidityEvent } from "../types/api.ts";

export type EventType = LiquidityEvent["type"];
/** What the user can switch on and off. */
export type EventKind =
  "wall" | "absorption" | "spoofing" | "migration" | "addition" | "withdrawal";

export const EVENT_KINDS: Record<EventKind, { name: string; glyph: string; help: string }> = {
  wall: {
    name: "Walls",
    glyph: "▬",
    help: "Unusually large displayed quantity that lasted. It may be many unrelated orders.",
  },
  absorption: {
    name: "Absorption",
    glyph: "◆",
    help: "Heavy trading against a price whose displayed quantity held up. Not evidence of a hidden order.",
  },
  spoofing: {
    name: "Spoofing-like",
    glyph: "⚠",
    help: "Large size that repeatedly appeared briefly and left without trading. Common in ordinary trading; not evidence of manipulation.",
  },
  migration: {
    name: "Migration",
    glyph: "↕",
    help: "Large size left one price as similar size appeared nearby. About a quarter of these are coincidence.",
  },
  addition: { name: "Added", glyph: "+", help: "A large increase in displayed quantity." },
  withdrawal: {
    name: "Withdrawn",
    glyph: "−",
    help: "A large decrease in displayed quantity. The cause is inferred from trades at that price.",
  },
};

export const KIND_OF: Record<EventType, EventKind> = {
  LARGE_WALL: "wall",
  WALL_ENDED: "wall",
  LIQUIDITY_ABSORPTION: "absorption",
  POTENTIAL_SPOOFING_LIKE_PATTERN: "spoofing",
  POSSIBLE_MIGRATION: "migration",
  LIQUIDITY_ADDITION: "addition",
  LIQUIDITY_WITHDRAWAL: "withdrawal",
};

export const EVENT_NAMES: Record<EventType, string> = {
  LARGE_WALL: "Large wall",
  WALL_ENDED: "Wall ended",
  LIQUIDITY_ABSORPTION: "Absorption",
  POTENTIAL_SPOOFING_LIKE_PATTERN: "Potential spoofing-like pattern",
  POSSIBLE_MIGRATION: "Possible migration",
  LIQUIDITY_ADDITION: "Liquidity added",
  LIQUIDITY_WITHDRAWAL: "Liquidity withdrawn",
};

const CAUSES: Record<string, string> = {
  LIKELY_CONSUMED: "likely traded",
  LIKELY_CANCELLED: "likely cancelled",
  MIXED: "traded and cancelled",
  LEFT_BAND: "price moved away",
  BOOK_LOST: "connection lost",
};

export const causeText = (cause: string): string => CAUSES[cause] ?? "";
