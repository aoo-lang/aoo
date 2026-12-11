"""Read stage JSON Lines using the schema subset documented in schemas/README.md."""

from __future__ import annotations

from functools import cache
import json
from pathlib import Path
from typing import Any, TypeGuard


SCHEMAS = Path(__file__).resolve().parents[1] / "schemas"
DRAFT = "https://json-schema.org/draft/2020-12/schema"
KEYWORDS = {"$schema", "$defs", "$ref", "type", "properties", "required", "items", "const", "enum", "oneOf", "anyOf"}
TYPES: dict[str, type[object]] = {"object": dict, "array": list, "string": str, "boolean": bool, "integer": int, "null": type(None)}
Schema = dict[str, Any]


def is_object(value: object) -> TypeGuard[dict[str, object]]:
    return isinstance(value, dict)


def is_array(value: object) -> TypeGuard[list[object]]:
    return isinstance(value, list)


def matches_type(value: object, kind: str) -> bool:
    return type(value) is TYPES[kind] or (kind == "integer" and isinstance(value, float) and value.is_integer())


def equal_scalar(value: object, other: object) -> bool:
    return value == other and isinstance(value, bool) == isinstance(other, bool)


def invalid_constant(token: str) -> None:
    raise ValueError(f"invalid JSON constant {token}")


class Validator:
    def __init__(self, root: Schema):
        self.definitions: dict[str, Schema] = root.get("$defs", {})
        self.root = root
        self.check_schema(root)

    def resolve(self, reference: str) -> Schema:
        prefix = "#/$defs/"
        if not reference.startswith(prefix) or reference[len(prefix):] not in self.definitions:
            raise ValueError(f"unsupported schema reference {reference!r}")
        return self.definitions[reference[len(prefix):]]

    def check_schema(self, schema: Schema) -> None:
        if unknown := schema.keys() - KEYWORDS:
            raise ValueError(f"unsupported schema keywords {sorted(unknown)}")
        if "$schema" in schema and schema["$schema"] != DRAFT:
            raise ValueError(f"unsupported schema dialect {schema['$schema']}")
        if "type" in schema and schema["type"] not in TYPES:
            raise ValueError(f"unsupported schema type {schema['type']}")
        if "$ref" in schema:
            self.resolve(schema["$ref"])
        for key in ("$defs", "properties"):
            for child in schema.get(key, {}).values():
                self.check_schema(child)
        for key in ("oneOf", "anyOf"):
            for child in schema.get(key, []):
                self.check_schema(child)
        if "items" in schema:
            self.check_schema(schema["items"])

    def validate(self, value: object, schema: Schema, path: str) -> None:
        if "$ref" in schema:
            self.validate(value, self.resolve(schema["$ref"]), path)
        kind = schema.get("type")
        if kind is not None and not matches_type(value, kind):
            raise ValueError(f"{path}: expected {kind}")
        if "const" in schema and not equal_scalar(value, schema["const"]):
            raise ValueError(f"{path}: expected {schema['const']!r}")
        if "enum" in schema and not any(equal_scalar(value, item) for item in schema["enum"]):
            raise ValueError(f"{path}: unexpected value {value!r}")
        if is_object(value):
            for key in schema.get("required", ()):
                if key not in value:
                    raise ValueError(f"{path}: missing {key}")
            for key, subschema in schema.get("properties", {}).items():
                if key in value:
                    self.validate(value[key], subschema, f"{path}.{key}")
        if is_array(value) and "items" in schema:
            for i, item in enumerate(value):
                self.validate(item, schema["items"], f"{path}[{i}]")
        for key in ("oneOf", "anyOf"):
            if key not in schema:
                continue
            matches = 0
            for branch in schema[key]:
                try:
                    self.validate(value, branch, path)
                except ValueError:
                    continue
                matches += 1
                if key == "anyOf" or matches == 2:
                    break
            if matches != 1:
                raise ValueError(f"{path}: {key} matched {matches} alternatives")


@cache
def validator(kind: str) -> Validator:
    return Validator(json.loads((SCHEMAS / f"{kind}.schema.json").read_text(encoding="utf-8")))


def records(kind: str, data: bytes) -> list[dict[str, object]]:
    lines = iter(data.splitlines())
    first = next(lines, None)
    if first is None:
        raise ValueError(f"{kind}: missing schema header")
    header = json.loads(first.decode("utf-8"), parse_constant=invalid_constant)
    check_header = validator("header")
    check_header.validate(header, check_header.root, f"{kind} header")
    if header["kind"] != kind:
        raise ValueError(f"{kind}: received header for {header['kind']}")
    check = validator(kind)
    rows: list[dict[str, object]] = []
    for line, raw in enumerate(lines, 2):
        value: object = json.loads(raw.decode("utf-8"), parse_constant=invalid_constant)
        check.validate(value, check.root, f"{kind} line {line}")
        if not is_object(value):
            raise ValueError(f"{kind} line {line}: expected a record")
        rows.append(value)
    return rows