from __future__ import annotations

from pathlib import Path
import re

from lsp_checks.client import Client, Message, server
from navigation_checks.support import MARKDOWN, Token, definition, hover_text, point, span, token_map
from test_frontend import check


def at(path: Path, code: str, offset: int) -> Message:
    return {"textDocument": {"uri": path.as_uri()}, "position": point(code, offset)}


def variant_contexts(compiler: Path, root: Path) -> None:
    path = root / "variants.aoo"
    declarations = """enum Res<type V, type F> { Ok(V), Err(F) }
enum Kind { One, Two(i32) }
type Holder { public Kind k; }
void take(Kind value) {}
void takeHolder(Holder value) {}
"""
    operands = """take(One);
    takeHolder({k = One});
    Kind! local = One;
    local = Two(1);
    bool same = local == One;
    Holder hold = {k = One};
    i32 count = match local { One => 0; Two(n) => n; };"""
    bodies = """Res<{value}, u8> result{suffix}(~{value} v, bool flag) {{
    if {choice} {{ if flag {{ return Ok(~v); }} return Err(1); }}
    if flag {{ return Ok(~v); }} return Err(1);
}}
Holder fields{suffix}(bool flag) {{
    if {choice} {{ return {{k = One}}; }}
    return {{k = Two(1)}};
}}
Kind chosen{suffix}(bool flag) =>
    if ({choice}) (if (flag) One else Two(1)) else (if (flag) One else Two(1));
Kind direct{suffix}(bool flag) => if (flag) One else Two(1);
void operands{suffix}(bool flag) {{
    if {choice} {{ {operands} }}
    {operands}
}}
"""
    plain = bodies.format(value="u8", suffix="Plain", choice="flag", operands=operands)
    generic = bodies.format(value="T", suffix="<type T>", choice="T == u8", operands=operands)
    vacant = "Res<T, u8> vacant<type T>() { if T == void { return Ok; } return Err(1); }\n"
    season = """enum Season { Q1, Q2 }
Season getSeason<u8 monthComp := 13>(u8 month := 13) if monthComp < 14 {
    if monthComp == 13 { return match month { 1..=6 => Q1; else => Q2; }; }
    else return match monthComp { 1..=6 => Q1; else => Q2; };
}
"""
    base = declarations + plain + generic + vacant + season
    one = """void first(bool flag) {
    result<u8>(1, flag);
    fields<u8>(flag);
    chosen<u8>(flag);
    direct<u8>(flag);
    operands<u8>(flag);
    vacant<void>();
    getSeason<11>();
}
"""
    two = one.replace("first", "second").replace("<u8>", "<u16>").replace("<void>", "<u8>").replace("<11>", "<13>")
    targets = {word: declarations.index(site) + site.rindex(word) for word, site in (
        ("Ok", "{ Ok"), ("Err", ", Err"), ("One", "{ One"), ("Two", ", Two"), ("k", "Kind k"),
    )}
    marked_words = re.compile(r"\b(Ok|Err|One|Two|k)\b")
    path.write_text(base, encoding="utf-8")
    program = {"name": "variant contexts", "arguments": ["--no-std", path.name]}
    with server(compiler, root, [program], capabilities=MARKDOWN) as client:
        for version, code in enumerate((base, base + one, base + one + two, base), 1):
            if version == 1:
                client.open(path, code)
            else:
                client.edit(path, version, code)
            issues = client.diagnostics(path, version)
            check(not issues, repr(issues))
            tokens = token_map(client, path.as_uri(), code)

            def results(source: str, start: int) -> list[object]:
                hovers: list[object] = []
                for found in marked_words.finditer(source):
                    word = found[0]
                    offset = start + found.start()
                    pos = point(code, offset)
                    target = {"uri": path.as_uri(), "range": span(code, targets[word], word)}
                    answer = client.request("textDocument/hover", **at(path, code, offset))
                    check(answer and answer["range"] == span(code, offset, word), f"{version} {word} {pos}: {answer}")
                    check(definition(client, path.as_uri(), code, offset) == target, f"{version} {word} {pos}: {target}")
                    token = tokens.get((pos["line"], pos["character"]))
                    check(token == Token(word, "property" if word == "k" else "enumMember", False), f"{pos}: {token}")
                    hovers.append(answer["contents"])
                return hovers

            concrete = results(plain, len(declarations))
            check(concrete == results(generic, len(declarations) + len(plain)),
                  f"generic hover differs from ordinary hover in revision {version}")
            check(concrete[:2] == results(vacant, base.index(vacant)), f"payloadless branch in revision {version}")
            for found in re.finditer(r"=> (Q[12])", season):
                word = found[1]
                offset = base.index(season) + found.start(1)
                pos = point(code, offset)
                target = {"uri": path.as_uri(), "range": span(code, base.index(word), word)}
                check(tokens.get((pos["line"], pos["character"])) == Token(word, "enumMember", False), str(pos))
                check(definition(client, path.as_uri(), code, offset) == target, f"{word}: {pos}")
                answer = client.request("textDocument/hover", **at(path, code, offset))
                check(answer and hover_text(answer).endswith(f"Season:{word}\n```"), repr(answer))


