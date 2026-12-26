"""Writes the API's types as TypeScript, so the frontend cannot drift from them.

python -m obl_backend.typescript > frontend/src/types/api.ts
"""

from __future__ import annotations

import inspect
from typing import Any

from pydantic.json_schema import models_json_schema

from . import schemas

_HEADER = """\
// Generated from backend/obl_backend/schemas.py. Do not edit. To update:
//   python -m obl_backend.typescript > frontend/src/types/api.ts
"""
_SIMPLE = {
    "string": "string",
    "integer": "number",
    "number": "number",
    "boolean": "boolean",
    "null": "null",
}


def _type(schema: dict[str, Any]) -> str:
    match schema:
        case {"$ref": ref}:
            return str(ref).rsplit("/", 1)[-1]
        case {"const": value}:
            return f'"{value}"'
        case {"enum": values}:
            return " | ".join(f'"{v}"' for v in values)
        case {"anyOf": options}:
            return " | ".join(_type(o) for o in options)
        case {"type": "array", "prefixItems": items}:
            return f"[{', '.join(_type(i) for i in items)}]"
        case {"type": "array", "items": item}:
            inner = _type(item)
            return f"({inner})[]" if " | " in inner else f"{inner}[]"
        case {"type": "object", "additionalProperties": value}:
            return f"Record<string, {_type(value) if isinstance(value, dict) else 'unknown'}>"
        case {"type": str(name)} if name in _SIMPLE:
            return _SIMPLE[name]
        case _:
            raise NotImplementedError(f"no TypeScript equivalent for {schema}")


def generate() -> str:
    models = [
        m
        for _, m in inspect.getmembers(schemas, inspect.isclass)
        if issubclass(m, schemas.Schema) and m is not schemas.Schema
    ]
    # The serialized form: fields with a default are always present.
    _, definitions = models_json_schema([(m, "serialization") for m in models])
    out = [_HEADER]
    for name, schema in sorted(definitions["$defs"].items()):
        fields = [f"  {key}: {_type(value)};" for key, value in schema["properties"].items()]
        out.append("\n".join([f"export interface {name} {{", *fields, "}\n"]))
    return "\n".join(out)


if __name__ == "__main__":
    print(generate(), end="")
