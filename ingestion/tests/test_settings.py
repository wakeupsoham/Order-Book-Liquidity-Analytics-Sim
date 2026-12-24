from __future__ import annotations

from pathlib import Path

import pytest
from obl_ingestion.replay import config_from_dict, config_to_dict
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


def test_sync_config_round_trips() -> None:
    values = config_to_dict(config_from_dict(config_to_dict(config_from_dict_defaults())))
    assert values == config_to_dict(config_from_dict_defaults())


def config_from_dict_defaults():  # type: ignore[no-untyped-def]
    from obl_engine import SyncConfig

    config = SyncConfig()
    config.max_failures = 3
    config.min_coverage_bps = 12.5
    return config