def dependent_variant_contexts(compiler: Path, root: Path) -> None:
    path = root / "dependent.aoo"
    base = """enum Kind { A, B(i32) }
type Holder { public i32 field; }
T make<type T>() => {field = 1};
T variant<type T>() => A;
"""
    code = base + "Holder use() => make<Holder>();\nKind illegal() => variant<Kind>();"
    path.write_text(base, encoding="utf-8")
    program = {"name": "dependent contexts", "arguments": ["--no-std", path.name]}
    with server(compiler, root, [program], capabilities=MARKDOWN) as client:
        client.open(path, base)
        client.diagnostics(path)
        client_tokens = token_map(client, path.as_uri(), base)
        field = base.index("field =")
        variant = base.index("=> A") + len("=> ")
        for offset in (field, variant):
            pos = point(base, offset)
            check((pos["line"], pos["character"]) not in client_tokens, repr(pos))
            check(definition(client, path.as_uri(), base, offset) is None, repr(pos))
            check(client.request("textDocument/hover", **at(path, base, offset)) is None, repr(pos))
        client.edit(path, 2, code)
        issues = client.diagnostics(path, 2)
        check(any(d["severity"] == 1 for d in issues), repr(issues))
        check(definition(client, path.as_uri(), code, variant) is None, "dependent variant resolved")
        check(client.request("textDocument/hover", **at(path, code, variant)) is None, "dependent variant hover")
        check(definition(client, path.as_uri(), code, field) == {
            "uri": path.as_uri(), "range": span(code, base.index("field;"), "field"),
        }, "instance field not resolved")
        answer = client.request("textDocument/hover", **at(path, code, field))
        check(answer and "(field) i32 Holder:field" in hover_text(answer), repr(answer))


