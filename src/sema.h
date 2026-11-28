// Semantic analysis: name resolution, type checking, constant folding.
#pragma once

#include <functional>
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
};

// A `using` in a scope: the members of a struct variable (or of the struct a
// pointer variable points to), or the members of an enum type.
struct UsingEntry {
  Symbol* var = nullptr;
  Type* enum_type = nullptr;
};

struct Scope {
  Scope* parent = nullptr;
  ProcLit* proc = nullptr;  // enclosing procedure (null at global scope)
  std::unordered_map<std::string, Symbol*> syms;
  std::vector<UsingEntry> usings;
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
  bool import_basic = false;
  bool import_math = false;
  bool import_hardware = false;  // ojay extension: volatile_load / volatile_store
  bool uses_threads = false;     // imports Thread: the context pointer is thread-local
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

// The workspaces a metaprogram creates (compiler_create_workspace): each is
// another program, compiled by the driver into its own object file after the
// current one. Ids start at 1 (the program on the command line); a method
// returns an error message (empty: done).
struct WorkspaceHost {
  virtual ~WorkspaceHost() = default;
  virtual int64_t create(const std::string& name, const std::string& where) = 0;
  virtual std::string add_string(int64_t w, const std::string& text) = 0;
  virtual std::string add_file(int64_t w, const std::string& path) = 0;
  // Build options: 0 output_executable_name, 1 output_path.
  virtual std::string set_option(int64_t w, int option, const std::string& value) = 0;
  virtual std::string get_option(int64_t w, int option, std::string* value) = 0;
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
};

// Runs semantic analysis over `prog`. Throws CompileError on the first error.
// Text inserted with `#insert` is registered with `sm` as a new source file.
void analyze(AstContext& ast, SourceManager& sm, TypeTable& types, Program& prog, const SemaOptions& opts);

}  // namespace ojay
