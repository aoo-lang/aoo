"""Check the round 1.1 lexer through the aoo command-line executable."""

from __future__ import annotations

import argparse
from collections import defaultdict
from collections.abc import Callable, Mapping
import json
from pathlib import Path
import re
import subprocess
import tempfile
from typing import TYPE_CHECKING, TypedDict

import check_process
from check_runner import DISABLE_UNUSED, CheckRunner, add_jobs, task
from stage_schema import records

if TYPE_CHECKING:
    from typing import TypeAlias


class Token(TypedDict):
    file: str
    kind: str
    begin: int
    end: int
    leadingBegin: int
    leadingEnd: int
    trailingBegin: int
    trailingEnd: int
    spelling: str


class RunnerOptions(argparse.Namespace):
    executable: Path
    jobs: int
    fixture: list[str] | None
    skip_probes: bool


Annotation: TypeAlias = "tuple[bytes, bytes]"
Annotations: TypeAlias = "dict[int, Annotation]"
Diagnostic: TypeAlias = "tuple[str, int, int, int, str | None, str]"


ROOT = Path(__file__).resolve().parents[1]
FIXTURES = ROOT / "tests" / "lexical"

# Each snippet must still appear on a real Error marker's line.
DEFERRED: dict[str, dict[bytes, str]] = {
    "compiler_identifiers.aoo": {
        b"#nothing:here(1)": "compiler extension lookup",
    },
    "identifiers.aoo": {
        b"as i32;": "reserved import alias",
        b"u32 1st =": "declaration name syntax",
        b"u32 yield =": "keyword declaration name",
        b"type u8 {": "reserved type name",
        b"type usize =": "reserved type name",
        b"bool true)": "reserved parameter name",
        b"u32 i64;": "reserved member name",
        b"u64 f32 =": "reserved variable name",
    },
    "labels.aoo": {
        b"'inner :": "label declaration adjacency",
        b"...'a (xs)": "expansion label adjacency",
        b"... 'a(xs)": "expansion prefix adjacency",
        b"xs 'a": "pack selection adjacency",
        b"xs'missing": "expansion label lookup",
        b"receive(xs'a)": "expansion label scope",
        b"...'loop(xs)": "expansion label shadowing",
        b"...(xs'loop)": "expansion label category",
    },
    "numeric_literals.aoo": {
        b"backwards = 8 >> -1": "type checking of a negative shift count",
        b"overflow = 300;": "integer range",
        b"sum = 200 + 100;": "constant result range",
        b"auto zero = 0;": "integer type inference",
        b"auto! counter = 0;": "integer type inference",
        b"auto half = 0.5;": "float type inference",
        b"f64 i = 1.;": "integer and trailing dot syntax",
        b"f64 j = .5;": "leading dot and integer syntax",
        b"1e39f32;": "float range",
        b"256u8;": "integer suffix range",
        b"u8 j = 1.5;": "expected integer type",
        b"1e-50f32;": "floating-point underflow",
        b"a[0 - 1];": "negative array index",
        b"auto sum = 1 + 2;": "literal type retained by auto",
        b"u8 truncated = 7 / 2;": "fractional result in integer context",
        b"0.5 * 2;": "floating literal expression in integer context",
        b"7 / 2 % 2;": "non-integral remainder operand",
        b"u8 flipped = !0;": "width of bitwise complement",
        b"f64 infinite = 1 / 0;": "constant division by zero",
        b"i8 f = 128i8;": "signed literal range",
        b"i8 g = -129i8;": "negated literal range",
        b"i8 h = 0i8 - 128i8;": "binary subtraction and literal range",
        b"i8 i = -(-128i8);": "checked negation",
        b"u8 j = -1u8;": "unsigned negation",
    },
    "operators_and_punctuation.aoo": {
        b"a +++ b;": "increment result type",
    },
    "string_and_character_literals.aoo": {
        b"u16[1] tooShort": "encoded length",
        b'i16[5] signed = "hello"': "element type",
        b"bool bytesAndWide = bytes == wide": "comparison operand types",
        b'bool wrongElements = signed == "if"': "comparison operand types",
        b"bool tooLarge = unit ==": "character literal type and encoding",
        rb"bool byte = unit == '\x41'": "byte escape checked against the comparison operand's type",
        b"u8 middle8 =": "UTF-8 character length",
        b"u16 smile =": "UTF-16 character length",
        b"u16 byte16 =": "UTF-8 byte escape type",
        b"u8!* writable = c": "C literal pointee mutability",
        b'u8![] buffer = "abc"': "mutable slice of a literal",
        b'i16[] signed = "abc"': "element type",
        b"u8[] view = bytes": "array to slice",
        rb'u16[2] n = "\x41\x42"': "escape versus encoding",
        "u8 middle8 = '中';".encode(): "character encoding length",
        "u16 smile = '😀';".encode(): "character encoding length",
        rb"u16 byte16 = '\x41';": "escape versus character type",
    },
}
TOKEN_KINDS = set(
    "Identifier Keyword CompilerIdentifier Label Integer Float String Character "
    "Operator Punctuation FormatStart FormatText InterpolationStart InterpolationEnd "
    "FormatEnd Invalid End".split()
)
MARKER = re.compile(rb"//[ \t]*(OK|Error)\b")
TRIVIA = re.compile(rb"\A\xef\xbb\xbf|[ \t\r\n]+|//[^\n]*|/\*.*?(?:\*/|\Z)", re.DOTALL)
DIAGNOSTIC = re.compile(
    r"^(.+?):([1-9][0-9]*):([1-9][0-9]*)(?:-([1-9][0-9]*):([1-9][0-9]*))?"
    r": (error|warning)\[([a-z][a-z0-9.-]*)\]: (.*)$"
)
SNIPPET = re.compile(r" *(?:[1-9][0-9]* \| .*|\| (?: *\^~*|\.\.\.))")
NOTE = re.compile(r"note: .+ at .+:[1-9][0-9]*:[1-9][0-9]*\.")


