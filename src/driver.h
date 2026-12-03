#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace ojay {

enum class Platform {
  Linux,      // objects for Linux executables
  BareMetal,  // objects for microcontroller images
};

// Static description of one of the per-architecture compiler executables.
struct TargetDesc {
  const char* tool_name;  // e.g. "ojay-x86_64"
  const char* arch;       // e.g. "x86_64", "arm32"
  const char* triple;     // default LLVM target triple
  const char* cpu;        // default CPU
  const char* features;   // default target features
  int pointer_size;       // in bytes
  Platform platform;
  bool pic_by_default;    // emit position-independent code unless --no-pic
};

int driver_main(int argc, char** argv, const TargetDesc& target);

// The compilers' targets by architecture name ("x86_64", "arm32", "riscv32";
// also "riscv"), or null.
const TargetDesc* target_by_arch(const std::string& arch);

// ---------------------------------------------------------------- editors
// A check of a program for an editor (the language server): the front end
// only (no code is generated and nothing is written; the workspaces a #run
// makes are not compiled). Positions are 1-based lines and byte columns.
struct EditorLocation {
  std::string file;  // absolute path; empty: none
  uint32_t line = 0, col = 0, len = 0;
};
struct EditorDiagnostic {
  EditorLocation at;
  bool error = true;  // else a warning
  std::string message;
};
struct EditorRef {      // a name the checker resolved
  EditorLocation at;    // where it is written
  EditorLocation def;   // what it names: where that is declared (file empty: built in)
  std::string hover;    // a description: `x: s64`, `f :: (a: s64) -> s64`, ...
  int token = -1;       // what it is, for highlighting: an index into kEditorTokenTypes
  int mods = 0;         // and how: bits of kEditorTokenModifiers
};
// The semantic token legend (LSP): token types and modifiers.
inline const char* const kEditorTokenTypes[] = {"namespace", "type", "struct", "enum", "enumMember",
                                                "parameter", "variable", "property", "function", "macro"};
inline const char* const kEditorTokenModifiers[] = {"declaration", "readonly", "defaultLibrary"};
enum EditorToken { kTokNamespace, kTokType, kTokStruct, kTokEnum, kTokEnumMember, kTokParameter, kTokVariable,
                   kTokProperty, kTokFunction, kTokMacro };
enum EditorTokenMod { kModDeclaration = 1, kModReadonly = 2, kModDefaultLibrary = 4 };
struct EditorHint {     // an inlay hint: an inferred type, a parameter's name, an #if's value
  EditorLocation at;    // where it goes (before the character at `col`)
  std::string label;
  int kind = 0;         // LSP InlayHintKind: 1 type, 2 parameter (0: neither)
  bool pad_left = false, pad_right = false;
};
struct EditorExpansion {  // what code at a place expands to: an #insert's text, a macro's body
  EditorLocation at;
  std::string title, text;
};
struct EditorSymbol {   // a declaration, for an outline
  std::string name, detail;
  int kind = 0;         // LSP SymbolKind
  EditorLocation at;
  std::vector<EditorSymbol> children;
};
struct EditorName {     // a name that code can use, for completion and signature help
  std::string name;
  std::string detail;   // as in a hover
  int kind = 0;         // LSP CompletionItemKind
  int type = -1;        // its value's type (EditorAnalysis::types), for `x.` (-1: none known)
  EditorLocation at;    // where it is declared
  std::vector<std::string> params;  // a procedure: its parameters (`a: s64`), for signature help
  bool is_proc = false;
};
struct EditorType {     // what `x.` offers for a value of a type (pointers: what they point to)
  std::vector<EditorName> members;
  int elem = -1;        // the type of `x[i]`
};
struct EditorScope {    // a procedure body, and the names declared in it (parameters too)
  EditorLocation start, end;  // its '{' and '}'
  std::vector<EditorName> names;
};
struct EditorAnalysis {
  std::vector<std::string> files;  // the program's source files (absolute)
  std::vector<EditorDiagnostic> diagnostics;
  std::vector<EditorRef> refs;
  std::vector<EditorSymbol> symbols;
  std::vector<EditorScope> procs;
  std::vector<std::vector<EditorName>> units;  // the names each unit's files see (its own, its imports', built in)
  std::map<std::string, int> file_unit;        // file -> index into units
  std::vector<EditorType> types;
  std::vector<EditorHint> hints;
  std::vector<EditorExpansion> expansions;
};
// `args`: the compiler's options and the main file, as on its command line.
// `overlays`: absolute path -> the text to use instead of the file's (unsaved
// editor buffers).
EditorAnalysis analyze_for_editor(const std::vector<std::string>& args, const TargetDesc& target,
                                  const std::map<std::string, std::string>& overlays);

}  // namespace ojay
