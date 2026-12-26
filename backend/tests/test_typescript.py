from __future__ import annotations

from pathlib import Path

from obl_backend.typescript import generate


def test_the_frontend_types_are_current() -> None:
    path = Path(__file__).parents[2] / "frontend" / "src" / "types" / "api.ts"
    assert path.read_text() == generate(), "run: python -m obl_backend.typescript > " + str(path)
