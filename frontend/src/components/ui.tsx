/** Small shared pieces. */

import type { ReactNode } from "react";

export function Panel(props: {
  title: string;
  extra?: ReactNode;
  className?: string;
  children: ReactNode;
}) {
  return (
    <section
      aria-label={props.title}
      className={`flex min-h-0 min-w-0 flex-col bg-panel ${props.className ?? ""}`}
    >
      <header className="flex h-6 shrink-0 items-center gap-2 border-b border-rule px-2">
        <h2 className="font-semibold text-soft">{props.title}</h2>
        {props.extra}
      </header>
      {props.children}
    </section>
  );
}

/** A choice between a few options. */
export function Choice<T extends string | number>(props: {
  label: string;
  value: T | null;
  options: readonly { value: T; text: string }[];
  onChange: (value: T) => void;
}) {
  return (
    <div role="group" aria-label={props.label} className="flex items-center">
      {props.options.map(({ value, text }) => (
        <button
          key={value}
          type="button"
          aria-pressed={value === props.value}
          onClick={() => props.onChange(value)}
          className="h-5 cursor-pointer px-1.5 text-soft hover:text-ink aria-pressed:bg-raised aria-pressed:text-ink"
        >
          {text}
        </button>
      ))}
    </div>
  );
}

export function Select<T extends string>(props: {
  label: string;
  value: T;
  options: readonly { value: T; text: string }[];
  onChange: (value: T) => void;
}) {
  return (
    <label className="flex items-center gap-1 text-faint">
      {props.label}
      <select
        value={props.value}
        onChange={(e) => props.onChange(e.target.value as T)}
        className="h-5 cursor-pointer bg-raised px-1 text-ink"
      >
        {props.options.map(({ value, text }) => (
          <option key={value} value={value}>
            {text}
          </option>
        ))}
      </select>
    </label>
  );
}

export function Toggle(props: {
  text: ReactNode;
  help?: string;
  on: boolean;
  onChange: (on: boolean) => void;
}) {
  return (
    <button
      type="button"
      title={props.help}
      aria-pressed={props.on}
      onClick={() => props.onChange(!props.on)}
      className="h-5 cursor-pointer border border-transparent px-1.5 text-faint line-through decoration-faint/60 hover:text-ink aria-pressed:border-rule aria-pressed:bg-raised aria-pressed:text-ink aria-pressed:no-underline"
    >
      {props.text}
    </button>
  );
}
