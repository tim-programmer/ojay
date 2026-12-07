#!/usr/bin/env python3
"""Tests of ojay-lsp, the language server: a client speaking the Language
Server Protocol to it over stdio, on the program in tests/lsp/project.

    tests/lsp/test_lsp.py <path to ojay-lsp>

Prints one line per failed check and exits 1 if any failed.
"""
import json
import os
import subprocess
import sys
import threading
import queue

HERE = os.path.dirname(os.path.abspath(__file__))
PROJECT = os.path.join(HERE, "project")
MAIN = os.path.join(PROJECT, "main.jai")
PART = os.path.join(PROJECT, "part.jai")
SHAPES = os.path.join(PROJECT, "modules", "Shapes", "module.jai")
EXTRAS = os.path.join(PROJECT, "extras.jai")


def uri(path):
    return "file://" + path


class Client:
    def __init__(self, server, args=(), utf8=False, init_options=None):
        self.proc = subprocess.Popen([server, *args], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=None if os.environ.get("OJAY_LSP_STDERR") else subprocess.DEVNULL)
        self.messages = queue.Queue()
        self.pending = []
        self.versions = {}
        self.next_id = 1
        threading.Thread(target=self._reader, daemon=True).start()
        caps = {"general": {"positionEncodings": ["utf-8", "utf-16"]}} if utf8 else {}
        params = {"processId": os.getpid(), "rootUri": uri(PROJECT), "capabilities": caps}
        if init_options is not None:
            params["initializationOptions"] = init_options
        self.init_result = self.request("initialize", params)
        self.notify("initialized", {})

    def _reader(self):
        out = self.proc.stdout
        while True:
            headers = {}
            while True:
                line = out.readline()
                if not line:
                    self.messages.put(None)
                    return
                line = line.decode().strip()
                if not line:
                    break
                k, v = line.split(":", 1)
                headers[k.lower()] = v.strip()
            body = out.read(int(headers["content-length"]))
            self.messages.put(json.loads(body))

    def send(self, msg):
        data = json.dumps(msg).encode()
        self.proc.stdin.write(b"Content-Length: %d\r\n\r\n" % len(data) + data)
        self.proc.stdin.flush()

    def notify(self, method, params):
        self.send({"jsonrpc": "2.0", "method": method, "params": params})

    def request(self, method, params):
        rid = self.next_id
        self.next_id += 1
        self.send({"jsonrpc": "2.0", "id": rid, "method": method, "params": params})
        while True:
            msg = self.messages.get(timeout=30)
            if msg is None:
                raise RuntimeError("the server exited")
            if msg.get("id") == rid:
                return msg.get("result", msg.get("error"))
            self.pending.append(msg)

    def wait_diagnostics(self, path, timeout=30):
        """The diagnostics published for path's latest text (the version last sent)."""
        want = self.versions.get(path)

        def wanted(msg):
            return (msg.get("method") == "textDocument/publishDiagnostics" and msg["params"]["uri"] == uri(path)
                    and (want is None or msg["params"].get("version") == want))
        for i, msg in enumerate(self.pending):
            if wanted(msg):
                del self.pending[i]
                return msg["params"]["diagnostics"]
        while True:
            msg = self.messages.get(timeout=timeout)
            if msg is None:
                raise RuntimeError("the server exited")
            if wanted(msg):
                return msg["params"]["diagnostics"]
            self.pending.append(msg)

    def open(self, path, text=None):
        if text is None:
            with open(path) as f:
                text = f.read()
        self.versions[path] = 1
        self.notify("textDocument/didOpen",
                    {"textDocument": {"uri": uri(path), "languageId": "jai", "version": 1, "text": text}})

    def change(self, path, text, version=None):
        version = version if version is not None else self.versions.get(path, 1) + 1
        self.versions[path] = version
        self.notify("textDocument/didChange", {"textDocument": {"uri": uri(path), "version": version},
                                               "contentChanges": [{"text": text}]})

    def at(self, method, path, line, character):
        return self.request(method, {"textDocument": {"uri": uri(path)},
                                     "position": {"line": line, "character": character}})

    def close(self):
        self.request("shutdown", None)
        self.notify("exit", None)
        return self.proc.wait(timeout=10)


