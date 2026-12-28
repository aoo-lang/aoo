from __future__ import annotations

from pathlib import Path

from lsp_checks.client import Message, server
from test_frontend import check

from .inlays import hints, marked_hints
from .support import MARKDOWN, hover


def visible_inlay_type_names(compiler: Path, root: Path) -> None:
    """Check that displayed conversion types follow lookup at the hint position."""
    files = {
        "left.aoo": """module hint_shapes:left;
export type Node { public u32 rank; }
export type Plain { public u32 count; }
export void acceptLeft(Node*? value) {}
""",
        "right.aoo": """module hint_shapes:right;
export type Node { public bool active; }
""",
        "wrapper.aoo": """module hint_shapes:wrap;
export type Box<type A, type B> { public A* left; public B* right; }
""",
        "facade.aoo": """module hint_facade;
export hint_shapes:right:Node as Foreign;
""",
        "peer.aoo": """module hint_room;
public type Node { public u32 number; }
public type Unlisted { public u64 serial; }
""",
        "hidden.aoo": """module hint_hidden:models;
export type Ghost { public u32 serial; }
export type Envelope { public Ghost*? held; }
Ghost! stored = {serial = 1};
export Ghost!* ghostPointer() => &stored!;
export void acceptGhost(Ghost*? value) {}
""",
    }
    for name, source in files.items():
        (root / name).write_text(source, encoding="utf-8", newline="\n")

    marked = """module hint_room;
import hint_shapes:left:{Node as Verbose, Plain, acceptLeft};
import module hint_shapes as Package;
import module hint_shapes:wrap as w;
import module hint_facade as G;
import hint_hidden:models:{Envelope, ghostPointer, acceptGhost};
private type Node { public u64 number; }
type L = Verbose;
type Compact = w:Box<L, module:Node>;
type Same<type T> = w:Box<T, T>;
type Store { public module:Node*? payload; }
Plain*? direct(Plain!* p) => p{| as Plain*?|};
L* aliasChoice(Verbose!* p) => p{| as L*|};
Node*? privateName(Node!* p) => p{| as Node*?|};
module:Node*? sameModule(module:Node!* p) => p{| as module:Node*?|};
module:Unlisted*? localBinding(module:Unlisted!* p, u32 Unlisted) => p{| as module:Unlisted*?|};
Unlisted*? typeParameter<type Unlisted>(Unlisted!* p) => p{| as Unlisted*?|};
G:Foreign*? moduleAlias(Package:right:Node!* p) => p{| as G:Foreign*?|};
w:Box<Node, w:Box<module:Node, G:Foreign>>*? nested(Package:wrap:Box<Node, Package:wrap:Box<module:Node, Package:right:Node>>!* p) => p{| as w:Box<Node, w:Box<module:Node, G:Foreign>>*?|};
Compact*? instantiatedAlias(w:Box<Verbose, module:Node>!* p) => p{| as Compact*?|};
Same<L>*? parameterizedAlias(w:Box<Verbose, L>!* p) => p{| as Same<L>*?|};
void acceptPlain(Plain*? value) {}
void blockAlias(Plain!* p) { { type X = Plain; X*? q = p{| as X*?|}; acceptPlain(q); } Plain*? r = p{| as Plain*?|}; acceptPlain(r); }
Store shorthand(module:Node!* payload) => {payload{| = payload as module:Node*?|}};
module:Node*? branch(bool pick, module:Node!* a, module:Node!* b) => if (pick) a{| as module:Node*?|} else b{| as module:Node*?|};
void callLeft(Verbose!* p) { L*? ready = p{| as L*?|}; acceptLeft(ready); }
"""
    fallback = "Envelope fallback() => {held = ghostPointer(){| as hint_hidden:models:Ghost*?|}};"
    path = root / "hint_names.aoo"
    code, expected = marked_hints(marked + fallback)
    path.write_text(code, encoding="utf-8", newline="\n")
    program: Message = {"name": "short inlay type names", "arguments": [path.name, *files, "--no-std"]}
    with server(compiler, root, [program], capabilities=MARKDOWN, stdio=True) as client:
        client.open(path, code)
        check(not (issues := client.diagnostics(path)), repr(issues))
        shown = hints(client, path, code)
        check(shown == expected, f"missing: {[x for x in expected if x not in shown]}\nextra: {[x for x in shown if x not in expected]}")

        hover(client, path.as_uri(), code, code.index("acceptLeft(ready)"), "acceptLeft", "hint_shapes:left:acceptLeft(Node*? value)")
        hover(client, path.as_uri(), code, code.index("acceptGhost"), "acceptGhost", "hint_hidden:models:acceptGhost(Ghost*? value)")

        inserted = marked.replace("{|", "").replace("|}", "")
        source, pending = marked_hints(inserted + fallback)
        client.edit(path, 2, source)
        check(not (issues := client.diagnostics(path, 2)), f"writing the shortened hints introduced diagnostics: {issues!r}")
        check(hints(client, path, source) == pending, "a written hint survived or the fallback was lost")

        accessible = inserted.replace("module hint_room;\n", "module hint_room;\nimport module hint_hidden:models as H;\n")
        reachable = fallback.replace("hint_hidden:models:Ghost", "H:Ghost")
        source, pending = marked_hints(accessible + reachable)
        client.edit(path, 3, source)
        check(not (issues := client.diagnostics(path, 3)), repr(issues))
        check(hints(client, path, source) == pending, "adding the module import did not shorten the fallback")
        hover(client, path.as_uri(), source, source.index("acceptGhost"), "acceptGhost", "hint_hidden:models:acceptGhost(Ghost*? value)")

        explicit = accessible + reachable.replace("{|", "").replace("|}", "")
        client.edit(path, 4, explicit)
        check(not (issues := client.diagnostics(path, 4)), repr(issues))
        check(not hints(client, path, explicit), "a hint survived writing the newly accessible module path")