def check(condition: object, message: object) -> None:
    if not condition:
        raise ValueError(message)


def run(executable: Path, *arguments: str | Path, shipped_std: bool = False,
        unused: bool = False) -> subprocess.CompletedProcess[bytes]:
    flags = [] if shipped_std or "--no-std" in arguments else ["--no-std"]
    if not unused:
        flags.extend(DISABLE_UNUSED)
    stages = {str(value).split("=", 1)[0] for option, value in zip(arguments, arguments[1:]) if option == "--emit"}
    stages.update(str(option).split("=", 2)[1] for option in arguments if str(option).startswith("--emit="))
    timeout = 120 if shipped_std and "--no-std" not in arguments and stages & {"types", "mir"} else 20
    return check_process.run(
        [str(executable), *flags, *map(str, arguments)], capture_output=True, timeout=timeout, check=False
    )


def diagnostic_messages(result: subprocess.CompletedProcess[bytes]) -> list[tuple[re.Match[str], str]]:
    """Read the same message as the LSP, keeping CLI snippets and related locations separate."""
    messages: list[tuple[re.Match[str], str]] = []
    for line in result.stderr.decode("utf-8").splitlines():
        # Source text may itself contain something that looks like a diagnostic.
        if messages and (SNIPPET.fullmatch(line) or NOTE.fullmatch(line)):
            continue
        if messages and line.startswith(("  Expected: ", "  Got: ", "  In ", "help: ")):
            header, text = messages[-1]
            messages[-1] = header, text + "\n" + (line[2:] if line.startswith("  In ") else line)
        elif match := DIAGNOSTIC.fullmatch(line):
            messages.append((match, match[8]))
        else:
            raise ValueError(f"unexpected stderr: {line}")
    return messages


