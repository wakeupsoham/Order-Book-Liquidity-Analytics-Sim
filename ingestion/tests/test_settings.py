from __future__ import annotations

import json
from pathlib import Path
from typing import Any

import pytest
from obl_ingestion.replay import ConfigError, analytics_config, config_to_dict
from obl_ingestion.settings import Settings
from pydantic import ValidationError

ROOT = Path(__file__).parents[2]


def test_env_example_matches_the_defaults() -> None:
    lines = (ROOT / ".env.example").read_text().splitlines()
    env = dict(line.split("=", 1) for line in lines if line and not line.startswith("#"))
    assert Settings.from_env(env) == Settings()
    assert {k.removeprefix("OBL_").lower() for k in env} == set(Settings.model_fields)


def test_symbols_are_split_and_normalized() -> None:
    assert Settings.from_env({"OBL_SYMBOLS": "btcusdt, ETHUSDT"}).symbols == ["BTCUSDT", "ETHUSDT"]


@pytest.mark.parametrize(
    "env",
    [
        {"OBL_SYMBOLS": ""},
        {"OBL_SYMBOLS": "BTC/USDT"},
        {"OBL_SYMBOL": "BTCUSDT"},  # a typo must not be ignored
        {"OBL_WS_URL": "http://x"},
        {"OBL_SNAPSHOT_LIMIT": "8000"},
        {"OBL_STALE_AFTER_S": "0"},
    ],
)
def test_bad_settings_are_refused(env: dict[str, str]) -> None:
    with pytest.raises(ValidationError):
        Settings.from_env(env)


def test_settings_round_trip_through_session_metadata() -> None:
    changes: dict[str, Any] = {
        "windows_s": [5, 30],
        "detector": {"band_bps": 25.0, "min_qty": 7},
        "metrics": {"imbalance_levels": [3]},
    }
    saved = json.loads(json.dumps(config_to_dict(analytics_config(changes))))
    assert saved["windows_s"] == [5, 30]
    assert saved["detector"]["band_bps"] == 25.0
    assert saved["metrics"]["imbalance_levels"] == [3]
    assert saved["detector"]["warmup_s"] == 30  # untouched
    assert config_to_dict(analytics_config(saved)) == saved


@pytest.mark.parametrize(
    "changes",
    [
        {"detectr": {}},
        {"detector": {"band_bsp": 1}},
        {"detector": 5},
        {"detector": {"band_bps": "wide"}},
        {"detector": {"large_quantile": 2.0}},
        {"windows_s": []},
        {"__class__": 1},
    ],
)
def test_bad_analytics_settings_are_refused(changes: dict[str, Any]) -> None:
    with pytest.raises(ConfigError):
        analytics_config(changes)
    with pytest.raises(ValidationError):
        Settings.from_env({"OBL_ANALYTICS": json.dumps(changes)})


def test_analytics_settings_come_from_json() -> None:
    settings = Settings.from_env({"OBL_ANALYTICS": '{"sample_ms": 200}'})
    assert settings.analytics == {"sample_ms": 200}
    with pytest.raises(ValidationError):
        Settings.from_env({"OBL_ANALYTICS": "{"})