failures = []


def check(cond, what):
    if not cond:
        failures.append(what)
        print("FAIL lsp: " + what, flush=True)


def position(path, needle, offset=0, occurrence=0):
    """The (line, character) of the occurrence-th `needle` in the file, plus offset."""
    with open(path) as f:
        lines = f.read().split("\n")
    seen = 0
    for i, l in enumerate(lines):
        start = 0
        while (c := l.find(needle, start)) >= 0:
            if seen == occurrence:
                return i, c + offset
            seen += 1
            start = c + 1
    raise KeyError(needle)


def hover_text(result):
    return result["contents"]["value"] if result else ""


def main():
    server = sys.argv[1]

    # ---- diagnostics, hover, definition and symbols on a correct program
    c = Client(server)
    check(c.init_result["capabilities"].get("hoverProvider") is True, "initialize: hover capability")
    check(c.init_result["serverInfo"]["name"] == "ojay-lsp", "initialize: server name")
    c.open(MAIN)
    check(c.wait_diagnostics(MAIN) == [], "a correct program has no diagnostics")

    h = hover_text(c.at("textDocument/hover", MAIN, *position(MAIN, "add(p.x", 1)))
    check("add :: (a: s64, b: s64) -> s64" in h, f"hover on a procedure call: {h!r}")
    h = hover_text(c.at("textDocument/hover", MAIN, *position(MAIN, "total :=", 1)))
    check("total: s64" in h, f"hover on a local's declaration: {h!r}")
    h = hover_text(c.at("textDocument/hover", MAIN, *position(MAIN, "LIMIT);", 0)))
    check("LIMIT :: 10" in h, f"hover on a constant: {h!r}")
    h = hover_text(c.at("textDocument/hover", MAIN, *position(MAIN, "p.x = 3", 2)))
    check("x: s64" in h and "Point" in h, f"hover on a struct member: {h!r}")
    h = hover_text(c.at("textDocument/hover", MAIN, *position(MAIN, "Color.GREEN", 7)))
    check("Color.GREEN :: 1" in h, f"hover on an enum member: {h!r}")
    h = hover_text(c.at("textDocument/hover", MAIN, *position(MAIN, "print(", 1)))
    check("print :: (format: string" in h and "built in" in h, f"hover on a procedure from Basic: {h!r}")

    d = c.at("textDocument/definition", MAIN, *position(MAIN, "add(p.x", 0))
    check(d and d["uri"] == uri(MAIN) and d["range"]["start"]["line"] == position(MAIN, "add ::")[0],
          f"definition of a procedure: {d!r}")
    d = c.at("textDocument/definition", MAIN, *position(MAIN, "p: Point", 4))
    check(d and d["uri"] == uri(SHAPES) and d["range"]["start"] == {"line": 0, "character": 0},
          f"definition of a type in a module: {d!r}")
    d = c.at("textDocument/definition", MAIN, *position(MAIN, "p.x = 3", 2))
    check(d and d["uri"] == uri(SHAPES) and d["range"]["start"] == {"line": 1, "character": 4},
          f"definition of a struct member: {d!r}")
    d = c.at("textDocument/definition", MAIN, *position(MAIN, "helper();", 0))
    check(d and d["uri"] == uri(PART), f"definition in a #loaded file: {d!r}")
    d = c.at("textDocument/definition", MAIN, *position(MAIN, "Color.GREEN", 6))
    check(d and d["range"]["start"]["line"] == position(MAIN, "Color ::")[0] and
          d["range"]["start"]["character"] == position(MAIN, "GREEN;")[1], f"definition of an enum member: {d!r}")

    syms = c.request("textDocument/documentSymbol", {"textDocument": {"uri": uri(MAIN)}})
    names = [s["name"] for s in syms]
    check(names == ["Color", "LIMIT", "counter", "add", "main"], f"document symbols: {names!r}")
    color = next((s for s in syms if s["name"] == "Color"), None)
    check(color and color["kind"] == 10 and [m["name"] for m in color["children"]] == ["RED", "GREEN", "BLUE"],
          f"an enum's symbol and members: {color!r}")
    c.open(SHAPES)
    syms = c.request("textDocument/documentSymbol", {"textDocument": {"uri": uri(SHAPES)}})
    point = next((s for s in syms if s["name"] == "Point"), None)
    check(point and point["kind"] == 23 and [m["name"] for m in point["children"]] == ["x", "y"],
          f"a struct's symbol and members (in a module): {syms!r}")

    # ---- unsaved changes: an error appears, then goes away
    with open(MAIN) as f:
        text = f.read()
    broken = text.replace("total := add(p.x, LIMIT);", "total := add(p.x, \"ten\");")
    c.change(MAIN, broken)
    diags = c.wait_diagnostics(MAIN)
    check(len(diags) == 1 and diags[0]["severity"] == 1 and "string" in diags[0]["message"],
          f"an error in an unsaved buffer: {diags!r}")
    if diags:
        line = next(i for i, l in enumerate(broken.split("\n")) if '"ten"' in l)
        ch = broken.split("\n")[line].index('"ten"')
        check(diags[0]["range"]["start"] == {"line": line, "character": ch}, f"the error's position: {diags[0]!r}")
    c.change(MAIN, text, 3)
    check(c.wait_diagnostics(MAIN) == [], "the error goes away once fixed")

    # ---- several errors at once (error recovery); uses of what failed make no errors of their own
    several = text.replace("total := add(p.x, LIMIT);", "total := add(p.x, \"ten\");\n    more := total * 2;\n"
                                                         "    bad: int = \"x\";\n    print(\"% %\", bad, more);")
    several = several.replace("return a + b;", "return a + missing_name;")
    c.change(MAIN, several)
    diags = c.wait_diagnostics(MAIN)
    msgs = sorted(d["message"] for d in diags)
    check(len(diags) == 3 and any("missing_name" in m for m in msgs) and
          sum("string" in m for m in msgs) == 2, f"several errors at once: {msgs!r}")
    # A syntax error: only syntax errors are shown; hover still works elsewhere.
    c.change(MAIN, several.replace("helper();", "helper(;"))
    diags = c.wait_diagnostics(MAIN)
    check(len(diags) == 1 and "expected" in diags[0]["message"], f"a syntax error hides the others: {diags!r}")
    h = hover_text(c.at("textDocument/hover", MAIN, *position(MAIN, "LIMIT :: 10", 0)))
    check("LIMIT :: 10" in h, f"hover with a syntax error elsewhere: {h!r}")
    c.change(MAIN, text)
    check(c.wait_diagnostics(MAIN) == [], "the errors go away")

    # ---- an error in a #loaded file is shown on that file; a parse error
    with open(PART) as f:
        part = f.read()
    c.open(PART)
    c.change(PART, part.replace("counter += 1;", "counter += undefined_thing;"))
    diags = c.wait_diagnostics(PART)
    check(len(diags) == 1 and "undefined_thing" in diags[0]["message"], f"an error in a #loaded file: {diags!r}")
    c.change(PART, part.replace("counter += 1;", "counter += ;"), 3)
    diags = c.wait_diagnostics(PART)
    check(len(diags) == 1 and diags[0]["severity"] == 1, f"a parse error: {diags!r}")
    c.change(PART, part, 4)
    check(c.wait_diagnostics(PART) == [], "the #loaded file's error goes away")

    # ---- completion
    def labels(result):
        items = result["items"] if isinstance(result, dict) else (result or [])
        return {i["label"]: i for i in items}

    def with_line(before_line, new_line):
        """The main program with new_line inserted before the line containing before_line; its (line, end)."""
        lines = text.split("\n")
        at = next(i for i, l in enumerate(lines) if before_line in l)
        lines.insert(at, new_line)
        return "\n".join(lines), at, len(new_line)

    edited, line, end = with_line("helper();", "    p.")
    c.change(MAIN, edited)
    c.wait_diagnostics(MAIN)
    got = labels(c.at("textDocument/completion", MAIN, line, end))
    check(set(got) == {"x", "y"} and got["x"]["detail"] == "x: s64", f"completion of a struct's members: {sorted(got)}")
    edited, line, end = with_line("helper();", "    k := Color.")
    c.change(MAIN, edited)
    c.wait_diagnostics(MAIN)
    got = labels(c.at("textDocument/completion", MAIN, line, end))
    check(set(got) == {"RED", "GREEN", "BLUE"}, f"completion of an enum's members: {sorted(got)}")
    edited, line, end = with_line("helper();", "    n := \"abc\".count + Square.{1}.side + p.x; arr: [3] Point; q := arr[0].")
    c.change(MAIN, edited)
    c.wait_diagnostics(MAIN)
    got = labels(c.at("textDocument/completion", MAIN, line, end))
    check(set(got) == {"x", "y"}, f"completion after an index: {sorted(got)}")
    edited, line, end = with_line("total := add", "    to")
    c.change(MAIN, edited)
    c.wait_diagnostics(MAIN)
    got = labels(c.at("textDocument/completion", MAIN, line, end))
    check({"p", "add", "LIMIT", "counter", "Color", "Point", "area", "print", "helper", "while", "int"} <= set(got),
          f"completion of names: {sorted(got)[:40]}")
    check("total" not in got and "c" not in got, "completion leaves out locals declared after the cursor")
    check(got.get("add", {}).get("kind") == 3 and got.get("LIMIT", {}).get("kind") == 21, "completion item kinds")
    edited, line, end = with_line("helper();", "    #lo")
    c.change(MAIN, edited)
    c.wait_diagnostics(MAIN)
    got = labels(c.at("textDocument/completion", MAIN, line, end))
    check("load" in got and "run" in got, f"completion of directives: {sorted(got)[:10]}")

    # ---- signature help
    edited, line, end = with_line("helper();", "    w := add(1, ")
    c.change(MAIN, edited)
    c.wait_diagnostics(MAIN)
    sig = c.at("textDocument/signatureHelp", MAIN, line, end)
    check(sig and sig["signatures"][0]["label"] == "add :: (a: s64, b: s64) -> s64" and sig["activeParameter"] == 1
          and sig["signatures"][0]["parameters"][1]["label"] == [16, 22],
          f"signature help: {sig!r}")
    edited, line, end = with_line("helper();", "    w := area(Square.{side = 2}")
    c.change(MAIN, edited)
    c.wait_diagnostics(MAIN)
    sig = c.at("textDocument/signatureHelp", MAIN, line, end)
    check(sig and sig["signatures"][0]["label"].startswith("area ::") and sig["activeParameter"] == 0,
          f"signature help after a nested literal: {sig!r}")
    edited, line, end = with_line("helper();", '    print("% %", 1, ')
    c.change(MAIN, edited)
    c.wait_diagnostics(MAIN)
    sig = c.at("textDocument/signatureHelp", MAIN, line, end)
    check(sig and sig["signatures"][0]["label"].startswith("print :: (format: string, args: ..Any") and
          sig["activeParameter"] == 2, f"signature help of a built-in procedure: {sig!r}")
    edited, line, end = with_line("helper();", "    q := New(Point, ")
    c.change(MAIN, edited)
    c.wait_diagnostics(MAIN)
    sig = c.at("textDocument/signatureHelp", MAIN, line, end)
    params = sig["signatures"][0]["parameters"] if sig else []
    label = sig["signatures"][0]["label"] if sig else ""
    check(len(params) == 3 and label[params[1]["label"][0]:params[1]["label"][1]] == "initialized: bool",
          f"signature help of New: {sig!r}")
    c.change(MAIN, text)
    check(c.wait_diagnostics(MAIN) == [], "back to the program")

    # ---- references
    refs = c.request("textDocument/references", {"textDocument": {"uri": uri(MAIN)}, "position": dict(zip(
        ("line", "character"), position(MAIN, "add(p.x"))), "context": {"includeDeclaration": True}})
    check(sorted(r["range"]["start"]["line"] for r in refs) == sorted([position(MAIN, "add ::")[0],
                                                                      position(MAIN, "add(p.x")[0]]),
          f"references of a procedure: {refs!r}")
    refs = c.request("textDocument/references", {"textDocument": {"uri": uri(MAIN)}, "position": dict(zip(
        ("line", "character"), position(MAIN, "add(p.x"))), "context": {"includeDeclaration": False}})
    check(len(refs) == 1, f"references without the declaration: {refs!r}")
    refs = c.request("textDocument/references", {"textDocument": {"uri": uri(MAIN)}, "position": dict(zip(
        ("line", "character"), position(MAIN, "p.x = 3", 2))), "context": {"includeDeclaration": True}})
    where = sorted((r["uri"].rsplit("/", 1)[1], r["range"]["start"]["line"]) for r in refs)
    check(where == [("main.jai", position(MAIN, "p.x = 3")[0]), ("main.jai", position(MAIN, "add(p.x")[0]),
                    ("module.jai", 1)], f"references of a struct member, across files: {where!r}")

    # ---- rename
    prep = c.request("textDocument/prepareRename", {"textDocument": {"uri": uri(MAIN)}, "position": dict(zip(
        ("line", "character"), position(MAIN, "LIMIT);")))})
    check(prep and prep.get("placeholder") == "LIMIT", f"prepareRename: {prep!r}")
    edit = c.request("textDocument/rename", {"textDocument": {"uri": uri(MAIN)}, "position": dict(zip(
        ("line", "character"), position(MAIN, "LIMIT);"))), "newName": "MAXIMUM"})
    changes = edit.get("changes", {}) if isinstance(edit, dict) else {}
    check(list(changes) == [uri(MAIN)] and len(changes[uri(MAIN)]) == 2 and
          all(e["newText"] == "MAXIMUM" and e["range"]["end"]["character"] - e["range"]["start"]["character"] == 5
              for e in changes[uri(MAIN)]), f"rename of a constant: {edit!r}")
    edit = c.request("textDocument/rename", {"textDocument": {"uri": uri(MAIN)}, "position": dict(zip(
        ("line", "character"), position(MAIN, "side = 4"))), "newName": "edge"})
    changes = edit.get("changes", {}) if isinstance(edit, dict) else {}
    count = {u.rsplit("/", 1)[1]: len(v) for u, v in changes.items()}
    check(count == {"main.jai": 1, "module.jai": 3}, f"rename of a member (a struct literal's name, uses, its declaration): {count!r}")
    bad = c.request("textDocument/rename", {"textDocument": {"uri": uri(MAIN)}, "position": dict(zip(
        ("line", "character"), position(MAIN, "LIMIT);"))), "newName": "not a name"})
    check(isinstance(bad, dict) and "not a name" in bad.get("message", ""), f"rename to something that is not a name: {bad!r}")
    bad = c.request("textDocument/prepareRename", {"textDocument": {"uri": uri(MAIN)}, "position": dict(zip(
        ("line", "character"), position(MAIN, "print(", 1)))})
    check(isinstance(bad, dict) and "built into" in bad.get("message", ""), f"rename of a built-in: {bad!r}")

    # ---- what #run prints does not reach the protocol stream; warnings
    c.change(MAIN, text + '\n#run print("this must not reach the client\\n");\nold :: () #deprecated "use add" {}\n'
             'use_old :: () { old(); }\n', 5)
    diags = c.wait_diagnostics(MAIN)
    check(len(diags) == 1 and diags[0]["severity"] == 2 and "use add" in diags[0]["message"],
          f"a warning: {diags!r}")
    c.change(MAIN, text, 6)
    check(c.wait_diagnostics(MAIN) == [], "the warning goes away")
    check(c.close() == 0, "shutdown and exit")

    # ---- semantic tokens, inlay hints, expansions (tests/lsp/project/extras.jai, a program of its own)
    c = Client(server)
    c.open(EXTRAS)
    check(c.wait_diagnostics(EXTRAS) == [], "the extras program checks")
    legend = c.init_result["capabilities"]["semanticTokensProvider"]["legend"]
    data = c.request("textDocument/semanticTokens/full", {"textDocument": {"uri": uri(EXTRAS)}})["data"]
    with open(EXTRAS) as f:
        elines = f.read().split("\n")
    tokens = {}
    line = ch = 0
    for i in range(0, len(data), 5):
        dl, dc, length, typ, mods = data[i:i + 5]
        line += dl
        ch = ch + dc if dl == 0 else dc
        mod_names = {m for b, m in enumerate(legend["tokenModifiers"]) if mods & (1 << b)}
        tokens[(line, elines[line][ch:ch + length])] = (legend["tokenTypes"][typ], mod_names)

    def token(needle, word=None, occurrence=0):
        l, _ = position(EXTRAS, needle, 0, occurrence)
        return tokens.get((l, word or needle))
    check(token("twice(n)", "twice") == ("macro", set()), f"a macro's call: {token('twice(n)', 'twice')}")
    check(token("scale(1.5", "scale") == ("function", set()), f"a procedure's call: {token('scale(1.5', 'scale')}")
    check(token("scale ::", "scale") == ("function", {"declaration"}), "a procedure's declaration")
    check(token("value * factor", "value") == ("parameter", set()), f"a parameter: {token('value * factor', 'value')}")
    check(token("n := 3", "n") == ("variable", {"declaration"}), "a variable's declaration")
    check(token("ARCH);", "ARCH") == ("variable", {"readonly"}), f"a constant: {token('ARCH);', 'ARCH')}")
    check(token("print(", "print") == ("function", {"defaultLibrary"}), f"a built-in: {token('print(', 'print')}")
    check(token("CPU ==", "CPU") == ("variable", {"readonly", "defaultLibrary"}), "a built-in constant")
    check(token("X64", "X64") == ("enumMember", {"readonly", "defaultLibrary"}), "an enum member")

    hints = c.request("textDocument/inlayHint", {"textDocument": {"uri": uri(EXTRAS)},
                                                 "range": {"start": {"line": 0, "character": 0},
                                                           "end": {"line": 100, "character": 0}}})
    got = {(h["position"]["line"], h["position"]["character"]): h["label"] for h in hints}
    want = {position(EXTRAS, "n := 3", 1): ": s64", position(EXTRAS, "s := ", 1): ": string",
            position(EXTRAS, "f := ", 1): ": float32", position(EXTRAS, "1.5, 2"): "value:",
            position(EXTRAS, "2);"): "factor:", position(EXTRAS, "y := x", 1): ": s64 | float32",
            position(EXTRAS, "CPU == .X64"): "true:"}
    check(all(got.get(k) == v for k, v in want.items()), f"inlay hints: {got!r}")
    check(position(EXTRAS, "x: int", 1) not in got, "no type hint where the type is written")

    h = hover_text(c.at("textDocument/hover", EXTRAS, *position(EXTRAS, "#insert \"inserted", 1)))
    check("inserted_value := 42;" in h, f"hover on an #insert shows what it inserts: {h!r}")
    h = hover_text(c.at("textDocument/hover", EXTRAS, *position(EXTRAS, "twice(n)", 1)))
    check("twice :: (x: s64) -> s64 #expand" in h and "x := n;\nreturn x * 2;" in h,
          f"hover on a macro's call shows its expansion, the argument in place: {h!r}")
    x = c.at("ojay/expansion", EXTRAS, *position(EXTRAS, "repeat(#code", 1))
    check(x and "repeat" in x["title"] and x["text"].count("n += 1;") == 2,
          f"a macro's expansion with its Code argument inserted: {x!r}")
    x = c.at("ojay/expansion", EXTRAS, *position(EXTRAS, "#insert plus_one", 1))
    check(x and x["text"] == "n + 1", f"#insert of a Code value as an expression: {x!r}")
    x = c.at("ojay/expansion", EXTRAS, *position(EXTRAS, "#insert code;", 1))
    check(x and x["text"] == "n += 1;", f"#insert of a Code value in a macro: {x!r}")

    # ---- templates nothing instantiates or expands
    h = hover_text(c.at("textDocument/hover", EXTRAS, *position(EXTRAS, "count := items", 0)))
    check("count: s64" in h, f"hover in a polymorphic procedure nothing calls: {h!r}")
    h = hover_text(c.at("textDocument/hover", EXTRAS, *position(EXTRAS, "items.count", 0)))
    check("items: []$T" in h, f"hover on a parameter of a type variable's type: {h!r}")
    d = c.at("textDocument/definition", EXTRAS, *position(EXTRAS, "return fallback", 7))
    check(d and d["range"]["start"]["line"] == position(EXTRAS, "fallback: T")[0] and
          d["range"]["start"]["character"] == position(EXTRAS, "fallback: T")[1],
          f"definition in a polymorphic procedure nothing calls: {d!r}")
    d = c.at("textDocument/definition", EXTRAS, *position(EXTRAS, "w);", 0))
    check(d and d["range"]["start"] == dict(zip(("line", "character"), position(EXTRAS, "w := v"))),
          f"definition in a macro nothing expands: {d!r}")
    refs = c.request("textDocument/references", {"textDocument": {"uri": uri(EXTRAS)}, "position": dict(zip(
        ("line", "character"), position(EXTRAS, "count := items"))), "context": {"includeDeclaration": True}})
    check(len(refs or []) == 2, f"references in a polymorphic procedure nothing calls: {refs!r}")
    got = {(h["position"]["line"], h["position"]["character"]): h["label"] for h in
           c.request("textDocument/inlayHint", {"textDocument": {"uri": uri(EXTRAS)},
                                                "range": {"start": {"line": 0, "character": 0},
                                                          "end": {"line": 100, "character": 0}}})}
    check(got.get(position(EXTRAS, "count := items", 5)) == ": s64", f"a type hint in a template: {got!r}")
    with open(EXTRAS) as f:
        extras = f.read()
    edited = extras.replace("    count := items.count;", "    count := items.count;\n    items.")
    c.change(EXTRAS, edited)
    c.wait_diagnostics(EXTRAS)
    line = edited.split("\n").index("    items.")
    got = labels(c.at("textDocument/completion", EXTRAS, line, len("    items.")))
    check({"count", "data"} <= set(got), f"completion in a polymorphic procedure nothing calls: {sorted(got)}")
    c.change(EXTRAS, extras)
    check(c.wait_diagnostics(EXTRAS) == [], "back to the extras program")
    x = c.at("ojay/expansion", EXTRAS, *position(EXTRAS, "#insert \"inserted", 1))
    check(x and x["text"] == "inserted_value := 42;" and "#insert" in x["title"], f"ojay/expansion: {x!r}")
    check(c.at("ojay/expansion", EXTRAS, *position(EXTRAS, "n := 3")) is None, "ojay/expansion elsewhere: null")
    c.close()

    # ---- UTF-8 positions when the client offers them; non-ASCII text before a name
    c = Client(server, utf8=True)
    check(c.init_result["capabilities"].get("positionEncoding") == "utf-8", "UTF-8 positions negotiated")
    src = 'main :: () { s := "äöü"; n := s.count; }\n'
    c.open(MAIN, src)
    check(c.wait_diagnostics(MAIN) == [], "a program with non-ASCII text")
    h = hover_text(c.at("textDocument/hover", MAIN, 0, src.encode().index(b"n :=")))
    check("n: s64" in h, f"hover after non-ASCII text, UTF-8 positions: {h!r}")
    c.close()
    c = Client(server)
    c.open(MAIN, src)
    c.wait_diagnostics(MAIN)
    h = hover_text(c.at("textDocument/hover", MAIN, 0, src.index("n :=")))
    check("n: s64" in h, f"hover after non-ASCII text, UTF-16 positions: {h!r}")
    c.close()

    # ---- options: a target and its #if, compiler options, main files from initializationOptions
    src = '#if CPU == .ARM32 { x :: 1; }\nmain :: () { y := x; }\n'
    c = Client(server, ["--target", "x86_64"])
    c.open(MAIN, src)
    diags = c.wait_diagnostics(MAIN)
    check(len(diags) == 1 and "x" in diags[0]["message"], f"#if CPU on x86_64: {diags!r}")
    c.close()
    c = Client(server, init_options={"target": "arm32", "mainFiles": ["main.jai"]})
    c.open(MAIN, src)
    check(c.wait_diagnostics(MAIN) == [], "#if CPU with the arm32 target")
    c.close()

    # ---- shipped on-disk modules (lib/ojay/modules): auto-discovery, hover, definition,
    #      exported `using` completion, and signature help on SDL3 + GL
    gfx_src = (
        '#import "Basic";\n'
        '#import "SDL3";\n'
        '#import "GL";\n'
        'main :: () {\n'
        '    win := SDL_CreateWindow("demo", 640, 480, SDL_WINDOW_OPENGL);\n'
        '    glClear(GL_COLOR_BUFFER_BIT);\n'
        '    if win  SDL_DestroyWindow(win);\n'
        '}\n'
    )
    c = Client(server)
    c.open(MAIN, gfx_src)
    check(c.wait_diagnostics(MAIN) == [], "shipped SDL3 + GL modules check with no diagnostics")
    h = hover_text(c.at("textDocument/hover", MAIN, 4, gfx_src.split("\n")[4].index("SDL_CreateWindow") + 2))
    check("SDL_CreateWindow" in h and "SDL_Window" in h, f"hover on SDL_CreateWindow: {h!r}")
    d = c.at("textDocument/definition", MAIN, 4, gfx_src.split("\n")[4].index("SDL_CreateWindow") + 2)
    check(d and d["uri"].endswith("/SDL3/bindings.jai"), f"definition of SDL_CreateWindow: {d!r}")
    h = hover_text(c.at("textDocument/hover", MAIN, 5, gfx_src.split("\n")[5].index("glClear") + 2))
    check("glClear" in h, f"hover on exported using proc glClear: {h!r}")
    d = c.at("textDocument/definition", MAIN, 5, gfx_src.split("\n")[5].index("glClear") + 2)
    check(d and d["uri"].endswith("/GL/bindings.jai"), f"definition of glClear: {d!r}")

    gfx_comp = gfx_src.replace("    if win", "    glCl\n    if win")
    c.change(MAIN, gfx_comp)
    c.wait_diagnostics(MAIN)
    got = labels(c.at("textDocument/completion", MAIN, 6, len("    glCl")))
    check("glClear" in got and got["glClear"].get("kind") == 3, f"completion includes exported using glClear: {'glClear' in got}")
    check("SDL_CreateWindow" in got and got["SDL_CreateWindow"].get("kind") == 3,
          f"completion includes SDL_CreateWindow: {'SDL_CreateWindow' in got}")

    gfx_sig = gfx_src.replace("    if win", '    _w := SDL_CreateWindow("a", \n    if win')
    c.change(MAIN, gfx_sig)
    c.wait_diagnostics(MAIN)
    sig = c.at("textDocument/signatureHelp", MAIN, 6, len('    _w := SDL_CreateWindow("a", '))
    check(sig and sig["signatures"][0]["label"].startswith("SDL_CreateWindow ::") and sig["activeParameter"] == 1,
          f"signature help on SDL_CreateWindow: {sig!r}")
    c.close()

    print(f"lsp: {'all checks passed' if not failures else str(len(failures)) + ' failed'}", flush=True)
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