def diagnostics(result: subprocess.CompletedProcess[bytes]) -> list[Diagnostic]:
    errors: list[Diagnostic] = []
    for match, _ in diagnostic_messages(result):
        path, first, column, last, end_column, severity, code, _ = match.groups("")
        if severity == "error":
            errors.append((path, int(first), int(column), int(last or first), end_column or None, code))
    check(result.returncode == int(bool(errors)), f"unexpected exit status {result.returncode}")
    return errors


def spelling(data: bytes) -> str:
    # Each malformed source byte is one replacement scalar in the JSON display.
    return re.sub(r"[\udc80-\udcff]", "\ufffd", data.decode("utf-8", "surrogateescape"))


# Only delimiters that can affect annotation visibility are recognized here.
SOURCE_DELIMITER = re.compile(
    rb"//|/\*|(?<![\w\x80-\xff])([cfr]+)(#*)\x22|[\x22'{}]"
    # Skip numeric runs so that their digit separators are never quote delimiters.
    rb"|(?<![\w\x80-\xff])(?:0[xX][0-9A-Fa-f']*(?:\.[0-9A-Fa-f']*)?(?:[pP][+-]?[0-9']*)?"
    rb"|0[bBoO][0-9']*|[0-9][0-9']*(?:\.[0-9']*)?(?:[eE][+-]?[0-9']*)?)"
)
STRING_DELIMITER = re.compile(rb"\\(?:u\{[0-9A-Fa-f]*\}|[^\r\n])|\x22#*|[{}\n]")
CONTINUED_QUOTE = re.compile(rb'(?:\\[^\r\n]|[^"\\\n])*"[ \t]*(?=[,;:)\]}\r\n]|$)')


CHARACTER_END = re.compile(rb"(?:\\[^\n]|[^'\\\n])*'")
RAW_DELIMITER = re.compile(rb'"#*|[{}]')


def source_markers(data: bytes) -> Annotations:
    """Find annotation comments without using the executable's token boundaries."""
    markers: Annotations = {}

    def scan_code(offset: int, interpolation: bool = False) -> int:
        braces = 0
        while match := SOURCE_DELIMITER.search(data, offset):
            start, offset = match.span()
            delimiter = match[0]
            if delimiter == b"//":
                if marker := MARKER.match(data, start):
                    line = data.count(b"\n", 0, start) + 1
                    markers[line] = (marker[1], data[data.rfind(b"\n", 0, start) + 1:start])
                newline = data.find(b"\n", offset)
                offset = len(data) if newline < 0 else newline + 1
            elif delimiter == b"/*":
                close = data.find(b"*/", offset)
                offset = len(data) if close < 0 else close + 2
            elif delimiter == b"'":
                line_end = data.find(b"\n", offset)
                word = data[offset:None if line_end < 0 else line_end].decode("utf-8", "surrogateescape")
                if word and word[0].isidentifier():
                    label_end = 1
                    while label_end < len(word) and ("a" + word[label_end]).isidentifier():
                        label_end += 1
                    if word[label_end:label_end + 1] != "'":
                        continue
                if close := CHARACTER_END.match(data, offset):
                    offset = close.end()
            elif delimiter.endswith(b'"'):
                prefix, fence = match.groups(b"")
                offset = scan_string(offset, prefix, fence)
            elif interpolation and delimiter == b"{":
                braces += 1
            elif interpolation and delimiter == b"}":
                if braces == 0:
                    return offset
                braces -= 1
        return len(data)

    def scan_string(offset: int, prefix: bytes, fence: bytes) -> int:
        raw = b"r" in prefix or bool(fence)
        formatted = b"f" in prefix
        events = RAW_DELIMITER if raw else STRING_DELIMITER
        while match := events.search(data, offset):
            delimiter = match[0]
            offset = match.end()
            if delimiter.startswith(b'"') and (not raw or delimiter[1:] == fence):
                return offset if raw else match.start() + 1
            if delimiter == b"\n" and not CONTINUED_QUOTE.match(data, offset):
                return offset
            if formatted and delimiter in (b"{", b"}"):
                if data[offset:offset + 1] == delimiter:
                    offset += 1
                elif delimiter == b"{":
                    offset = scan_code(offset, interpolation=True)
        return len(data)

    scan_code(0)
    return markers


