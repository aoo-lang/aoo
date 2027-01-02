from __future__ import annotations

import json
import re
from pathlib import Path
from typing import Any, cast

import check_process
from test_frontend import ROOT, check
from test_parser import read_trees

from .client import Message, Client, server, units


def document_structure(compiler: Path, root: Path) -> None:
    path = root / "structure.aoo"
    uri = path.as_uri()
    text = ("type Array {\r\n"
            "    u8 count;\r\n"
            "public:\r\n"
            "    void new() {\r\n"
            "        /* 😺 => */ i32! x = 1;\r\n"
            "        x += 2;\r\n"
            "    }\r\n"
            "}\r\n"
            "enum Choice {\r\n"
            "    Good,\r\n"
            "else:\r\n"
            "    Bad,\r\n"
            "}")
    def folding(client: Client, uri: str) -> list[tuple[int, int]]:
        return [(item["startLine"], item["endLine"]) for item in
                client.request("textDocument/foldingRange", textDocument={"uri": uri})]
    with server(compiler, root) as client:
        client.open(path, text)
        expected = [(0, 6), (2, 6), (3, 5), (8, 11), (10, 11)]
        check(folding(client, uri) == expected, repr(folding(client, uri)))
        client.edit(path, 2, text.replace("}\r\nenum", "enum"))
        recovered = folding(client, uri)
        check(all(end < 7 for start, end in recovered if start < 7), repr(recovered))
        client.edit(path, 3, text)
        check(folding(client, uri) == expected, repr(folding(client, uri)))
        untitled = "untitled:Untitled-1"
        client.send("textDocument/didOpen", {"textDocument": {
            "uri": untitled, "languageId": "aoo", "version": 1, "text": text,
        }})
        check(folding(client, untitled) == expected, "untitled folding")
        sections = ("public:\r\n"
                    "void one() {\r\n"
                    "    i32 x = 1;\r\n"
                    "    x;\r\n"
                    "}\r\n"
                    "private:\r\n"
                    "void two() {\r\n"
                    "    i32 y = 2;\r\n"
                    "    y;\r\n"
                    "}")
        client.edit(path, 4, sections)
        expected_sections = [(0, 4), (1, 3), (5, 9), (6, 8)]
        check(folding(client, uri) == expected_sections, repr(folding(client, uri)))
        client.edit(path, 5, sections + "\r\n// End of the private section.\r\n")
        extended = [(0, 4), (1, 3), (5, 10), (6, 8)]
        check(folding(client, uri) == extended, repr(folding(client, uri)))
        header = root / "structure.h"
        client.open(header, "struct C { int n; };")
        for method in ("foldingRange", "documentHighlight"):
            check(client.request("textDocument/" + method, textDocument={"uri": header.as_uri()},
                                 position={"line": 0, "character": 9}) is None, method)


