"""Compare the editor's memory layout with a native program."""

from pathlib import Path

from lsp_checks.client import Message, server
from lsp_checks.project_queries import at
from test_backend import compile_ok, invoke
from test_frontend import check


FIXTURE = Path(__file__).resolve().parents[1] / "fixtures/memory_layout.aoo"


def memory_layout(compiler: Path, root: Path) -> None:
    path = root / "layout.aoo"
    source = FIXTURE.read_text(encoding="utf-8")
    path.write_text(source, encoding="utf-8")
    image = root / "layout.exe"
    compile_ok(compiler, root, path, "-o", image)
    native = invoke(image, cwd=root)
    check(native.returncode == 0 and not native.stderr, repr(native))
    totals: dict[str, tuple[int, int]] = {}
    fields: dict[str, list[tuple[int, int]]] = {}
    observations: dict[str, list[int]] = {}
    for line in native.stdout.decode().splitlines():
        name, *numbers = line.split()
        values = [int(value) for value in numbers]
        if name.endswith(".fields"):
            fields.setdefault(name.removesuffix(".fields"), []).append((values[1], values[2]))
        elif "." in name:
            observations[name] = values
        else:
            totals[name] = (values[0], values[1])

    with server(compiler, root, [{"name": "layout", "arguments": [path.name]}]) as client:
        client.open(path, source)
        check(not [d for d in client.diagnostics(path) if d["severity"] == 1], "invalid layout fixture")

        def layout(word: str, text: str = source, **extra: object) -> Message:
            return client.request("aoo/memoryLayout", **at(path, text, word), **extra)

        def parts(reply: Message) -> list[tuple[str, int, int]]:
            return [(row["name"], int(row["offset"]), int(row["size"])) for row in reply["rows"] if row["kind"] != "padding"]

        bindings = {"Packed": "Packed =", "Slice": "Slice =", "Callback": "Callback =", "Object": "Object =",
                    "Captures": "Captures =", "Stream": "Stream =", "Batch": "Batch =", "Zero": "Zero =",
                    "ClosedRange": "ClosedRange =", "Buffer": "Buffer =", "Value": "Value ="}
        layouts: dict[str, Message] = {}
        for name, (size, alignment) in totals.items():
            reply = layout(bindings.get(name, name))
            check(reply["status"] == "ready" and (int(reply["size"]), reply["alignment"]) == (size, alignment), repr(reply))
            check(reply["target"] == "x86_64-windows-msvc", repr(reply))
            if name in fields:
                check([(offset, size) for _, offset, size in parts(reply)] == fields[name], repr(reply))
            layouts[name] = reply

        packet = layout("Packet", expanded=["1"])
        by_name = {name: offset for name, offset, _ in parts(packet)}
        check([by_name[name] for name in ("head", "value", "tail")] == observations["Packet.addresses"], repr(packet))
        check(packet["padding"] == "20", repr(packet))
        check(int(layouts["Batch"]["rows"][0]["size"]) == observations["Batch.stride"][0], repr(layouts["Batch"]))
        check("2 elements" in layouts["Batch"]["rows"][0]["note"], repr(layouts["Batch"]))
        check(parts(layouts["Reply"]) == [("Tag", 0, 1), ("Payload storage", 8, 16), ("Empty", 8, 0), ("Data", 8, 16)],
              repr(layouts["Reply"]))
        check([row["note"] for row in layouts["Reply"]["rows"] if row["kind"] == "variant"] == ["Tag 1", "Tag 5"],
              repr(layouts["Reply"]))
        check(parts(layouts["Overlay"]) == [("Payload storage", 0, 8), ("Byte", 0, 1), ("Wide", 0, 8)], repr(layouts["Overlay"]))
        check(parts(layouts["Slice"]) == [("Data", 0, 8), ("Length", 8, 8)], repr(layouts["Slice"]))
        check(parts(layouts["Callback"]) == [("Code pointer", 0, 8), ("Data block pointer", 8, 8)], repr(layouts["Callback"]))
        check(parts(layouts["Object"]) == [("Data pointer", 0, 8), ("Dispatch table pointer", 8, 8)], repr(layouts["Object"]))
        check(parts(layouts["Captures"]) == [("Code pointer", 0, 8), ("Capture 1", 8, 1), ("Capture 2", 16, 8)],
              repr(layouts["Captures"]))
        check("heap" in layouts["Stream"]["rows"][0]["note"], repr(layouts["Stream"]))

        missing = layout("Unused")
        check(missing["status"] == "unavailable" and "no concrete instances" in missing["message"], repr(missing))
        single = layout("Single")
        check(single["status"] == "ready" and single["instance"] == "Single<u32>", repr(single))
        multiple = layout("Several")
        check(multiple["status"] == "choose" and multiple["instances"] == ["Several<u64>", "Several<u8>"], repr(multiple))
        chosen = layout("Several", subject=multiple["subject"], instance="Several<u8>")
        check(chosen["status"] == "ready" and chosen["size"] == "1", repr(chosen))
        hover = client.request("textDocument/hover", **at(path, source, "Packet"))
        check("Size: 32 bytes. Alignment: 8 bytes." in hover["contents"]["value"], repr(hover))
        generic_hover = client.request("textDocument/hover", **at(path, source, "Several"))
        check("Alignment:" not in generic_hover["contents"]["value"], repr(generic_hover))

        broken = source.replace("u64 value", "Missing value")
        client.edit(path, 2, broken)
        client.diagnostics(path, 2)
        waiting = layout("Packet", broken, subject=packet["subject"])
        check(waiting["status"] == "unavailable", repr(waiting))
        fixed = source.replace("u64 value", "u32 value")
        client.edit(path, 3, fixed)
        client.diagnostics(path, 3)
        updated = layout("Packet", fixed, subject=packet["subject"])
        check(updated["status"] == "ready" and updated["size"] == "16", repr(updated))
        removed = "type Replacement { u8 value; }"
        client.edit(path, 4, removed)
        client.diagnostics(path, 4)
        check(layout("Replacement", removed, subject=packet["subject"])["status"] == "missing", "removed type")


