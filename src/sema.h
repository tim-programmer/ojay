// Semantic analysis: name resolution, type checking, constant folding.
#pragma once

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "ast.h"

namespace llvm {
class Value;
}

namespace ojay {

// PolyProc / PolyStruct: a polymorphic procedure or struct template (`proc`
// or the decl's StructDef); only its instances are checked.
enum class SymKind { Var, Const, Type, Proc, Builtin, Library, Module, PolyProc, PolyStruct };

struct Symbol {
  std::string name;
  SymKind kind;
  SourceLoc loc;
  Scope* scope = nullptr;    // scope the symbol was declared in
  Decl* decl = nullptr;
  int decl_index = 0;        // which name of `decl`
  Type* type = nullptr;      // Var/Const: value type; Proc: proc type
  ConstValue cv;             // Const and Type symbols
  ProcLit* proc = nullptr;   // Proc symbols
  Builtin builtin = Builtin::None;
  LibraryExpr* library = nullptr;
  Scope* module_scope = nullptr;  // Module symbols (`Name :: #import "M";`)
  Expr* init = nullptr;      // global variable initializer
  bool is_global = false;
  std::string extern_name;   // a global declared #elsewhere: its symbol (else empty)
  ProcLit* owner = nullptr;  // procedure owning a local variable
  // Overloading: the symbol in the scope's table heads the set; `overloads`
  // lists every procedure of the set (itself included) once there are two.
  std::vector<Symbol*> overloads;
  enum class State { Unresolved, Resolving, Resolved } state = State::Unresolved;
  // backend
  llvm::Value* llvm_value = nullptr;
  int64_t align = 0;         // a variable's `#align N` (0: its type's alignment)
  int interp_slot = -1;  // #run interpreter: index of a local variable in its procedure's frame
  bool is_context = false;  // `context`: the Context the running procedure was given
  bool poisoned = false;    // its declaration failed to check (the error is reported): uses are dropped silently
};

// A `using` in a scope: the members of a struct variable (or of the struct a
// pointer variable points to), or the members of an enum type.
struct UsingEntry {
  Symbol* var = nullptr;
  Type* enum_type = nullptr;
  bool exported = true;  // top-level `using` under #scope_export is visible to importers
};

struct Scope {
  Scope* parent = nullptr;
  ProcLit* proc = nullptr;  // enclosing procedure (null at global scope)
  std::unordered_map<std::string, Symbol*> syms;
  std::vector<UsingEntry> usings;
  // Cached O(1) lookup over `usings` (name -> last index in `usings`).
  std::unordered_map<std::string, size_t> using_index;
  size_t using_indexed = 0;
  bool is_module = false;        // top-level scope of the program or of a module
  std::vector<Scope*> imports;   // module scopes made visible by #import (not transitive)
  Type* this_type = nullptr;     // a struct body's scope (its constants): the struct, which #this names
  // `#insert,scope()`: names not found from this scope outwards are looked up
  // from `also` (where the inserted code was written).
  Scope* also = nullptr;
};

// The main program or an imported module: its files' top-level statements.
struct ModuleUnit {
  std::string name;  // empty for the main program
  enum class Kind { Main, File, Builtin } kind;
  std::vector<Stmt*> top_level;
  Scope* scope = nullptr;  // sema: the unit's top-level scope
  // An instance of a module with #module_parameters: the arguments of the
  // import that made it (null: the defaults), and the unit that imported it
  // (the arguments are checked in its scope).
  const ImportArgs* args = nullptr;
  int importer = 0;
};

struct Program {
  std::vector<ModuleUnit> modules;  // [0] is the main program
  // The source files loaded, in order: the SourceManager id, the unit (index
  // into modules) and the absolute path ("<Name>" for an embedded module).
  struct File {
    uint32_t id;
    int unit;
    std::string path;
  };
  std::vector<File> files;
  // Program parameters (`#import "M"()(NAME = value)`, only in the main
  // program): per module name, the arguments, checked in the main program.
  std::map<std::string, const ImportArgs*> program_params;
  bool import_basic = false;
  bool import_math = false;
  bool import_hardware = false;  // ojay extension: volatile_load / volatile_store
  bool uses_threads = false;     // imports Thread: the context pointer is thread-local
  std::string target_os;         // the OS constant's member name (LINUX, NONE, FREERTOS, ZEPHYR, ...)
  // Filled in by Sema:
  std::vector<ProcLit*> procs;        // every procedure literal, in discovery order
  std::vector<Symbol*> global_vars;
  std::vector<std::string> system_libraries;
  struct Warning {
    SourceLoc loc;
    std::string message;
  };
  std::vector<Warning> warnings;  // printed by the driver (also when an error follows)
  ProcLit* main_proc = nullptr;
  Symbol* command_line_arguments = nullptr;  // the Preload's __command_line_arguments, when used: main fills it in
  // The context (Preload): set once the program uses it, or anything else of
  // the Preload (Allocator, temporary_allocator, ...). Programs that never do
  // keep calling the runtime's allocator directly.
  bool uses_context = false;
  Symbol* default_context = nullptr;  // the global Context `context` starts as
  ProcLit* allocate_proc = nullptr;   // __allocate: an allocation through an Allocator (or the context's)
  ProcLit* allocate_aligned_proc = nullptr;  // __allocate_aligned: New / NewArray of an over-aligned type (#align)
  Type* allocator_type = nullptr;     // Allocator
  // Runtime type information (core.jai): the structs codegen and the
  // #run interpreter fill in for each type's Type_Info.
  struct TypeInfoTypes {
    Type* info = nullptr;       // Type_Info
    Type* integer = nullptr;    // Type_Info_Integer
    Type* float_ = nullptr;     // Type_Info_Float
    Type* pointer = nullptr;    // Type_Info_Pointer
    Type* array = nullptr;      // Type_Info_Array
    Type* struct_ = nullptr;    // Type_Info_Struct
    Type* member = nullptr;     // Type_Info_Struct_Member
    Type* enum_ = nullptr;      // Type_Info_Enum
    Type* procedure = nullptr;  // Type_Info_Procedure
    Type* variant = nullptr;    // Type_Info_Variant (distinct types)
    Type* overload_set = nullptr;  // Type_Info_Overload_Set
    Type* poly_var = nullptr;      // Type_Info_Polymorphic_Variable
  } type_info;
  // Storage for symbols and scopes (they are referenced from the AST).
  std::vector<std::unique_ptr<Scope>> scopes;
  std::vector<std::unique_ptr<Symbol>> symbols;
};

// A message of the message loop (module Compiler's Message; kind:
// Message.Kind; for TYPECHECKED the declarations, for PHASE the phase).
struct CompilerMessage {
  int kind = 0;
  int phase = 0;
  std::vector<Symbol*> declarations;
  std::vector<ProcLit*> bodies;  // TYPECHECKED: the procedure bodies checked since the last one
  // IMPORT: the module (unit index, name, main file's path); FILE: the file
  // (SourceManager id, path) and its unit (0: the main program).
  int unit = 0;
  uint32_t file = 0;
  std::string name, path;
  // PRE_ / POST_WRITE_EXECUTABLE: the output file, and whether writing it failed.
  std::string executable_name;
  bool write_failed = false;
  int64_t workspace = 1;
  int error_code = 0;  // COMPLETE
};

// The workspaces a metaprogram creates (compiler_create_workspace): each is
// another program, compiled by the driver into its own object file after the
// current one, or while the program that made it intercepts its messages
// (compiler_begin_intercept(w)). Ids start at 1 (the program on the command
// line); a method returns an error message (empty: done).
struct WorkspaceHost {
  virtual ~WorkspaceHost() = default;
  virtual int64_t create(const std::string& name, const std::string& where) = 0;
  // Adding to a workspace: before its compilation starts, or while it is
  // intercepted (then compiled before its next message).
  virtual std::string add_string(int64_t w, const std::string& text, SourceLoc at) = 0;
  virtual std::string add_file(int64_t w, const std::string& path, SourceLoc at) = 0;
  // Build options: 0 output_executable_name, 1 output_path.
  virtual std::string set_option(int64_t w, int option, const std::string& value) = 0;
  virtual std::string get_option(int64_t w, int option, std::string* value) = 0;
  // Interception by the program that made workspace w: on starts its
  // compilation (when the first message is asked for), whose messages
  // next_message then gives one by one; off leaves the rest to the driver.
  virtual std::string intercept(int64_t w, bool on) = 0;
  virtual CompilerMessage next_message(int64_t w, SourceLoc loc) = 0;
};

struct SemaOptions {
  bool require_main = false;
  // The target, as the names of members of CPU_Tag and Operating_System_Tag
  // (core.jai): the constants CPU and OS.
  std::string cpu = "X64";
  std::string os = "LINUX";
  // The backend, for a message loop that waits for the phases after
  // typechecking (Message_Phase ALL_TARGET_CODE_BUILT, PRE_ / POST_WRITE_EXECUTABLE):
  // generating the program's code (may throw CompileError) and writing the
  // output file (returns whether that worked). Each runs at most once; the
  // driver runs what has not run after analyze.
  std::function<void()> build_target_code;
  std::function<bool()> write_output;
  std::string output_name;
  int64_t workspace = 1;              // the workspace being compiled (get_current_workspace)
  WorkspaceHost* workspaces = nullptr;  // compiler_create_workspace and its build options
  // Loads source added while compiling (add_build_string, add_build_file):
  // a file (`text` its path) or text (named `name`), with the #loads and
  // #imports in it, into `prog` (new files and modules are appended to
  // prog.files / prog.modules); returns its top-level statements, which go
  // into the main program. Relative paths are relative to the main program's
  // directory (a file's own #loads: to its directory).
  std::function<std::vector<Stmt*>(bool is_file, const std::string& text, const std::string& name, SourceLoc at)>
      load_source;
};

// Semantic analysis of `prog`. Throws CompileError on the first error. Text
// inserted with `#insert` is registered with `sm` as a new source file.
class SemaSession {
 public:
  SemaSession(AstContext& ast, SourceManager& sm, TypeTable& types, Program& prog, const SemaOptions& opts);
  ~SemaSession();
  // All of it.
  void run();
  // A workspace intercepted by the program that made it: the first message
  // checks the declarations (as far as `run` does before a message loop),
  // each one after that compiles what was added since; `finish` does the
  // rest of the analysis (the driver then builds and writes what is left).
  CompilerMessage next_message(SourceLoc loc);
  void add_build_string(const std::string& text, SourceLoc loc);
  void add_build_file(const std::string& path, SourceLoc loc);
  void finish();
  bool complete() const;  // COMPLETE was given
  // For editors, after the analysis: checks the polymorphic procedures and
  // macros that nothing instantiated or expanded (those `wanted` accepts),
  // with their type variables as Polymorphic_Variable types, so that the
  // names in them are resolved. Errors are dropped (and no #run runs).
  void check_templates(const std::function<bool(SourceLoc)>& wanted);

  struct Impl;

 private:
  std::unique_ptr<Impl> impl_;
};

void analyze(AstContext& ast, SourceManager& sm, TypeTable& types, Program& prog, const SemaOptions& opts);

}  // namespace ojay
