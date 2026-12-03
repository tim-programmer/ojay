// The Jai extension: starts ojay-lsp (the ojay compilers' language server)
// for .jai files, and adds the commands Jai: Show Expansion and Jai: Restart
// Language Server.
"use strict";

const vscode = require("vscode");
const { LanguageClient } = require("vscode-languageclient/node");

let client;

function makeClient() {
  const config = vscode.workspace.getConfiguration("ojay");
  const serverOptions = {
    command: config.get("serverPath", "ojay-lsp"),
    args: [],
  };
  const clientOptions = {
    documentSelector: [{ scheme: "file", language: "jai" }],
    initializationOptions: {
      target: config.get("target", "x86_64"),
      mainFiles: config.get("mainFiles", []),
      args: config.get("compilerArgs", []),
    },
  };
  return new LanguageClient("ojay", "Jai (ojay-lsp)", serverOptions, clientOptions);
}

// What the #insert or the macro call at the cursor expands to, beside the code.
async function showExpansion() {
  const editor = vscode.window.activeTextEditor;
  if (!editor || editor.document.languageId !== "jai" || !client) return;
  const result = await client.sendRequest("ojay/expansion", {
    textDocument: { uri: editor.document.uri.toString() },
    position: client.code2ProtocolConverter.asPosition(editor.selection.active),
  });
  if (!result) {
    vscode.window.showInformationMessage("Jai: there is no #insert or macro call at the cursor.");
    return;
  }
  const doc = await vscode.workspace.openTextDocument({
    language: "jai",
    content: "// " + result.title + "\n\n" + result.text + "\n",
  });
  await vscode.window.showTextDocument(doc, { viewColumn: vscode.ViewColumn.Beside, preview: true });
}

async function activate(context) {
  client = makeClient();
  context.subscriptions.push(
    vscode.commands.registerCommand("ojay.showExpansion", showExpansion),
    vscode.commands.registerCommand("ojay.restartServer", async () => {
      if (client) await client.stop();
      client = makeClient();
      await client.start();
    }),
    vscode.workspace.onDidChangeConfiguration(async (e) => {
      if (!e.affectsConfiguration("ojay")) return;
      const choice = await vscode.window.showInformationMessage(
        "Jai: the language server's settings changed.", "Restart it");
      if (choice) vscode.commands.executeCommand("ojay.restartServer");
    })
  );
  try {
    await client.start();
  } catch (err) {
    vscode.window.showErrorMessage(
      "Jai: cannot start the language server (" + err + "). Set ojay.serverPath to ojay-lsp.");
  }
}

async function deactivate() {
  if (client) await client.stop();
}

module.exports = { activate, deactivate };
