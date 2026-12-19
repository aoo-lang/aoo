from pathlib import Path
from typing import cast

from stage_schema import records
from test_frontend import check, diagnostics, run, ROOT
from test_modules import write

from .dump import Dump


def check_c_keyword_types(executable: Path, root: Path) -> None:
    aliases = {
        "char": "u8", "signed_char": "i8", "unsigned_char": "u8",
        "short": "i16", "unsigned_short": "u16", "int": "i32", "unsigned_int": "u32",
        "long": "i32", "unsigned_long": "u32", "long_long": "i64", "unsigned_long_long": "u64",
    }
    api = write(root, "ctypes.aoo", 'module ctypes; export "C":{' + ", ".join(aliases) + "};")
    facade = write(root, "facade.aoo", 'module facade; export ctypes:*; export "C":int;')
    source = ("import module facade; import ctypes:int as CInt; "
              "enum Tag as facade:unsigned_int { Item } enum Tag as u32 {} "
              "bool same() => CInt == facade:long; ")
    for alias in aliases:
        source += f"facade:{alias} read_{alias}(facade:{alias} arg_{alias}) => arg_{alias}; "
    caller = write(root, "caller.aoo", source)
    for order in ((caller, facade, api), (api, facade, caller)):
        result = run(executable, "--emit", "types", *order)
        check(result.returncode == 0, result.stderr.decode())
        caller_dump = next(file for file in (cast(Dump, line) for line in records("types", result.stdout))
                           if file["file"] == str(caller))
        types = {entry["id"]: entry["spelling"] for entry in caller_dump["types"]}
        values = {source[e["begin"]:e["end"]]: e for e in caller_dump["expressions"]}
        for alias, primitive in aliases.items():
            check(types[values[f"arg_{alias}"]["type"]] == primitive, f"wrong translation of C {alias}")
        check(values["CInt == facade:long"].get("constantBits") == "0x1", "C aliases lost their type identity")


def check_c_arguments(executable: Path) -> None:
    header = ROOT / "tools" / "fixtures" / "c-interop.h"
    cases: list[tuple[str, str | None]] = [
        ('strtol(c"12x", (&end!), 10)', None),
        ('strtol(c"12x", (&end), 10)', "type.c-pointee"),
        ('memcpy(&end! as void*, &end as void*, 1)', None),
        ('fill(c"text", 4)', "type.c-pointee"),
        ('strtol(text := c"12", end := void, base := 10)', "type.c-argument"),
        ('strlen(c"text")', None),
    ]
    for expression, expected in cases:
        source = 'import "C":{strtol, memcpy, fill, strlen}; void f() { u8*?! end = void; ' + expression + '; }'
        result = run(executable, "--emit", "types", header, "--literal-code", source)
        check([d[-1] for d in diagnostics(result)] == ([expected] if expected else []), f"{expression}: {result.stderr.decode()}")
        if expected:
            check(str(header) in result.stderr.decode(), result.stderr.decode())