def discarded_variant_contexts(compiler: Path, root: Path) -> None:
    path = root / "discarded.aoo"
    base = """enum Kind { One, Two(i32) }
type Holder { public Kind k; }
Kind pick<u8 N>() => match N { 0 => One; else => Two(1); };
Holder make<u8 N>() {
    match N { 0 { return {k = One}; } else { return {k = Two(1)}; } };
}
void plain() {
    if false { Kind n = One; Holder h = {k = One}; }
    Kind s = One;
    match s { One {} Two(n) { Kind t = Two(1); Holder h = {k = One}; } };
}
Kind fixed() => if (false) One else Two(2);
"""
    first = "void first() { pick<0>(); make<0>(); }\n"
    second = "void second() { pick<1>(); make<1>(); }\n"
    occurrences = {name: [match.start() for match in re.finditer(rf"\b{name}\b", base)] for name in ("One", "Two", "k")}
    program = {"name": "discarded arms", "arguments": ["--no-std", path.name]}
    path.write_text(base, encoding="utf-8")
    with server(compiler, root, [program], capabilities=MARKDOWN) as client:
        for version, calls in enumerate(("", first, second, first + second, second + first), 1):
            code = base + calls
            if version == 1:
                client.open(path, code)
            else:
                client.edit(path, version, code)
            issues = client.diagnostics(path, version)
            check(all(issue["severity"] != 1 for issue in issues), repr(issues))
            tokens = token_map(client, path.as_uri(), code)
            for name, offsets in occurrences.items():
                spans = [span(code, offset, name) for offset in offsets]
                target = {"uri": path.as_uri(), "range": spans[0]}
                marker = "(field) Kind Holder:k" if name == "k" else f"(variant) Kind:{name}"
                for offset, occurrence in zip(offsets[1:], spans[1:]):
                    pos = point(code, offset)
                    check(tokens.get((pos["line"], pos["character"])) ==
                          Token(name, "property" if name == "k" else "enumMember", False), f"{version}: {name} {pos}")
                    check(definition(client, path.as_uri(), code, offset) == target, f"{version}: {name} {pos}")
                    answer = client.request("textDocument/hover", **at(path, code, offset))
                    check(answer and answer["range"] == occurrence and marker in hover_text(answer), repr(answer))
                refs = client.request("textDocument/references", **at(path, code, offsets[1]), context={"includeDeclaration": True})
                check(refs == [{"uri": path.as_uri(), "range": location} for location in spans], repr(refs))
                highlights = client.request("textDocument/documentHighlight", **at(path, code, offsets[-1]))
                check([item["range"] for item in highlights] == spans, repr(highlights))


def pending_branch_variant_contexts(compiler: Path, root: Path) -> None:
    path = root / "pending_variants.aoo"
    prelude = """enum Kind { One, Two(i32) }
enum Choice { Yes(u8), No }
void take(Kind value) {}
void takeCount(u8 value) {}
Kind mk() => One;
"""
    body = "take(One); Kind! item = One; item = Two(2); bool same = item == One;"
    base = prelude + f"""void statementMatch<u8 N>() {{ match N {{ 0 {{}} else {{ {body} }} }}; }}
void statementIf<u8 N>() {{ if N == 0 {{}} else {{ {body} }} }}
void valueMatch<u8 N>() {{
    auto x = match N {{ 0 => mk(); else {{ {body} break mk(); }} }};
    Kind y = match N {{ 0 => mk(); else => if (N == 1) One else Two(2); }};
}}
void valueIf<u8 N>() {{
    auto x = if (N == 0) mk() else if (N == 1) {{ {body} break mk(); }} else mk();
    Kind y = if (N == 0) mk() else if (N == 1) One else Two(2);
}}
void payload<Choice C>() {{ match C {{ Yes(n) {{ {body} takeCount(n); }} No {{}} }}; }}
"""
    first = "void first() { statementMatch<0>(); statementIf<0>(); valueMatch<0>(); valueIf<0>(); payload<No>(); }\n"
    second = "void second() { statementMatch<1>(); statementIf<1>(); valueMatch<1>(); valueIf<1>(); payload<Yes(7)>(); }\n"
    variants = {name: [match.start() for match in re.finditer(rf"\b{name}\b", base)] for name in ("One", "Two")}
    program = {"name": "pending branch references", "arguments": ["--no-std", path.name]}
    path.write_text(base, encoding="utf-8")
    with server(compiler, root, [program], capabilities=MARKDOWN) as client:
        for version, calls in enumerate(("", first, second, first + second), 1):
            code = base + calls
            if version == 1:
                client.open(path, code)
            else:
                client.edit(path, version, code)
            issues = client.diagnostics(path, version)
            check(not any(issue["severity"] == 1 for issue in issues), repr(issues))
            tokens = token_map(client, path.as_uri(), code)
            for name, offsets in variants.items():
                expected = [span(code, offset, name) for offset in offsets]
                target = {"uri": path.as_uri(), "range": expected[0]}
                for offset, occurrence in zip(offsets[1:], expected[1:]):
                    pos = point(code, offset)
                    check(tokens.get((pos["line"], pos["character"])) == Token(name, "enumMember", False), f"{version} {name} {pos}")
                    check(definition(client, path.as_uri(), code, offset) == target, f"{version} {name} {pos}")
                    response = client.request("textDocument/hover", **at(path, code, offset))
                    check(response and response["range"] == occurrence and f"(variant) Kind:{name}" in hover_text(response), repr(response))
                refs = client.request("textDocument/references", **at(path, code, offsets[-1]), context={"includeDeclaration": True})
                check(refs == [{"uri": path.as_uri(), "range": location} for location in expected], repr(refs))
                highlights = client.request("textDocument/documentHighlight", **at(path, code, offsets[-1]))
                check([item["range"] for item in highlights] == expected, repr(highlights))
            use = code.index("takeCount(n)") + len("takeCount(")
            binding = code.index("Yes(n)") + len("Yes(")
            check(definition(client, path.as_uri(), code, use) == {"uri": path.as_uri(), "range": span(code, binding, "n")},
                  "discarded arm lost the payload binding")