def unavailable_layouts(compiler: Path, root: Path) -> None:
    path = root / "invalid.aoo"
    source = "type Hole {...}\ntype Recursive { Recursive member; }\ntype Huge = u64[1152921504606846976];"
    path.write_text(source, encoding="utf-8")
    with server(compiler, root, [{"name": "invalid", "arguments": [path.name, "--no-std"]}]) as client:
        client.open(path, source)
        client.diagnostics(path)
        for name, reason in (("Hole", "hole"), ("Recursive", "recursive"), ("Huge", "maximum")):
            reply = client.request("aoo/memoryLayout", **at(path, source, name))
            check(reply["status"] == "unavailable" and reason in reply["message"] and "size" not in reply, repr(reply))


def same_spelled_layout_instances(compiler: Path, root: Path) -> None:
    box, left, right = (root / name for name in ("box.aoo", "left.aoo", "right.aoo"))
    sources = {
        box: "module boxes; export type Box<type T> { T value; }",
        left: "module samples; import boxes:Box; type Item { u8 value; } type Left = Box<Item>;",
        right: "module samples; import boxes:Box; type Item { u64 value; } type Right = Box<Item>;",
    }
    for path, source in sources.items():
        path.write_text(source, encoding="utf-8")
    with server(compiler, root, [{"name": "layouts", "arguments": [*map(str, sources), "--no-std"]}]) as client:
        client.open(box, sources[box])
        client.diagnostics(box)
        position = at(box, sources[box], "Box")
        first = client.request("aoo/memoryLayout", **position)
        expected = {f"boxes:Box<samples:Item> [{name}]": size for name, size in (("left.aoo", "1"), ("right.aoo", "8"))}
        check(first["status"] == "choose" and set(first["instances"]) == set(expected), repr(first))
        for instance, size in expected.items():
            layout = client.request("aoo/memoryLayout", **position, subject=first["subject"], instance=instance)
            check(layout["status"] == "ready" and layout["size"] == size, repr(layout))