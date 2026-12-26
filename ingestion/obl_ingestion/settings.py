"""Configuration from environment variables. See .env.example."""

from __future__ import annotations

import json
import os
from collections.abc import Mapping
from pathlib import Path
from typing import Annotated, Any

from pydantic import BaseModel, ConfigDict, Field, StringConstraints, field_validator

from .replay import analytics_config, heatmap_config

Symbol = Annotated[str, StringConstraints(pattern=r"^[A-Z0-9]{2,20}$")]


class Settings(BaseModel):
    model_config = ConfigDict(extra="forbid", frozen=True)

    symbols: Annotated[list[Symbol], Field(min_length=1, max_length=20)] = ["BTCUSDT"]
    ws_url: Annotated[str, StringConstraints(pattern=r"^wss?://")] = (
        "wss://data-stream.binance.vision"
    )
    rest_url: Annotated[str, StringConstraints(pattern=r"^https?://")] = (
        "https://data-api.binance.vision"
    )
    data_dir: Path = Path("data")
    snapshot_limit: int = Field(5000, ge=5, le=7500)
    refresh_interval_s: float = Field(600, ge=30)
    stale_after_s: float = Field(2, gt=0, lt=15)
    rest_weight_per_minute: int = Field(3000, ge=250, le=6000)
    log_level: Annotated[str, StringConstraints(pattern=r"^(DEBUG|INFO|WARNING|ERROR)$")] = "INFO"

    analytics: dict[str, Any] = {}
    """Changes to the engine's analytics settings, nested as in AnalyticsConfig."""

    heatmap: dict[str, Any] = {}
    """Changes to the heat map's settings, as in HeatmapConfig."""

    # Used only by `obl serve`.
    api_host: str = "127.0.0.1"
    api_port: int = Field(8000, ge=0, le=65535)
    api_origins: list[str] = ["http://localhost:5173"]
    """Web pages allowed to use the API, besides those it serves itself."""
    api_max_clients: int = Field(50, ge=1, le=1000)
    book_interval_ms: int = Field(100, ge=100, le=5000, multiple_of=100)
    analytics_interval_ms: int = Field(200, ge=100, le=5000, multiple_of=100)
    history_s: int = Field(3600, ge=60, le=86_400)
    heatmap_history_s: int = Field(900, ge=10, le=7200)
    ui_dir: Path = Path("frontend/dist")
    """The built web interface. Not served if it does not exist."""

    @field_validator("symbols")
    @classmethod
    def _no_repeats(cls, value: list[str]) -> list[str]:
        if len(set(value)) != len(value):
            raise ValueError("a symbol is listed twice")
        return value

    @field_validator("analytics", "heatmap", mode="before")
    @classmethod
    def _parse_json(cls, value: object) -> object:
        return json.loads(value) if isinstance(value, str) else value

    @field_validator("analytics")
    @classmethod
    def _check_analytics(cls, value: dict[str, Any]) -> dict[str, Any]:
        analytics_config(value)  # refuses anything unknown or out of range
        return value

    @field_validator("heatmap")
    @classmethod
    def _check_heatmap(cls, value: dict[str, Any]) -> dict[str, Any]:
        heatmap_config(value)
        return value

    @classmethod
    def from_env(cls, env: Mapping[str, str] = os.environ) -> Settings:
        """Reads OBL_<NAME>. Unknown OBL_ names are errors, to catch typos."""
        values: dict[str, object] = {}
        for key, value in env.items():
            if key.startswith("OBL_"):
                name = key.removeprefix("OBL_").lower()
                parts = [s.strip() for s in value.split(",") if s.strip()]
                values[name] = {
                    "symbols": [s.upper() for s in parts],
                    "api_origins": parts,
                }.get(name, value)
        return cls.model_validate(values)