def colliding_patterns(compiler: Path, root: Path) -> None:
    path = root / "match.aoo"
    imported = root / "library.aoo"
    lib = """module library;
export trait RemoteTrait { void ping(self); }
export type RemoteType {}
export i32 RemoteFunction() => 1;
"""
    code = """import library:{RemoteTrait, RemoteType, RemoteFunction};
trait LocalTrait { void ping(self); }
type LocalType {}
i32 LocalFunction() => 1;
enum J { Null, LocalTrait(i32), LocalType(i32), LocalFunction(i32),
         RemoteTrait(i32), RemoteType(i32), RemoteFunction(i32) }
enum R { Success(i32), else: LocalTrait(i32), RemoteType }
J make() => J:Null;
i32 read(J v) => match v {
    Null => 0;
    LocalTrait(n) | RemoteTrait(n) => n;
    LocalType(n) | RemoteFunction(n) => n;
    LocalFunction(n) | RemoteType(n) => n;
};
i32 generic<type T>(T t) => match make() {
    Null => 0;
    LocalTrait(n) | LocalType(n) | LocalFunction(n) => n;
    RemoteTrait(n) | RemoteType(n) | RemoteFunction(n) => n;
};
i32 recover<type T>(~R v) {
    i32 value = v else match { LocalTrait(n) => n; RemoteType => 0; };
    return value;
}
i32 path(J v) => match v { J:LocalTrait(n) => n; else => 0; };
i32 unknown<type T>(T t) => match t { LocalTrait(n) | RemoteFunction(n) => n; else => 0; };
i32 LIMIT = 7;
i32 bound(i32 value) => match value { LIMIT => 1; else => 0; };
enum Handled { Done(i32), Empty }
i32 handle(Handled value) {
    for auto v in Handled:enum:variants {
        if v:name == "Done" { match value { (v)(p) { return p; } else {} }; }
    }
    return 0;
}
"""
    for file, body in ((path, code), (imported, lib)):
        file.write_text(body, encoding="utf-8")
    program = {"name": "colliding patterns", "arguments": ["--no-std", path.name, imported.name]}
    with server(compiler, root, [program], capabilities=MARKDOWN) as client:
        client.open(path, code)
        issues = client.diagnostics(path)
        check(all(d["code"] == "flow.unreachable" and d["severity"] == 2 for d in issues), repr(issues))
        tokens = token_map(client, path.as_uri(), code)

        def visits(method: str, file: Path, body: str, offset: int) -> list[Message]:
            return client.request(f"textDocument/{method}", **at(file, body, offset), context={"includeDeclaration": True})

        for name in ("LocalTrait", "LocalType", "LocalFunction", "RemoteTrait", "RemoteType", "RemoteFunction"):
            declare = code.index(f"{name}(i32)")
            locations = [span(code, declare, name)]
            cases = [
                (code.index(f"{name}(n)", code.index("i32 read")), declare, "J"),
                (code.index(f"{name}(n)", code.index("i32 generic")), declare, "J"),
            ]
            if name == "LocalTrait":
                cases.append((code.index("LocalTrait(n)", code.index("i32 recover")), code.index("LocalTrait(i32)", code.index("enum R")), "R"))
                cases.append((code.index("J:LocalTrait(n)") + len("J:"), declare, "J"))
            if name == "RemoteType":
                cases.append((code.index("RemoteType =>"), code.index("RemoteType }"), "R"))
            for offset, target, owner in cases:
                pos = point(code, offset)
                check(tokens.get((pos["line"], pos["character"])) == Token(name, "enumMember", False), f"{name} {pos}")
                expected = {"uri": path.as_uri(), "range": span(code, target, name)}
                check(definition(client, path.as_uri(), code, offset) == expected, f"{name} {pos}")
                answer = client.request("textDocument/hover", **at(path, code, offset))
                check(answer and f"(variant) {owner}:{name}" in hover_text(answer), repr(answer))
                if target == declare:
                    locations.append(span(code, offset, name))
            expected_locations = [{"uri": path.as_uri(), "range": location} for location in locations]
            refs = visits("references", path, code, declare)
            check(refs == expected_locations, f"{name} variant references: {refs}")
            for offset in (declare, cases[0][0]):
                highlights = visits("documentHighlight", path, code, offset)
                check([item["range"] for item in highlights] == locations, f"{name} variant highlights: {highlights}")
            external = name.startswith("Remote")
            offset = (lib if external else code).index(name)
            site = code.index(name)
            if not external:
                site = offset
            refs = visits("references", path, code, site)
            other = imported if external else path
            other_code = lib if external else code
            expected_refs = [{"uri": other.as_uri(), "range": span(other_code, offset, name)}]
            if external:
                expected_refs.append({"uri": path.as_uri(), "range": span(code, site, name)})
            check(len(refs) == len(expected_refs) and all(ref in refs for ref in expected_refs), f"{name} lexical references: {refs}")
            highlights = visits("documentHighlight", path, code, site)
            check([item["range"] for item in highlights] == [span(code, site, name)], f"{name} lexical highlights: {highlights}")

        for name in ("LocalTrait", "RemoteFunction"):
            offset = code.index(f"{name}(n)", code.index("i32 unknown"))
            pos = point(code, offset)
            check((pos["line"], pos["character"]) not in tokens, repr(pos))
            check(definition(client, path.as_uri(), code, offset) is None, repr(pos))
            check(client.request("textDocument/hover", **at(path, code, offset)) is None, repr(pos))
            check(not visits("documentHighlight", path, code, offset), repr(pos))

        null = code.index("Null =>", code.index("i32 generic"))
        check(definition(client, path.as_uri(), code, null) == {
            "uri": path.as_uri(), "range": span(code, code.index("Null,"), "Null"),
        }, "definition-only match over a call")
        limit = code.index("LIMIT =>")
        check(definition(client, path.as_uri(), code, limit) == {
            "uri": path.as_uri(), "range": span(code, code.index("LIMIT ="), "LIMIT"),
        }, "integer pattern constant")
        handle = code.index("(v)(p)") + 1
        check(definition(client, path.as_uri(), code, handle) == {
            "uri": path.as_uri(), "range": span(code, code.index("v in Handled"), "v"),
        }, "pattern handle lost its binding")

        bad = code + """J conflicting() { return LocalFunction(1); }
i32 misspelled(J v) => match v { Missing(n) => n; else => 0; };
i32 wrongKnown(J v) => match v { LIMIT => 0; else => 1; };
i32 Success() => 1;
R makeResult() => R:Success(1);
i32 wrongFailure() {
    i32 value = makeResult() else match { Success(n) => n; else => 0; };
    return value;
}
"""
        client.edit(path, 2, bad)
        issues = client.diagnostics(path, 2)
        codes = {d["code"] for d in issues}
        check({"type.ambiguous-variant", "type.variant-pattern", "type.failure-pattern"} <= codes, repr(issues))
        check(definition(client, path.as_uri(), bad, bad.index("return LocalFunction") + len("return ")) == {
            "uri": path.as_uri(), "range": span(code, code.index("LocalFunction()"), "LocalFunction"),
        }, "conflicting construction lost the lexical target")
        check(definition(client, path.as_uri(), bad, bad.index("Missing(n)")) is None, "misspelling acquired a target")
        check(definition(client, path.as_uri(), bad, bad.index("LIMIT =>", bad.index("wrongKnown"))) == {
            "uri": path.as_uri(), "range": span(code, code.index("LIMIT ="), "LIMIT"),
        }, "known enum pattern lost existing target")
        invalid = bad.index("Success(n)")
        check(definition(client, path.as_uri(), bad, invalid) is None, "unrecorded failure pattern displayed the function")


