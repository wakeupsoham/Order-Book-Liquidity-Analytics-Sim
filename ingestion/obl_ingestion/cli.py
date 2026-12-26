"""Command line: capture, serve, verify, analyze and recover sessions."""

from __future__ import annotations

import argparse
import asyncio
import json
import signal
import sys
from pathlib import Path

from pydantic import ValidationError

from . import logs
from .analysis import analyze_session
from .binance import RestError
from .journal import JournalError, recover
from .replay import ConfigError, verify_session
from .session import run
from .settings import Settings


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(prog="obl", description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    capture = commands.add_parser("capture", help="record live market data until interrupted")
    capture.add_argument("--duration", type=float, metavar="SECONDS")
    commands.add_parser("serve", help="capture live data and serve it over HTTP and WebSocket")
    for name, text in (
        ("verify", "replay a session and check it against its checkpoints"),
        ("recover", "repair a session whose process died"),
    ):
        commands.add_parser(name, help=text).add_argument("session", type=Path)
    analyze = commands.add_parser(
        "analyze", help="replay a session and export its metrics and liquidity events"
    )
    analyze.add_argument("session", type=Path)
    analyze.add_argument("--out", type=Path, required=True, metavar="DIRECTORY")
    analyze.add_argument("--every", type=float, default=1.0, metavar="SECONDS")
    analyze.add_argument(
        "--set",
        type=json.loads,
        default={},
        metavar="JSON",
        help='analytics settings to change, such as \'{"detector": {"band_bps": 25}}\'',
    )
    args = parser.parse_args(argv)

    try:
        if args.command == "capture":
            return _capture(Settings.from_env(), args.duration)
        if args.command == "serve":
            # Imported here so that capture and replay do not load the web stack.
            from obl_backend.server import serve

            return serve(Settings.from_env())
        if args.command == "verify":
            report = verify_session(args.session)
            print(json.dumps(report.to_dict(), indent=2))
            return 0 if report.ok else 1
        if args.command == "analyze":
            result = analyze_session(args.session, args.out, args.every, args.set)
            print(json.dumps(result, indent=2))
            return 0 if result["ok"] else 1
        print(json.dumps({"recovered_records": recover(args.session)}))
        return 0
    except ValidationError as exc:
        for error in exc.errors(include_url=False):
            name = "_".join(str(part) for part in error["loc"][:1]).upper()
            print(f"obl: OBL_{name}: {error['msg']}", file=sys.stderr)
        return 2
    except (JournalError, ConfigError) as exc:
        print(f"obl: {exc}", file=sys.stderr)
        return 2


def _capture(settings: Settings, duration_s: float | None) -> int:
    logs.configure(settings.log_level)

    async def capture() -> int:
        stop = asyncio.Event()
        loop = asyncio.get_running_loop()
        for sig in (signal.SIGINT, signal.SIGTERM):
            loop.add_signal_handler(sig, stop.set)
        results = await run(settings, stop, duration_s)
        print(json.dumps([{"session": str(d), **s} for d, s in results], indent=2))
        return 0 if all(s["recording_failure"] is None for _, s in results) else 1

    try:
        return asyncio.run(capture())
    except ExceptionGroup as group:
        failures, others = group.split(RestError)
        if others is not None:
            raise others from None
        assert failures is not None
        for exc in failures.exceptions:
            print(f"obl: could not start: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
