"""Configuration from environment variables. See .env.example."""

from __future__ import annotations

import json
import os
from collections.abc import Mapping
from pathlib import Path
from typing import Annotated, Any

from pydantic import BaseModel, ConfigDict, Field, StringConstraints, field_validator

from .replay import analytics_config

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

    @field_validator("analytics", mode="before")
    @classmethod
    def _parse_analytics(cls, value: object) -> object:
        return json.loads(value) if isinstance(value, str) else value

    @field_validator("analytics")
    @classmethod
    def _check_analytics(cls, value: dict[str, Any]) -> dict[str, Any]:
        analytics_config(value)  # refuses anything unknown or out of range
        return value

    @classmethod
    def from_env(cls, env: Mapping[str, str] = os.environ) -> Settings:
        """Reads OBL_<NAME>. Unknown OBL_ names are errors, to catch typos."""
        values: dict[str, object] = {}
        for key, value in env.items():
            if key.startswith("OBL_"):
                name = key.removeprefix("OBL_").lower()
                values[name] = (
                    [s.strip().upper() for s in value.split(",") if s.strip()]
                    if name == "symbols"
                    else value
                )
        return cls.model_validate(values)
