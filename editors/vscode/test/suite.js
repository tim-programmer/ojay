// The extension's tests, run inside a VS Code Extension Host by test/run.js
// (VS Code loads this module as --extensionTestsPath and awaits run()). The
// workspace holds extras.jai (from tests/lsp/project) and settings that point
// ojay.serverPath at the ojay-lsp under test.
"use strict";

const assert = require("assert");
const path = require("path");
const vscode = require("vscode");

const tests = [];
function test(name, fn) {
  tests.push({ name, fn });
}

const workspace = process.env.OJAY_TEST_WORKSPACE;
const extrasPath = path.join(workspace, "extras.jai");
let doc;  // extras.jai, open

// Polls f until it returns something truthy (the server checks the program in the background).
async function eventually(what, f, timeout = 30000) {
  const end = Date.now() + timeout;
  let last;
  while (Date.now() < end) {
    try {
      last = await f();
      if (last) return last;
    } catch (e) {
      last = e;
    }
    await new Promise((r) => setTimeout(r, 200));
  }
  throw new Error(`timed out waiting for ${what} (last: ${last instanceof Error ? last.message : JSON.stringify(last)})`);
}

// The position of `needle` (its occurrence-th) in the document, plus offset characters.
function at(needle, offset = 0, occurrence = 0) {
  const text = doc.getText();
  let i = -1;
  for (let k = 0; k <= occurrence; ++k) {
    i = text.indexOf(needle, i + 1);
    if (i < 0) throw new Error(`'${needle}' is not in the document`);
  }
  return doc.positionAt(i + offset);
}

function hoverText(hovers) {
  return (hovers || []).flatMap((h) => h.contents).map((c) => (typeof c === "string" ? c : c.value)).join("\n");
}

test("the extension is there and activates on a .jai file", async () => {
  const ext = vscode.extensions.getExtension("ojay.ojay-jai");
  assert.ok(ext, "the extension ojay.ojay-jai is installed");
  doc = await vscode.workspace.openTextDocument(extrasPath);
  await vscode.window.showTextDocument(doc);
  assert.strictEqual(doc.languageId, "jai");
  await eventually("activation", () => ext.isActive);
});

test("hover (the server is running)", async () => {
  const h = await eventually("a hover on n", async () =>
    hoverText(await vscode.commands.executeCommand("vscode.executeHoverProvider", doc.uri, at("n := 3"))));
  assert.match(h, /n: s64/);
});

test("go to definition", async () => {
  const defs = await vscode.commands.executeCommand("vscode.executeDefinitionProvider", doc.uri,
                                                    at("scale(1.5", 1));
  assert.ok(defs && defs.length === 1, JSON.stringify(defs));
  const d = defs[0];
  const range = d.targetRange || d.range;
  assert.strictEqual(range.start.line, at("scale ::").line);
});

test("completion", async () => {
  const list = await vscode.commands.executeCommand("vscode.executeCompletionItemProvider", doc.uri,
                                                    at("print(\"% %", 0));
  const labels = list.items.map((i) => (typeof i.label === "string" ? i.label : i.label.label));
  for (const name of ["scale", "twice", "identity", "print", "n"]) assert.ok(labels.includes(name), name);
});

test("signature help of a built-in procedure", async () => {
  const help = await vscode.commands.executeCommand("vscode.executeSignatureHelpProvider", doc.uri,
                                                    at("print(\"%", 6), "(");
  assert.ok(help && help.signatures.length > 0, "a signature");
  assert.match(help.signatures[0].label, /^print :: \(format: string, args: \.\.Any/);
});

test("semantic tokens", async () => {
  const legend = await vscode.commands.executeCommand("vscode.provideDocumentSemanticTokensLegend", doc.uri);
  assert.ok(legend && legend.tokenTypes.includes("macro"), JSON.stringify(legend));
  const tokens = await vscode.commands.executeCommand("vscode.provideDocumentSemanticTokens", doc.uri);
  assert.ok(tokens && tokens.data.length > 0 && tokens.data.length % 5 === 0);
});

test("inlay hints", async () => {
  const hints = await vscode.commands.executeCommand("vscode.executeInlayHintProvider", doc.uri,
                                                     new vscode.Range(0, 0, doc.lineCount, 0));
  const labels = hints.map((h) => (typeof h.label === "string" ? h.label : h.label.map((p) => p.value).join("")));
  assert.ok(labels.includes(": s64"), JSON.stringify(labels));
  assert.ok(labels.includes(": s64 | float32"), JSON.stringify(labels));
});

test("diagnostics as you type", async () => {
  const editor = await vscode.window.showTextDocument(doc);
  const line = at("n := 3").line;
  await editor.edit((e) => e.insert(new vscode.Position(line + 1, 0), "    bad: int = \"x\";\n"));
  const diags = await eventually("an error", () => {
    const d = vscode.languages.getDiagnostics(doc.uri);
    return d.length ? d : null;
  });
  assert.strictEqual(diags[0].severity, vscode.DiagnosticSeverity.Error);
  assert.strictEqual(diags[0].range.start.line, line + 1);
  await vscode.commands.executeCommand("undo");
  await eventually("no errors", () => vscode.languages.getDiagnostics(doc.uri).length === 0);
});

test("Jai: Show Expansion", async () => {
  const editor = await vscode.window.showTextDocument(doc);
  const p = at("twice(n)", 1);
  editor.selection = new vscode.Selection(p, p);
  await vscode.commands.executeCommand("ojay.showExpansion");
  const shown = await eventually("the expansion's document", () =>
    vscode.window.visibleTextEditors.find((e) => e.document.isUntitled && e.document.getText().includes("twice")));
  assert.match(shown.document.getText(), /x := n;\nreturn x \* 2;/);
  assert.strictEqual(shown.document.languageId, "jai");
});

test("Jai: Restart Language Server", async () => {
  await vscode.window.showTextDocument(doc);
  await vscode.commands.executeCommand("ojay.restartServer");
  const h = await eventually("a hover after the restart", async () =>
    hoverText(await vscode.commands.executeCommand("vscode.executeHoverProvider", doc.uri, at("s := "))));
  assert.match(h, /s: string/);
});

async function run() {
  let failed = 0;
  for (const t of tests) {
    try {
      await t.fn();
      console.log(`  ok    ${t.name}`);
    } catch (e) {
      ++failed;
      console.log(`  FAIL  ${t.name}\n        ${(e && e.stack ? e.stack : String(e)).split("\n").join("\n        ")}`);
      if (!doc) break;  // (nothing else can work)
    }
  }
  console.log(`vscode: ${failed ? failed + " of " + tests.length + " failed" : "all " + tests.length + " tests passed"}`);
  if (failed) throw new Error(`${failed} test(s) failed`);
}

module.exports = { run };