def symbol_highlights(compiler: Path, root: Path) -> None:
    lexical = (ROOT / "src/frontend/syntax/lexer.hpp").read_text("utf-8")
    symbols = re.findall(r'\{"([^"]+)"', lexical.split("Symbol symbols[]", 1)[1].split("};", 1)[0])
    excluded = set("(){},;:")
    path = root / "highlight.aoo"
    code = ["// Compounds and constituent spellings coexist on adjacent lines."]
    selected: dict[str, list[Message]] = {}
    for spelling in symbols:
        selected[spelling] = []
        for left, right in ((" ", " "), ("alpha", "beta"), ("左", "右")):
            # Start with a block comment to force a UTF-16 vs UTF-8 column difference.
            prefix = "/*😺*/ " + left
            pos = {"line": len(code), "character": units(prefix)}
            selected[spelling].append({"kind": 1, "range": {
                "start": pos, "end": {"line": len(code), "character": pos["character"] + len(spelling)},
            }})
            code.append(prefix + spelling + right)
    code.extend(('// ignored = => +=', 'c"ignored = => +="', 'f"ignored = => += {1+2}"'))
    text = "\r\n".join(code)
    path.write_bytes(text.encode())
    emitted = check_process.run([compiler, "--no-std", "--emit", "token", path],
                             capture_output=True, check=False, timeout=20)
    check(emitted.stdout, repr(emitted.stderr))
    def position(offset: int, source: bytes) -> Message:
        lines = source[:offset].decode().split("\n")
        return {"line": len(lines) - 1, "character": units(lines[-1])}

    def from_lexer(output: bytes, source: bytes) -> dict[str, list[Message]]:
        result: dict[str, list[Message]] = {}
        for item in map(json.loads, output.splitlines()[1:]):
            if item["kind"] not in ("Operator", "Punctuation"):
                continue
            result.setdefault(item["spelling"], []).append({"kind": 1, "range": {
                "start": position(item["begin"], source), "end": position(item["end"], source),
            }})
        return result

    lexed = from_lexer(emitted.stdout, text.encode())
    check(set(lexed) == set(symbols), "lexer did not emit the complete fixture symbol table")
    with server(compiler, root) as client:
        def query(position: Message) -> Any:
            return client.request("textDocument/documentHighlight", textDocument={"uri": path.as_uri()}, position=position)
        client.open(path, text)
        legend: list[str] = client.capabilities["semanticTokensProvider"]["legend"]["tokenTypes"]
        data: list[int] = client.request("textDocument/semanticTokens/full", textDocument={"uri": path.as_uri()})["data"]
        type_positions: set[tuple[int, int]] = set()
        line = column = 0
        for delta_line, delta_column, length, kind, _ in zip(*[iter(data)] * 5):
            line += delta_line
            column = delta_column if delta_line else column + delta_column
            if length == 1 and legend[kind] == "type":
                type_positions.add((line, column))
        for spelling, sites in selected.items():
            if spelling in ("[", "]"):
                # Their grammar roles and paired ranges are asserted below.
                continue
            for site in sites:
                start = site["range"]["start"]
                for shift in range(len(spelling)):
                    result = query({**start, "character": start["character"] + shift})
                    if spelling in excluded:
                        # A caret directly after an identifier still belongs to it.
                        expected_punctuation: list[Message] = [] if site is sites[0] else query({**start, "character": start["character"] - 1})
                        check(result == expected_punctuation, f"Excluded punctuation {spelling!r}: {result!r}")
                    elif spelling[shift] in "<>" and (start["line"], start["character"] + shift) in type_positions:
                        check(result == [], f"Generic angle {spelling!r} at {start} + {shift}: {result!r}")
                    else:
                        check(result and site in result and all(item in lexed[spelling] for item in result),
                              f"{spelling!r} at {start} + {shift}: {result!r}")
                if spelling not in excluded and site is sites[0]:
                    check(query(site["range"]["end"]) == query(start), f"trailing-space caret for {spelling!r}")
        for line in range(len(code) - 3, len(code)):
            check(query({"line": line, "character": code[line].index("=")}) == [], repr(code[line]))
        client.edit(path, 2, "i32 read() => 2+3;\r\n+")
        check(len(query({"line": 1, "character": 1})) == 1, "recovered operator at edited EOF")
        client.edit(path, 3, text)
        check(selected["=>"][0] in query(selected["=>"][0]["range"]["start"]), "restored source")

        adjacent = "void f(i32! a, i32 b) { a=b; i32 x:=b; a+++b; }\n[]i32() g() => []i32()=>2;"
        client.edit(path, 4, adjacent)
        for snippet in ("f(", "a,", "b)", "b;"):
            offset = adjacent.index(snippet)
            matches = query(position(offset, adjacent.encode()))
            check(matches and query(position(offset + 1, adjacent.encode())) == matches, f"trailing caret: {snippet}")
        for snippet, spelling in (("a=b", "="), ("x:=b", ":="), ("a+++b", "++"), ("+++b", "+"), ("()=>", "=>")):
            start = adjacent.index(snippet) + snippet.index(spelling)
            if snippet == "+++b":
                start += 2
            here = position(start, adjacent.encode())
            result = query(here)
            check(result and any(entry["range"]["start"] == here
                                 and entry["range"]["end"]["character"] == here["character"] + len(spelling)
                                 for entry in result), f"{snippet}: {result}")

        compounds = (
            "import lib:*;\n"
            "type Box<type T> {}\n"
            "type Vec {\n"
            "    i32 op+(self, i32 v) => v;\n"
            "    i32* op[](self, usize i) => void;\n"
            "    i32 op<<type V>(self, V v) => 0;\n"
            "    i32 op<<<type V>(self, V v) => 0;\n"
            "}\n"
            "void test(Vec v, Box<Box<u8>> item, i32 n) {\n"
            "    Vec:op+(v, n);\n"
            "    Vec:op[](v, 0);\n"
            "    n + n; n * n; n << 1; n >> 2;\n"
            "}"
        )
        client.edit(path, 5, compounds)
        for snippet, spelling, count in (("lib:*", "*", 1), ("i32 op+", "op+", 2),
                                         ("i32* op[]", "op[]", 2), ("op<<type", "op<", 1),
                                         ("op<<<type", "op<<", 1), ("n * n", "*", 1),
                                         ("n + n", "+", 1), ("n >> 2", ">>", 1)):
            at = compounds.index(snippet) + snippet.index(spelling)
            expected_start = position(at, compounds.encode())
            for delta in range(len(spelling)):
                result = query(position(at + delta, compounds.encode()))
                check(result and len(result) == count and all(
                      item["range"]["end"]["character"] - item["range"]["start"]["character"] == len(spelling)
                      for item in result) and any(item["range"]["start"] == expected_start for item in result),
                      f"{spelling!r} in {snippet!r} at +{delta}: {result!r}")
        at = compounds.index("Box<Box<u8>>") + len("Box<Box<u8")
        for delta in range(2):
            result = query(position(at + delta, compounds.encode()))
            check(result == [], f"split generic closer: {result!r}")

        with_trivia = (
            "type Vec {\n"
            "    i32 n;\n"
            "    i32 op /* note => */ +(self, i32 v) => self.n + v;\n"
            "}\n"
            "i32 use(Vec p) => p.n;"
        )
        client.edit(path, 6, with_trivia)
        encoded = with_trivia.encode()
        at_comment = with_trivia.index("=>")
        check(query(position(at_comment, encoded)) == [], "operator name must never span a comment")
        at_operator = with_trivia.index("+(self")
        result = query(position(at_operator, encoded))
        check(result and len(result) == 2 and all(
              item["range"]["end"]["character"] <= position(at_comment, encoded)["character"]
              or item["range"]["start"]["character"] > position(at_comment, encoded)["character"]
              for item in result), f"comment intersects an operator name: {result!r}")
        for snippet in ("self.n", "p.n"):
            at = with_trivia.index(snippet) + len(snippet) - 1
            result = query(position(at, encoded))
            check(result and len(result) == 3 and all(
                  item["range"]["end"]["character"] - item["range"]["start"]["character"] == 1
                  for item in result), f"member name at shared caret boundary: {result!r}")

        arrow_roles = {
            "ExpressionBody": "expression body",
            "LambdaExpression": "lambda body",
            "MatchArm": "match arm",
            "UnwrapHandler": "match arm",
        }
        for name, declaration, member, required_arrows in (
            ("container/array.aoo", "export type Array<", "    Array<T> new(", ("expression body", "lambda body")),
            ("text/string.aoo", "export type String {", "    String fromFormat<", ("expression body", "match arm")),
        ):
            source_path = ROOT / "std" / name
            original = source_path.read_bytes()
            source = original.decode()
            lines = source.splitlines()
            begin = next(i for i, line in enumerate(lines) if line.startswith(declaration))
            end = lines.index("}", begin) - 1
            public = lines.index("public:", begin, end)
            method = next(i for i in range(public, end) if lines[i].startswith(member))
            folds = ((begin, end), (public, end), (method, lines.index("    }", method, end) - 1))
            client.open(source_path, source)
            document = {"uri": source_path.as_uri()}
            ranges = client.request("textDocument/foldingRange", textDocument=document)
            check(all({"startLine": begin, "endLine": end} in ranges for begin, end in folds), repr(ranges))
            emitted = check_process.run([compiler, "--no-std", "--emit", "token", source_path],
                                     capture_output=True, check=True, timeout=20)
            lexed = from_lexer(emitted.stdout, original)
            opens = [item["range"]["start"] for item in lexed["["]]
            expected: dict[str, list[Message]] = {}
            for match in re.finditer(rb"(?<!op)\[([^\]\r\n]*)\]", original):
                if position(match.start(), original) not in opens:
                    continue
                contents = match[1]
                closure = re.match(rb"[ \t]+\w+[ \t]+\([^\r\n)]*\)[ \t]*=>", original[match.end():]) if not contents else None
                if closure:
                    label = "lambda capture"
                else:
                    label = ("slice type" if not contents else "array type" if contents == b"auto" else
                             "slice" if contents.startswith(b"..") or contents == b"range" else "index")
                spans = [(match.start(), match.end())] if not contents else [
                    (match.start(), match.start() + 1), (match.end() - 1, match.end())
                ]
                expected.setdefault(label, []).extend({"kind": 1, "range": {
                    "start": position(first, original), "end": position(last, original),
                }} for first, last in spans)
            parsed = check_process.run([compiler, "--no-std", "--emit", "cst", source_path],
                                       capture_output=True, check=True, timeout=20)
            trees = read_trees(parsed.stdout)
            check(len(trees) == 1, f"std/{name}: expected one CST, got {list(trees)}")
            nodes = next(iter(trees.values())).nodes
            arrows: list[tuple[int, int, str]] = []
            assignments: list[Message] = []
            for parent in nodes:
                for child_index in parent.children:
                    leaf = nodes[child_index].leaf
                    if leaf is None:
                        continue
                    first, last = leaf.span
                    if original[first:last] == b"=" and parent.kind == "AssignmentExpression":
                        assignments.append(position(first, original))
                    if original[first:last] != b"=>":
                        continue
                    kind = parent.kind
                    check(kind in arrow_roles, f"std/{name}: unexpected CST parent {kind} for => at {position(first, original)}")
                    arrows.append((first, last, arrow_roles[kind]))
            arrow_sites: list[Message] = []
            for first, last, role in sorted(arrows):
                item: Message = {"kind": 1, "range": {"start": position(first, original), "end": position(last, original)}}
                arrow_sites.append(item)
                expected.setdefault(role, []).append(item)
            check(arrow_sites == lexed.get("=>", []), f"std/{name}: CST and lexer disagree on => spans")
            for role in required_arrows:
                check(role in expected, f"std/{name}: no => for {role}")
            for item in lexed.get(":=", []):
                line, column = (cast(int, item["range"]["start"][part]) for part in ("line", "character"))
                role = "transfer assignment" if lines[line][:column].rstrip().endswith("]") else "transfer initializer"
                expected.setdefault(role, []).append(item)
            for item in lexed["="]:
                line, column = (cast(int, item["range"]["start"][part]) for part in ("line", "character"))
                prefix = lines[line][:column]
                if "{" in prefix and re.search(r"\{\w+\s*$", prefix):
                    role = "field initializer"
                elif prefix.startswith("    usize count"):
                    role = "field default"
                elif item["range"]["start"] in assignments:
                    role = "assignment"
                elif prefix.startswith("export type "):
                    role = "type alias"
                else:
                    role = "declaration initializer"
                expected.setdefault(role, []).append(item)
            for label, sites in expected.items():
                for item in sites:
                    result = client.request("textDocument/documentHighlight", textDocument=document, position=item["range"]["start"])
                    matches = [] if label in ("slice", "index", "lambda capture") else sites
                    check(result == matches, f"{name} {label} at {item}: {result!r} != {matches!r}")
            client.close(source_path)


