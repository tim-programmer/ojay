// Compile-time execution (`#run`): a tree-walking interpreter over the checked
// AST.
//
// Values live in byte buffers laid out exactly as on the target (Type::size,
// StructField::offset, the target's pointer size), so size_of, pointer
// arithmetic and casts give the same results as the compiled program, also
// when cross-compiling to a 32-bit target. Memory is a set of regions
// (static data, stack, heap) at fixed compile-time addresses; every access is
// checked, as are array bounds, division by zero and assert.
#pragma once

#include <cstdint>
#include <memory>

#include "sema.h"

namespace ojay {

// What the interpreter needs from the checker.
class InterpHost {
 public:
  virtual ~InterpHost() = default;
  // Called before procedure `p` is executed: checks its body if that has not
  // happened yet. May throw CompileError.
  virtual void prepare_proc(ProcLit* p) = 0;
  // Called before t's Type_Info is laid out: completes t (a struct's layout).
  virtual void prepare_type(Type* t) = 0;
  // The context (Preload), once the program uses it: the global holding the
  // default Context, and __allocate. Null before (allocations then go to the
  // interpreter's heap directly).
  virtual Symbol* default_context() = 0;
  virtual ProcLit* allocate_proc() = 0;
  // __allocate_aligned (New of an over-aligned type), or null.
  virtual ProcLit* allocate_aligned_proc() = 0;
  // The Type_Info_* structs (core.jai), for laying out Type_Info in
  // compile-time memory.
  virtual const Program::TypeInfoTypes& type_info_types() = 0;
  // The procedure that sets a t to its default value (initializer_of(t)), or
  // null when that is all zeros.
  virtual ProcLit* initializer_for(Type* t) = 0;
  // Module Compiler (Code_Node): the struct type it declares named `name`
  // (laid out), a Code value's syntax (an expression or a block, and where it
  // was written), a new Code value made of syntax that means what Code `like`
  // means where that was written, and the syntax trees' owner.
  virtual Type* code_node_type(const std::string& name) = 0;
  virtual void code_syntax(int64_t code, Expr** expr, Block** block, SourceLoc* loc) = 0;
  virtual int64_t make_code(Expr* expr, Block* block, int64_t like) = 0;
  virtual AstContext& ast_context() = 0;
  // Code `code` checked where it was written: a copy of its syntax is checked
  // there (as far as that goes: a statement or expression that does not check,
  // e.g. one that uses names of a macro's caller, stays unchecked), and
  // `twins` maps each node of the original syntax to its checked copy.
  // `replaced` gives the types of copies the checker replaced (a macro call by
  // its expansion, ...). The result is made once per Code value.
  struct TypedCode {
    CloneMap twins;
    std::unordered_map<const Node*, Type*> replaced;
  };
  virtual const TypedCode& typecheck_code(int64_t code) = 0;
  // The message loop (`#run,stallable`): intercepting on or off, the next
  // message (kind: Message.Kind; for TYPECHECKED the declarations, for PHASE
  // the phase), and adding source text to the program.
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
  };
  virtual void compiler_intercept(bool on, SourceLoc loc) = 0;
  virtual CompilerMessage compiler_next_message(SourceLoc loc) = 0;
  virtual void compiler_add_build_string(const std::string& text, SourceLoc loc) = 0;
  // compiler_create_workspace and the other workspaces' build strings, files
  // and options (op: 0 create, 1 current workspace, 2 add_build_string,
  // 3 add_build_file, 4 / 5 set output_executable_name / output_path); and
  // the options as strings (op 0 / 1).
  virtual int64_t workspace_call(int op, int64_t w, const std::string& text, SourceLoc loc) = 0;
  virtual std::string workspace_string(int op, int64_t w, SourceLoc loc) = 0;
};

class Interpreter {
 public:
  Interpreter(TypeTable& types, const SourceManager& sm, InterpHost& host);
  ~Interpreter();

  // Evaluates the checked expression `e` for `#run` at `run_loc`. With
  // `want_result`, returns its value as a constant of type e->type (and fails
  // if it cannot be one, e.g. because it contains a pointer); otherwise the
  // value is discarded. Each call starts with fresh memory: global variables
  // have their initial values, and writes to them are not kept.
  // Throws CompileError on errors, with the evaluation's call stack.
  ConstValue run(Expr* e, SourceLoc run_loc, bool want_result);

  // Limits (exceeding one is a compile error).
  static constexpr int64_t kStepLimit = 50'000'000;  // statements, loop iterations and calls (a few seconds)
  static constexpr int kMaxCallDepth = 20'000;
  static constexpr int64_t kMemoryLimit = 256 << 20;   // heap bytes

  struct Impl;  // implementation (interp.cpp)

 private:
  std::unique_ptr<Impl> impl_;
};

}  // namespace ojay
