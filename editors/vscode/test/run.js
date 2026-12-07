#!/usr/bin/env node
// Runs the extension's tests (test/suite.js) in a VS Code Extension Host:
// VS Code is started with this folder as the extension under development, on
// a temporary workspace holding a copy of tests/lsp/project/extras.jai, with
// its own user data and no other extensions.
//
//     node test/run.js            (npm test)
//
// OJAY_LSP: the language server to use (default: ../../build/bin/ojay-lsp).
// VSCODE_EXECUTABLE: VS Code's Electron executable (default: the one `code`
// on PATH starts, or the usual install places).
"use strict";

const { spawnSync } = require("child_process");
const fs = require("fs");
const os = require("os");
const path = require("path");

const ext = path.resolve(__dirname, "..");
const root = path.resolve(ext, "..", "..");

function findVSCode() {
  if (process.env.VSCODE_EXECUTABLE) return process.env.VSCODE_EXECUTABLE;
  const candidates = [
    "/usr/share/code/code",                        // Arch (visual-studio-code-bin), Debian / Ubuntu (.deb)
    "/usr/share/code-insiders/code-insiders",
    "/usr/lib/code/code",
    "/opt/visual-studio-code/code",
    "/snap/code/current/usr/share/code/code",
    "/Applications/Visual Studio Code.app/Contents/MacOS/Electron",
  ];
  return candidates.find((p) => fs.existsSync(p));
}

function main() {
  const exe = findVSCode();
  if (!exe) {
    console.error("vscode tests: VS Code not found; set VSCODE_EXECUTABLE to its Electron executable");
    return 2;
  }
  const server = path.resolve(process.env.OJAY_LSP || path.join(root, "build", "bin", "ojay-lsp"));
  if (!fs.existsSync(server)) {
    console.error(`vscode tests: ${server} not found; build ojay-lsp or set OJAY_LSP`);
    return 2;
  }
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "ojay-vscode-test-"));
  try {
    const workspace = path.join(tmp, "workspace");
    fs.mkdirSync(path.join(workspace, ".vscode"), { recursive: true });
    fs.copyFileSync(path.join(root, "tests", "lsp", "project", "extras.jai"), path.join(workspace, "extras.jai"));
    fs.writeFileSync(path.join(workspace, ".vscode", "settings.json"),
                     JSON.stringify({ "ojay.serverPath": server, "ojay.target": "x86_64" }, null, 2));
    const env = { ...process.env, OJAY_TEST_WORKSPACE: workspace };
    delete env.ELECTRON_RUN_AS_NODE;  // (set when run from a VS Code terminal)
    delete env.VSCODE_IPC_HOOK_CLI;   // (else the arguments go to the VS Code that terminal belongs to)
    const r = spawnSync(exe, [
      workspace,
      `--extensionDevelopmentPath=${ext}`,
      `--extensionTestsPath=${path.join(__dirname, "suite.js")}`,
      `--user-data-dir=${path.join(tmp, "user-data")}`,
      `--extensions-dir=${path.join(tmp, "extensions")}`,
      "--disable-extensions",  // (other than the one under development)
      "--disable-workspace-trust",
      "--skip-welcome",
      "--skip-release-notes",
      "--disable-telemetry",
      "--disable-updates",
      "--new-window",
    ], { env, stdio: "inherit", timeout: 180000 });
    if (r.error) {
      console.error("vscode tests: " + r.error.message);
      return 1;
    }
    return r.status === null ? 1 : r.status;
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
}

process.exit(main());