def highlight_roles(compiler: Path, root: Path) -> None:
    # Each marker names the grammar group and the exact span the server must
    # return. Repeated labels assert positives, distinct labels assert negatives.
    marked = r'''
@{module|module} samples;
@{import|import} @{import module|module} other @{alias|as} tools;
@{import|import} lib:item @{alias|as} name;
@{reexport|export} lib:item;
@{export|export} @{type declaration|type} Pair@{generic open|<}@{type parameter|type} T@{generic close|>} @{positional type|[}
    T first;
    T second;
@{positional type|]}
@{type alias|type} Alias = Pair@{generic open|<}u16@{generic close|>};
@{trait declaration|trait} Clone { ... }
@{trait alias|trait} Copy = Clone;
@{trait implementation|trait} Clone @{implementation in|in} Pair@{generic open|<}@{type parameter|type} T@{generic close|>} { ... }
@{enum declaration|enum} Error @{enum tag|as} u16 @{enum for|for} Clone { Good, @{enum failure|else}: Bad }

@{type declaration|type} Buffer {
@{section public|public}:
    @{member private|private} u16@{array|[}4@{array|]} buffer;
    u16@{slice type|[]} view;
    u16@{pointer|*} pointer;
    @{dup declaration|dup} = @{dup auto|auto};
    @{destructor|~}@{receiver|self}@{mutable|!} {}
    u16@{pointer|*} @{op index|op[]}(@{receiver|self}, usize @{word|index}) => @{self value|self}.pointer;
    u16@{pointer|*} @{op index mut|op[]!}(@{receiver|self}@{mutable|!}, usize @{word|index}) => @{self value|self}.pointer;
    u16@{slice type|[]} @{op slice|op[..]}(@{receiver|self}, usize..usize range) => @{self value|self}.view;
    u16@{slice type|[]} @{op slice mut|op[..]!}(@{receiver|self}@{mutable|!}, usize..usize range) => @{self value|self}.view;
    bool @{op if|op if}(@{receiver|self}) => true;
    u16~>u16 @{op in|op in}(@{receiver|self}) => @{void value|void};
    u16~>u16 @{op in mut|op in!}(@{receiver|self}@{mutable|!}) => @{void value|void};
    @{void type|void} clear(@{receiver|self}@{mutable|!}) @{void contract|~}@{contract self|self}@{contract dot|.}pointer {
        @{void expression|~}@{self value|self}.pointer;
    }
}

@{void type|void} test@{generic open|<}@{type parameter|type} T, @{trait parameter|trait} C, @{enum parameter|enum} E@{generic close|>}(
    @{void parameter|~}Buffer b, usize idx, usize..usize rng, usize@{mutable|!} n) @{conditional declaration|if} Clone @{query in|in} T {
    @{inference|auto} x = @{dup expression|dup} b.buffer@{index|[}idx@{index|]};
    @{inference|auto} y = b.view@{slice|[}rng@{slice|]};
    @{inference|auto} z = b.view@{slice|[}..idx@{slice|]}@{index|[}idx@{index|]};
    @{type expression|type}(x) copy = x @{cast|as} u16;
    usize length = T:@{type reflection|type}:size + T:@{type reflection|type}:align;
    u16@{array|[}2@{array|]} init = @{positions|[}1, 2@{positions|]};
    Pair<u16> point = Pair<u16> @{positions|[}1, 2@{positions|]};
    u16@{array|[}4@{array|]} repeated = @{positions|[}0; 4@{positions|]};
    u16@{array|[}@{array length auto|auto}@{array|]} inferred = @{positions|[}1, 2@{positions|]};
    @{destructure auto|auto} @{destructure|[}first, @{destructure void|void}@{destructure|]} = init;
    @{closure type|[}u16@{closure type|]}u16() closure = @{captures|[}first@{captures|]}u16() => first;
    @{closure type|[]}u16() noCapture = @{captures|[]}u16() => 2;
    @{inference|auto} capturing = @{captures|[}@{inference|auto} c = first@{captures|]}bool(u16 a) => c != a;
    @{if statement|if} Clone @{query in|in} T {
        n = n @{multiplication|*} 2;
    } @{else statement|else} {
        n = @{negation|!}n@{grant|!};
    }
    usize result = @{if expression|if} (true) n @{else expression|else} 1;
    @{loop|for} usize i @{loop in|in} 0..idx {
        @{if statement|if} i @{comparison|<} idx { @{continue|continue}; }
        @{break|break};
    }
    @{loop|for} u16 item @{loop in|in} @{iterator in|in} b {}
    @{void type|void} done = @{void value|void};
    @{return|return};
}
u16 unwrap(u16@{pointer|*}? ptr) {
    u16@{pointer|*} next = ptr @{else unwrap|else} @{return|return} 0;
    @{return|return} @{dereference|*}next;
}
usize~>usize run() { @{yield|yield} 2; @{return|return} 0; }
usize evaluate(usize n) => @{match|match} n { 0 => 2; @{else match|else} => 1; };
u16 operatorPath(Buffer b) => Buffer:@{op index|op[]}(b, 0)??;
@{void type|void} defaults@{generic open|<}u8 N @{comptime default|:=} 1, u8 M @{comptime default|:=} 2@{generic close|>}(
    u8 left @{runtime default|:=} N, u8 right @{runtime default|:=} M) {}
@{void type|void} transfers(u8@{mutable|!}@{pointer|*} p, u8@{mutable|!}@{pointer|*} q) {
    defaults@{generic open|<}M@{comptime named|:=}4, N @{comptime named|:=} 3@{generic close|>}(right@{runtime named|:=}5, left @{runtime named|:=} 6);
    u8 a @{transfer initialization|:=} @{dereference|*}p;
    u8 b @{transfer initialization|:=} @{dereference|*}q;
    @{dereference|*}p @{transfer assignment|:=} a;
    @{dereference|*}q @{transfer assignment|:=} b;
}
@{void type|void} text(u16 @{word|index}) {
    // Do not highlight index, if, as or [ ] in a comment.
    /// Do not highlight index or T:type:size in documentation.
    c"index if as [ ]";
    'i';
    sink(f"index if as [ ] { @{word|index} + 1 }");
}
'''
    path = root / "highlight-roles.aoo"
    groups: dict[str, list[tuple[int, int]]] = {}
    cursor = 0
    pieces: list[str] = []
    size = 0
    for marker in re.finditer(r"@\{([^|]+)\|([^}]+)\}", marked):
        before = marked[cursor:marker.start()]
        pieces.extend((before, marker[2]))
        size += len(before)
        groups.setdefault(marker[1], []).append((size, size + len(marker[2])))
        size += len(marker[2])
        cursor = marker.end()
    pieces.append(marked[cursor:])
    text = "".join(pieces)
    lexical = (ROOT / "src/frontend/syntax/lexer.hpp").read_text("utf-8")
    keywords = set(re.findall(r'"([a-z]+)"', lexical.split("keywords[]", 1)[1].split("};", 1)[0]))
    covered = set(re.findall(r"[a-z]+", " ".join(text[a:b] for sites in groups.values() for a, b in sites)))
    check(keywords <= covered, f"Uncovered keywords: {keywords - covered}")

    def position(at: int) -> Message:
        head = text[:at]
        return {"line": head.count("\n"), "character": units(head.rsplit("\n", 1)[-1])}

    with server(compiler, root) as client:
        client.open(path, text)

        def query(at: int) -> Any:
            return client.request("textDocument/documentHighlight", textDocument={"uri": path.as_uri()}, position=position(at))

        editor_delimiters = {"generic open", "generic close", "index", "slice", "positional type",
                             "captures", "closure type", "positions", "destructure"}
        for label, sites in groups.items():
            expected = [] if label in editor_delimiters else [
                {"kind": 1, "range": {"start": position(a), "end": position(b)}} for a, b in sites
            ]
            for first, last in sites:
                for at in range(first, last):
                    actual = query(at)
                    check(actual == expected, f"{label} at {position(at)}: {actual!r} != {expected!r}")
        for sample in ("index, if", "index or T:", "index if as", "i';"):
            for offset in (m.start() for m in re.finditer(re.escape(sample), text)):
                check(query(offset) == [], f"non-code highlight: {sample!r} at {position(offset)}")

        text = "void f(u16[] xs, usize idx) { xs[idx;"
        client.edit(path, 2, text)
        check(query(text.rindex("[")) == [], "an unmatched bracket paired with another construct")