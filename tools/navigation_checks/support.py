from __future__ import annotations

from pathlib import Path
from typing import NamedTuple, cast

from test_frontend import check
from lsp_checks.client import Client, Message, units


def memory_without_shared_ptr(root: Path, source: Path) -> list[str]:
    standard = root / "std"
    return [
        str(source),
        "--no-std-module", "std:memory",
        str(standard / "targets/x86_64-windows-msvc/runtime.h"),
        str(standard / "memory.aoo"),
        str(standard / "memory/box.aoo"),
        str(standard / "memory/dyn.aoo"),
    ]


def shared_ptr_program(root: Path) -> Message:
    return {
        "name": "SharedPtr design example",
        "arguments": memory_without_shared_ptr(root, root / "tests/examples/shared_ptr.aoo"),
    }


class Token(NamedTuple):
    text: str
    kind: str
    declaration: bool


def point(text: str, offset: int) -> Message:
    prefix = text[:offset]
    return {"line": prefix.count("\n"), "character": units(prefix.rsplit("\n", 1)[-1])}


def span(text: str, offset: int, word: str) -> Message:
    return {"start": point(text, offset), "end": point(text, offset + len(word))}


def token_map(client: Client, uri: str, code: str,
              styles: dict[tuple[int, int], set[str]] | None = None) -> dict[tuple[int, int], Token]:
    provider = client.capabilities["semanticTokensProvider"]
    check(provider["full"], repr(provider))
    kinds: list[str] = provider["legend"]["tokenTypes"]
    modifiers: list[str] = provider["legend"]["tokenModifiers"]
    data: list[int] = client.request("textDocument/semanticTokens/full", textDocument={"uri": uri})["data"]
    check(len(data) % 5 == 0, repr(data))
    lines = code.splitlines()
    result: dict[tuple[int, int], Token] = {}
    line = column = end = 0
    for i in range(0, len(data), 5):
        delta, start, width, kind, flags = data[i:i + 5]
        line += delta
        column = start if delta else column + start
        check(delta >= 0 and start >= 0 and width > 0 and (delta or column >= end), repr(data[i:i + 5]))
        end = column + width
        check(0 <= kind < len(kinds) and 0 <= flags < 1 << len(modifiers), repr(data[i:i + 5]))
        check(end <= units(lines[line]), lines[line])
        text = lines[line].encode("utf-16-le")[2 * column:2 * end].decode("utf-16-le")
        if styles is not None:
            styles[line, column] = {name for bit, name in enumerate(modifiers) if flags & (1 << bit)}
        result[line, column] = Token(text, kinds[kind], bool(flags & (1 << modifiers.index("declaration"))))
    return result


def tokens(client: Client, uri: str, code: str) -> list[Token]:
    return list(token_map(client, uri, code).values())


def definition(client: Client, uri: str, code: str, offset: int) -> Message | list[Message] | None:
    return client.request("textDocument/definition", textDocument={"uri": uri}, position=point(code, offset))


def hover_text(answer: Message) -> str:
    contents = answer["contents"]
    return "\n\n".join(cast(list[str], contents)) if isinstance(contents, list) else contents["value"]


def hover(client: Client, uri: str, code: str, offset: int, word: str, signature: str) -> None:
    answer = client.request("textDocument/hover", textDocument={"uri": uri}, position=point(code, offset))
    check(answer and answer["range"] == span(code, offset, word), f"{word}: {answer}")
    check(signature in hover_text(answer), f"{signature}: {answer}")


def check_use(client: Client, path: Path, code: str, marked: dict[tuple[int, int], Token],
              use: str, word: str, target: str, kind: str, signature: str) -> None:
    uri = path.as_uri()
    start = code.index(use) + use.rindex(word)
    site = code.index(target) + target.rindex(word)
    expected: Message = {"uri": uri, "range": span(code, site, word)}
    for offset, declaration in ((site, True), (start, False)):
        pos = point(code, offset)
        token = marked.get((pos["line"], pos["character"]))
        check(token == Token(word, kind, declaration), f"{use} at {pos}: {token}")
    for offset in (start, start + len(word)):
        actual = definition(client, uri, code, offset)
        check(actual == expected, f"{use} at {offset}: {actual} != {expected}")
    for offset in (start, start + len(word) - 1):
        answer = client.request("textDocument/hover", textDocument={"uri": uri}, position=point(code, offset))
        check(answer and answer["range"] == span(code, start, word), f"{use} at {offset}: {answer}")
        check(signature in hover_text(answer), f"{signature}: {answer}")


MARKDOWN: Message = {"textDocument": {"hover": {"contentFormat": ["plaintext", "markdown"]}}}


def exact(client: Client, path: Path, code: str, snippet: str, word: str, declaration: str | tuple[str, str],
          documentation: str = "", *, plaintext: bool = False, prototype: str = "", expression: str = "",
          within: int | None = None, caret: int = 0, layout: tuple[int, int] | None = None) -> None:
    offset = code.index(snippet) + (snippet.index(word) if within is None else within)
    answer = client.request("textDocument/hover", textDocument={"uri": path.as_uri()}, position=point(code, offset + caret))
    signature, details = (declaration, "") if isinstance(declaration, str) else declaration
    if layout is not None:
        size, align = (f"{count} {'byte' if count == 1 else 'bytes'}" for count in layout)
        documentation = "\n\n".join(filter(None, (documentation, f"Size: {size}. Alignment: {align}.")))
    fence = chr(96) * 3
    blocks = [(value, language) for value, language in
              ((expression, "aoo"), (signature, "aoo"), (prototype, "c"), (details, "aoo"), (documentation, ""))
              if value]
    expected: dict[str, str] | list[str]
    if plaintext:
        expected = {"kind": "plaintext", "value": "\n\n".join(value for value, _ in blocks)}
    else:
        expected = []
        for value, language in blocks:
            delimiter = fence
            while delimiter in value:
                delimiter += chr(96)
            expected.append(f"{delimiter}{language}\n{value}\n{delimiter}" if language else value)
    check(answer and answer["range"] == span(code, offset, word) and answer["contents"] == expected,
          f"{snippet} ({word}): {answer} != {expected}")


def hover_sections_text(answer: Message) -> str:
    contents = answer["contents"]
    if not isinstance(contents, list):
        return contents["value"]
    return "\n\n".join(part.split("\n", 1)[1].rsplit("\n", 1)[0] if part.startswith("```") else part for part in cast(list[str], contents))