def staged_pattern_names(compiler: Path, root: Path) -> None:
    path = root / "staged.aoo"
    log = root / "staged.log"
    code = """trait Integer { void call(self); }
enum Kind { Integer(i32), None }
i32 read(Kind value) => match value { Integer(n) => n; None => 0; };
enum Tagged { T(i32), None }
i32 generic<type T>(Tagged value) => match value { T(n) => n; None => 0; };
"""
    path.write_text(code, encoding="utf-8")
    program = {"name": "staged patterns", "arguments": ["--no-std", path.name]}
    pattern = code.index("Integer(n)")
    variant = code.index("Integer(i32)")
    trait = code.index("Integer {")
    normal = code.index("match value") + len("match ")
    parameter = code.index("T>")
    requests = (
        ("normal", "definition", normal),
        ("jump", "definition", pattern),
        ("variant", "documentHighlight", pattern),
        ("trait", "documentHighlight", trait),
        ("parameter", "documentHighlight", parameter),
    )
    with server(compiler, root, [program], log=log) as client:
        client.open(path, code)
        for key, method, offset in requests:
            client.send(f"textDocument/{method}", at(path, code, offset), key)
        responses = {}
        while len(responses) < len(requests):
            packet = client.receive()
            if "id" in packet:
                responses[packet["id"]] = packet["result"]
            else:
                client.pending.append(packet["params"])
        issues = client.diagnostics(path)
        check(not issues, repr(issues))
        check(responses["jump"] == {"uri": path.as_uri(), "range": span(code, variant, "Integer")}, repr(responses))
        for key, offsets in (("trait", [trait]), ("variant", [variant, pattern])):
            check([item["range"] for item in responses[key]] == [span(code, offset, "Integer") for offset in offsets],
                  repr(responses))
        check([item["range"] for item in responses["parameter"]] == [span(code, parameter, "T")], repr(responses))
        for key, method, offset in requests:
            check(responses[key] == client.request(f"textDocument/{method}", **at(path, code, offset)), repr(responses))
    stages = log.read_text("utf-8")
    for key, stage in (("normal", "names"), ("jump", "types"), ("variant", "types"), ("trait", "types"), ("parameter", "types")):
        check(f'Delivered id="{key}" stage={stage}' in stages, stages)


