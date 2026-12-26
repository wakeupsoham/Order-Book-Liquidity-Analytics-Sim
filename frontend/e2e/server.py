"""The real server on a fake exchange, for browser tests. A second port makes
things go wrong on request: POST /stall, /resume, /down or /up."""

from __future__ import annotations

import asyncio
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).parents[2]
sys.path.insert(0, str(ROOT / "ingestion" / "tests"))

from aiohttp import web  # noqa: E402
from fake_exchange import SYMBOL, FakeExchange  # noqa: E402
from obl_backend.server import Server  # noqa: E402
from obl_ingestion.settings import Settings  # noqa: E402

PORT = 8031
CONTROL_PORT = 8032


async def main() -> None:
    exchange = FakeExchange(interval_s=0.05)
    await exchange.start()
    detector = {"baseline_s": 10, "warmup_s": 1, "wall_persistence_ms": 300}
    settings = Settings(
        symbols=[SYMBOL],
        ws_url=exchange.ws_url,
        rest_url=exchange.rest_url,
        data_dir=Path(tempfile.mkdtemp(prefix="obl-e2e-")),
        stale_after_s=1,
        api_port=PORT,
        ui_dir=ROOT / "frontend" / "dist",
        analytics={"detector": detector},
    )
    running: list[tuple[Server, asyncio.Task[None]]] = []

    async def up() -> None:
        server = Server(settings)
        running.append((server, asyncio.create_task(server.uvicorn.serve())))
        while not server.uvicorn.started:  # noqa: ASYNC110 - owned by uvicorn
            await asyncio.sleep(0.02)

    async def down() -> None:
        server, task = running.pop()
        server.uvicorn.should_exit = True
        await task

    async def control(request: web.Request) -> web.Response:
        match request.match_info["action"]:
            case "stall":
                exchange.stalled = True
            case "resume":
                exchange.stalled = False
            case "down":
                await down()
            case "up":
                await up()
            case _:
                return web.Response(status=404)
        return web.Response(text="ok")

    await up()
    app = web.Application()
    app.router.add_post("/{action}", control)
    runner = web.AppRunner(app)
    await runner.setup()
    await web.TCPSite(runner, "127.0.0.1", CONTROL_PORT).start()
    await asyncio.Event().wait()


asyncio.run(main())