def parse_token(fields: Mapping[str, object]) -> Token:
    def text_field(name: str) -> str:
        value = fields.get(name)
        if not isinstance(value, str):
            raise ValueError(f"token field {name!r} must be a string")
        return value

    def offset_field(name: str) -> int:
        value = fields.get(name)
        if not isinstance(value, int) or isinstance(value, bool):
            raise ValueError(f"token field {name!r} must be an integer")
        return value

    return {
        "file": text_field("file"),
        "kind": text_field("kind"),
        "begin": offset_field("begin"),
        "end": offset_field("end"),
        "leadingBegin": offset_field("leadingBegin"),
        "leadingEnd": offset_field("leadingEnd"),
        "trailingBegin": offset_field("trailingBegin"),
        "trailingEnd": offset_field("trailingEnd"),
        "spelling": text_field("spelling"),
    }


def inspect_tokens(
    dump: bytes, files: Mapping[str, bytes],
) -> tuple[dict[str, list[Token]], dict[str, Annotations]]:
    tokens: defaultdict[str, list[Token]] = defaultdict(list)
    order: list[str] = []
    for row in records("token", dump):
        token = parse_token(row)
        path = token["file"]
        check(path in files, f"unexpected token path {path!r}")
        if not tokens[path]:
            order.append(path)
        check(not tokens[path] or order[-1] == path, f"{path}: tokens are not grouped by file")
        tokens[path].append(token)
    check(order == list(files), f"expected token files {list(files)!r}, got {order!r}")

    markers: dict[str, Annotations] = {}
    for path, data in files.items():
        cursor = 0
        markers[path] = {}
        reconstructed = bytearray()
        for index, token in enumerate(tokens[path]):
            kind = token["kind"]
            begin, end = token["begin"], token["end"]
            leading_begin, leading_end = token["leadingBegin"], token["leadingEnd"]
            trailing_begin, trailing_end = token["trailingBegin"], token["trailingEnd"]
            check(kind in TOKEN_KINDS, f"{path}: unknown kind {kind!r}")
            check(
                cursor == leading_begin <= leading_end == begin <= end <= len(data)
                and trailing_begin == trailing_end == end,
                f"{path}: incorrect source or trivia ownership in {token}",
            )
            eof = index == len(tokens[path]) - 1
            check((kind == "End") == eof, f"{path}: missing or misplaced EOF")
            if eof:
                check(begin == end == len(data), f"{path}: incorrect EOF offset")
            elif begin == end:
                check(kind == "FormatText", f"{path}: empty {kind} token")
            check(token["spelling"] == spelling(data[begin:end]), f"{path}: incorrect spelling in {token}")

            trivia_cursor = leading_begin
            while trivia_cursor < leading_end:
                trivia = TRIVIA.match(data, trivia_cursor, leading_end)
                if trivia is None:
                    raise ValueError(f"{path}: non-trivia bytes at offset {trivia_cursor}")
                if marker := MARKER.match(trivia[0]):
                    line = data.count(b"\n", 0, trivia.start()) + 1
                    markers[path][line] = (marker[1], data[data.rfind(b"\n", 0, trivia.start()) + 1:trivia.start()])
                trivia_cursor = trivia.end()
            reconstructed.extend(data[leading_begin:leading_end])
            reconstructed.extend(data[begin:end])
            cursor = end
        check(bytes(reconstructed) == data, f"{path}: tokens and trivia do not reconstruct the source")
        expected = source_markers(data)
        missing = expected.keys() - markers[path].keys()
        unexpected = markers[path].keys() - expected.keys()
        changed = [line for line in expected.keys() & markers[path].keys() if expected[line] != markers[path][line]]
        check(markers[path] == expected,
              f"{path}: annotation mismatch (missing {sorted(missing)}, unexpected {sorted(unexpected)}, "
              f"changed {sorted(changed)})")
    return tokens, markers