def unopened_pattern_references(compiler: Path, root: Path) -> None:
    api, user = root / "api.aoo", root / "user.aoo"
    declarations = """module api;
export trait Integer { void call(self); }
export enum Kind { Integer(i32), None }
"""
    usage = """import api:{Integer, Kind};
Kind make() => Kind:None;
i32 read<type T>() => match make() { Integer(n) => n; None => 0; };
i32 unknown<type T>(T v) => match v { Integer(n) => n; else => 0; };
"""
    api.write_text(declarations, encoding="utf-8")
    user.write_text(usage, encoding="utf-8")
    program = {"name": "pattern references", "arguments": ["--no-std", api.name, user.name]}
    with server(compiler, root, [program]) as client:
        client.open(api, declarations)
        issues = client.diagnostics(api)
        check(not issues, repr(issues))
        for site, use in (("Integer {", "Integer,"), ("Integer(i32)", "Integer(n)")):
            offset = declarations.index(site)
            refs = client.request("textDocument/references", **at(api, declarations, offset), context={"includeDeclaration": True})
            expected = [{"uri": api.as_uri(), "range": span(declarations, offset, "Integer")},
                        {"uri": user.as_uri(), "range": span(usage, usage.index(use), "Integer")}]
            check(len(refs) == len(expected) and all(item in refs for item in expected), f"{site}: {refs}")