def check_fixture(executable: Path, path: Path) -> tuple[int, int, int]:
    name = str(path)
    result = run(executable, "--emit", "token", path)
    source = path.read_bytes()
    _, marker_files = inspect_tokens(result.stdout, {name: source})
    markers = marker_files[name]
    check(markers, f"{path.name}: no test annotations found")
    deferred = DEFERRED.get(path.name, {})
    deferred_lines: set[int] = set()
    for snippet, reason in deferred.items():
        lines = [line for line, (kind, text) in markers.items() if kind == b"Error" and snippet in text]
        check(len(lines) == 1, f"{path.name}: expected one deferred Error for {reason} ({snippet!r})")
        deferred_lines.add(lines[0])
    expected = {line for line, (kind, _) in markers.items() if kind == b"Error"} - deferred_lines

    actual: set[int] = set()
    for diagnostic_path, first, _, last, _, code in diagnostics(result):
        check(diagnostic_path == name, f"{path.name}: unexpected diagnostic path {diagnostic_path!r}")
        check(last in expected, f"{path.name}:{last}: unexpected {code}")
        check(all(line not in markers for line in range(first, last)),
              f"{path.name}:{first}-{last}: {code} spans a separate marked case")
        actual.add(last)
    check(expected == actual, f"{path.name}: missing lexical diagnostics on lines {sorted(expected - actual)}")
    return sum(kind == b"OK" for kind, _ in markers.values()), len(expected), len(deferred_lines)


def check_snippets(executable: Path) -> None:
    def render(source: str, stage: str = "types") -> list[str]:
        result = run(executable, "--emit", stage, "--literal-code", source)
        check(len(diagnostics(result)) == 1, result.stderr.decode())
        return result.stderr.decode().splitlines()

    lines = render("i32 f() => true;")
    check(lines == [
        "<literal-code>:1:12: error[type.mismatch]: Expected `i32`, got `bool`.",
        "1 | i32 f() => true;",
        "  |            ^~~~",
    ], repr(lines))
    lines = render("i32 f() => 42", "cst")
    check(lines == [
        "<literal-code>:1:14: error[parse.expected-token]: Expected `;`.",
        "1 | i32 f() => 42",
        "  |              ^",
    ], repr(lines))
    lines = render("\ufeff\t/* 中文 */ @", "token")
    check(lines[0].startswith("<literal-code>:1:11: ") and lines[1:] == [
        "1 |     /* 中文 */ @",
        "  | " + " " * 15 + "^",
    ], repr(lines))
    lines = render("/* one\r\ntwo\r\nthree\r\nfour\r\nfive", "token")
    check(lines[0].startswith("<literal-code>:1:1-5:5: ") and lines[1:] == [
        "1 | /* one", "  | ^~~~~~", "2 | two", "  | ^~~", "  | ...",
        "4 | four", "  | ^~~~", "5 | five", "  | ^~~~",
    ], repr(lines))
    lines = render(" " * 400 + "@ // foo:1:1: error[lookalike]: text", "token")
    check(lines[1].startswith("1 | ...") and len(lines[1]) < 140
          and lines[1].index("@") == lines[2].index("^"), repr(lines))


def check_probes(executable: Path) -> None:
    check_snippets(executable)

    def literal(
        source: str, wanted: list[tuple[str, str]], expected_errors: tuple[str, ...] | list[str] = (),
    ) -> list[Token]:
        result = run(executable, "--emit", "token", "--literal-code", source)
        tokens, _ = inspect_tokens(result.stdout, {"<literal-code>": source.encode()})
        cases = [(token["kind"], token["spelling"]) for token in tokens["<literal-code>"]]
        check(cases == wanted + [("End", "")], f"{source!r}: unexpected tokens {cases!r}")
        codes = [entry[-1] for entry in diagnostics(result)]
        check(codes == list(expected_errors), f"{source!r}: unexpected diagnostic codes {codes!r}")
        return tokens["<literal-code>"]

    annotation_source = b"\n".join((
        rb"u8 a = '//'; // Error",
        rb"u8 b = '/*'; // Error",
        rb"u8 c = '\''; // OK",
        rb"u8 d = '\"'; // OK",
        rb"'outer: break 'outer 'y'; // OK: 'y' is the break value",
        rb"u32 n = 1'000; // OK: ' is a separator",
        rb"u32 n = 0xFF'FF; // OK: ' is a separator",
    ))
    check([kind for kind, _ in source_markers(annotation_source).values()]
          == [b"Error", b"Error", b"OK", b"OK", b"OK", b"OK", b"OK"],
          "character, label or digit separator obscured a real annotation")

    literal("", [])
    literal(
        "if (true) 1else 2 0break",
        [
            ("Keyword", "if"), ("Punctuation", "("), ("Identifier", "true"), ("Punctuation", ")"),
            ("Integer", "1"), ("Keyword", "else"), ("Integer", "2"),
            ("Integer", "0"), ("Keyword", "break"),
        ],
    )
    literal(
        "0xG 0oQ 0XFFp4",
        [
            ("Integer", "0"), ("Identifier", "xG"),
            ("Integer", "0"), ("Identifier", "oQ"),
            ("Integer", "0"), ("Identifier", "XFFp4"),
        ],
        ["lex.missing-base-digits", "lex.missing-base-digits", "lex.base-prefix-case"],
    )
    literal(" \t\r// comment\n/* multiline\r\ncomment */", [])
    tokens = literal(
        "u8 ** x>>=1..5 +++true 'outer: .5 1. 1st 1_000",
        [
            ("Identifier", "u8"), ("Operator", "*"), ("Operator", "*"), ("Identifier", "x"),
            ("Operator", ">>="), ("Integer", "1"), ("Operator", ".."), ("Integer", "5"),
            ("Operator", "++"), ("Operator", "+"), ("Identifier", "true"), ("Label", "'outer"),
            ("Punctuation", ":"), ("Operator", "."), ("Integer", "5"), ("Integer", "1"),
            ("Operator", "."), ("Integer", "1"), ("Identifier", "st"),
            ("Integer", "1"), ("Identifier", "_000"),
        ],
        ["lex.underscore-separator"],
    )
    check(tokens[0]["end"] < tokens[1]["begin"]
          and tokens[1]["end"] == tokens[2]["begin"], "incorrect star adjacency")

    literal(
        'f"{f"{x}"}{Point {name = "origin"}}"',
        [
            ("FormatStart", 'f"'), ("FormatText", ""), ("InterpolationStart", "{"),
            ("FormatStart", 'f"'), ("FormatText", ""), ("InterpolationStart", "{"),
            ("Identifier", "x"), ("InterpolationEnd", "}"), ("FormatText", ""), ("FormatEnd", '"'),
            ("InterpolationEnd", "}"), ("FormatText", ""), ("InterpolationStart", "{"),
            ("Identifier", "Point"), ("Punctuation", "{"), ("Identifier", "name"),
            ("Operator", "="), ("String", '"origin"'), ("Punctuation", "}"),
            ("InterpolationEnd", "}"), ("FormatText", ""), ("FormatEnd", '"'),
        ],
    )

    annotation_probe = b'x "// Error: quoted" // OK\n? // Error: real case\ny // OK'
    result = run(executable, "--emit", "token", "--literal-code", annotation_probe.decode())
    check(not diagnostics(result), "annotation probe unexpectedly emitted diagnostics")
    tokens, markers = inspect_tokens(result.stdout, {"<literal-code>": annotation_probe})
    check(set(markers["<literal-code>"]) == {1, 2, 3}, "quote content mistaken for annotation")
    rows = tokens["<literal-code>"]
    token_index = next(index for index, row in enumerate(rows) if row["spelling"] == "?")
    swallowed_end = annotation_probe.index(b"\n", rows[token_index]["begin"])
    row = rows[token_index]
    row.update({
        "kind": "String",
        "end": swallowed_end,
        "trailingBegin": swallowed_end,
        "trailingEnd": swallowed_end,
        "spelling": spelling(annotation_probe[row["begin"]:swallowed_end]),
    })
    rows[token_index + 1]["leadingBegin"] = swallowed_end
    corrupt_dump = result.stdout.splitlines()[0] + b"\n" + "\n".join(json.dumps(row) for row in rows).encode()
    try:
        inspect_tokens(corrupt_dump, {"<literal-code>": annotation_probe})
    except ValueError as error:
        check("annotation mismatch (missing [2], unexpected [], changed [])" in str(error),
              f"the corrupted dump failed for the wrong reason: {error}")
    else:
        check(False, "a token swallowing one of several annotations went undetected")

    with tempfile.TemporaryDirectory(dir=executable.parent) as temporary:
        folder = Path(temporary)
        raw_file = folder / "原文.aoo"
        raw = b'r#"x\r\n// Error: inside string\r"# fr"{{{x+\r\ny}}}"\r\n/* // Error: inside comment */\r// OK'
        raw_file.write_bytes(raw)
        invalid_file = folder / "invalid.aoo"
        invalid = 'café cafe\u0301\r\n名前 \t'.encode() + b'\xff tail // \xfe\r\nr"\xfc" after'
        invalid_file.write_bytes(invalid)
        bom = b"\xef\xbb\xbf"
        bom_file = folder / "bom.aoo"
        for raw_bom in (bom, bom + b"u8 x = 0;"):
            bom_file.write_bytes(raw_bom)
            clean = run(executable, "--emit", "token", bom_file)
            check(not diagnostics(clean), "an initial BOM must be skipped")
            rows, _ = inspect_tokens(clean.stdout, {str(bom_file): raw_bom})
            check(rows[str(bom_file)][0]["leadingEnd"] == len(bom), "CST lost the initial BOM trivia")
        misplaced = bom + b"@" + bom + b' // ' + bom + b'\n"' + bom + b'"'
        bom_file.write_bytes(misplaced)
        bad_bom = run(executable, "--emit", "token", bom_file)
        check([(row[1], row[2], row[-1]) for row in sorted(diagnostics(bad_bom))]
              == [(1, 1, "lex.reserved-character"), (1, 2, "lex.misplaced-bom"),
                  (1, 7, "lex.misplaced-bom"), (2, 2, "lex.misplaced-bom")],
              "misplaced BOM or first-line display column is incorrect")
        dump = folder / "tokens.jsonl"
        result = run(executable, "--emit", f"token={dump}", raw_file, invalid_file)
        check(not result.stdout, "file output also emitted tokens on stdout")
        errors = diagnostics(result)
        check(
            sorted((path, line, column, code) for path, line, column, _, _, code in errors)
            == [
                (str(invalid_file), 1, 6, "lex.identifier-nfc"),
                (str(invalid_file), 2, 5, "lex.invalid-utf8"),
                (str(invalid_file), 2, 15, "lex.invalid-utf8"),
                (str(invalid_file), 3, 3, "lex.invalid-utf8"),
            ],
            f"incorrect mixed-file Unicode diagnostics: {errors}",
        )
        for offset in (invalid.index(b"\xff"), invalid.index(b"\xfe"), invalid.index(b"\xfc")):
            check(f"byte offset {offset}.".encode() in result.stderr, "invalid UTF-8 diagnostic lost its raw byte offset")
        check(all(byte in result.stderr for byte in (rb"\xFF", rb"\xFE", rb"\xFC")),
              "invalid bytes were not escaped in the snippet")
        tokens, markers = inspect_tokens(dump.read_bytes(), {str(raw_file): raw, str(invalid_file): invalid})
        raw_tokens = tokens[str(raw_file)]
        check(raw_tokens[0]["spelling"] == 'r#"x\r\n// Error: inside string\r"#',
              "raw string normalized its line breaks")
        check(any(token["kind"] == "FormatText" and token["spelling"] == "{{" for token in raw_tokens),
              "raw formatted string lost doubled brace spelling")
        check(set(markers[str(raw_file)]) == {4}, "literal or block comment mistaken for annotation")
        check(tokens[str(invalid_file)][-2]["spelling"] == "after", "lexer failed to recover from invalid UTF-8")

        result = run(executable, "--emit", "token", raw_file, raw_file.with_name("absent.aoo"))
        check(result.returncode == 1 and b"could not read source file" in result.stderr,
              "missing positional file did not fail")
        inspect_tokens(result.stdout, {str(raw_file): raw})
        subdirectory = folder / "subdirectory"
        subdirectory.mkdir()
        alias = subdirectory / ".." / raw_file.name
        for destination in (raw_file, alias):
            result = run(executable, "--emit", f"token={destination}", raw_file)
            check(result.returncode == 1 and not result.stdout and b"also a source input" in result.stderr,
                  "dump destination aliasing the input did not fail")
            check(raw_file.read_bytes() == raw, "source contents changed")
        result = run(executable, "--emit", f"token={folder}", raw_file)
        check(result.returncode and not result.stdout and b"could not open output file" in result.stderr,
              "an invalid dump destination did not fail")

    for mode in ("ir", "asm"):
        result = run(executable, "--emit", mode, "--literal-code", "x")
        check(result.returncode == 1 and not result.stdout and b"error[" in result.stderr,
              f"{mode} dump did not report the source error")
    result = run(executable, "--emit", "mir", "--literal-code", "i32 x = 0;")
    check(result.returncode == 0 and not records("mir", result.stdout) and not result.stderr, "global-only MIR stage failed")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path, help="Path to the built aoo executable")
    add_jobs(parser)
    parser.add_argument("--fixture", action="append", help="Lexical fixture filename or path. Repeat to select multiple.")
    parser.add_argument("--skip-probes", action="store_true", help="Only run the selected design fixtures.")
    options = parser.parse_args(namespace=RunnerOptions())
    executable = options.executable.resolve()
    if not executable.is_file():
        parser.error(f"executable not found: {executable}")
    fixtures = (
        [Path(name) if Path(name).is_file() else FIXTURES / name for name in options.fixture]
        if options.fixture else sorted(FIXTURES.glob("*.aoo"))
    )
    names = ", ".join(path.name for path in fixtures)
    def fixture(path: Path) -> tuple[int, int, int]:
        counts = check_fixture(executable, path)
        print(f"{path.name}: {counts[0]} OK, {counts[1]} lexical errors, {counts[2]} deferred")
        return counts

    def probes() -> None:
        check_probes(executable)
        print("Focused CLI and token probes passed")

    tasks: list[tuple[str, Callable[[], tuple[int, int, int] | None]]] = [task(fixture, path, label=path.name) for path in fixtures]
    if not options.skip_probes:
        tasks.append(("focused probes", probes))
    checks = CheckRunner(options.jobs)
    failed = False
    if options.jobs == 1:
        counts: list[tuple[int, int, int] | None] = []
        for name, function in tasks:
            try:
                counts.append(function())
            except (OSError, ValueError, subprocess.SubprocessError) as error:
                print(f"FAIL {name}: {error}")
                failed = True
    else:
        counts = checks.run(tasks)

    total = [0, 0, 0]
    for result in counts:
        if result is not None:
            for i, count in enumerate(result):
                total[i] += count
    print(f"Verified {total[0]} OK, {total[1]} lexical errors, {total[2]} deferred across {names}")
    checks.finish()
    return int(failed)


if __name__ == "__main__":
    raise SystemExit(main())