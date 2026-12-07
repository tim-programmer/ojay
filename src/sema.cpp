#include "sema.h"

#include "abi.h"

#include "interp.h"
#include "parser.h"

#include <deque>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <optional>
#include <unordered_set>
#include <unordered_set>

namespace ojay {

extern const char* const kPreloadSource;  // preload.jai (generated preload.cpp)
extern const char* const kBasicSource;    // modules/Basic.jai (generated modules.cpp)
extern const char* const kMathSource;     // modules/Math.jai
extern const char* const kCoreSource; // core.jai
extern const char* const kScalarSource;   // scalar.jai: min, max, abs

namespace {

using i128 = __int128;
using u128 = unsigned __int128;

bool int_fits(i128 v, const Type* t) {
  if (t->is_signed) {
    i128 lo = -((i128)1 << (t->bits - 1));
    i128 hi = ((i128)1 << (t->bits - 1)) - 1;
    return v >= lo && v <= hi;
  }
  return v >= 0 && v <= (((i128)1 << t->bits) - 1);
}

// Wraps `v` to the width and signedness of integer type `t`.
i128 int_wrap(i128 v, const Type* t) {
  unsigned __int128 mask = (((unsigned __int128)1) << t->bits) - 1;
  unsigned __int128 u = (unsigned __int128)v & mask;
  if (t->is_signed && ((u >> (t->bits - 1)) & 1)) return (i128)(u | ~mask);
  return (i128)u;
}

std::string i128_str(i128 v) {
  if (v == 0) return "0";
  bool neg = v < 0;
  unsigned __int128 u = neg ? (unsigned __int128)(-(v + 1)) + 1 : (unsigned __int128)v;
  std::string s;
  while (u) {
    s += char('0' + (int)(u % 10));
    u /= 10;
  }
  if (neg) s += '-';
  std::reverse(s.begin(), s.end());
  return s;
}

bool is_inferred_member(const Expr* e) {
  return e->kind == NK::Member && static_cast<const Member*>(e)->base == nullptr;
}

// Types whose values may cross a C calling-convention boundary as-is.
bool is_c_scalar(const Type* t) {
  switch (t->kind) {
    case TypeKind::Int: case TypeKind::Float: case TypeKind::Bool: case TypeKind::Pointer:
    case TypeKind::Enum: case TypeKind::Proc:
      return true;
    default:
      return false;
  }
}

// An #expand macro being expanded.
struct MacroCtx {
  int id = 0;
  MacroExpansion* exp = nullptr;
  Scope* caller_scope = nullptr;       // where backtick names are looked up and declared
  bool caller_in_run_operand = false;  // the caller is the expression of a #run
  int caller_defer_depth = 0;
  Scope* body_scope = nullptr;         // the scope of the expansion's top level
  Stmt* caller_loop = nullptr;         // the caller's innermost loop around the call (`break / `continue)
  // The expansion of a for_expansion for `for x, i: ...`: its `it / `it_index declare x and i.
  std::string rename_it, rename_index;
};

struct Context {
  Scope* scope;
  ProcLit* proc;
  std::vector<Stmt*> loops;
  int defer_depth;
  std::vector<MacroCtx> macros;
  int push_depth;
};

// An error that needs no notes on where it happened (it says so itself).
struct FinalError : CompileError {
  using CompileError::CompileError;
};

// A `#code` value: unchecked syntax, and where it was written.
struct CodeEntry {
  Expr* expr = nullptr;
  Block* block = nullptr;
  SourceLoc loc;
  Scope* scope = nullptr;
  int macro_id = 0;  // the expansion it was written in (0: none)
};

struct HostSide;

// The machine the compiler runs on, as CPU_Tag / Operating_System_Tag names
// (#run,host code is checked and run with them).
const char* host_cpu() {
#if defined(__x86_64__) || defined(_M_X64)
  return "X64";
#elif defined(__aarch64__) || defined(_M_ARM64)
  return "ARM64";
#elif defined(__arm__)
  return "ARM32";
#elif defined(__riscv)
  return "RISCV32";
#else
  return "X64";
#endif
}
const char* host_os() {
#if defined(__linux__)
  return "LINUX";
#elif defined(__APPLE__)
  return "MACOS";
#elif defined(_WIN32)
  return "WINDOWS";
#else
  return "NONE";
#endif
}

class Checker : public InterpHost {
 public:
  Checker(AstContext& ast, SourceManager& sm, TypeTable& types, Program& prog, const SemaOptions& opts)
      : ast_(ast), sm_(sm), T(types), prog_(prog), opts_(opts), interp_(types, sm, *this) {}
  ~Checker() override;

  void run() {
    prepare();
    // A message loop runs before the procedure bodies are checked, so they
    // can use what it adds (add_build_string); the bodies it calls are
    // checked when they are called, the rest after it.
    if (stallable_.empty()) finish_checking();
    for (auto& [stmt, sc] : stallable_) {
      scope_ = sc;
      in_stallable_ = true;
      message_state_ = MessageState{};
      attempt([&] { check_directive_stmt(stmt); }, [] {});
      in_stallable_ = false;
      intercepting_ = false;
      scope_ = global_;
      compile_build_strings();  // (added after the last message it read)
    }
    finish_program();
  }

  // A workspace that the program that made it intercepts: the messages are
  // asked for from outside (SemaSession::next_message).
  bool external_started_ = false;
  CompilerMessage external_next_message(SourceLoc loc) {
    if (!external_started_) {
      external_started_ = true;
      prepare();
      if (!stallable_.empty())
        fail(stallable_[0].first->loc, "#run,stallable in a workspace whose messages the program that made it "
             "intercepts (a workspace has one message loop)");
      in_stallable_ = true;
      intercepting_ = true;
      message_state_ = MessageState{};
    }
    return own_next_message(loc);
  }
  void external_finish() {
    if (!external_started_) {
      run();
      return;
    }
    in_stallable_ = false;
    intercepting_ = false;
    compile_build_strings();
    finish_program();
  }
  bool external_complete() const { return message_state_.complete; }

  // SemaSession::check_templates.
  void check_templates(const std::function<bool(SourceLoc)>& wanted) {
    std::unordered_set<const ProcLit*> instantiated;
    for (auto& [p, in] : poly_instances_)
      if (in.tmpl && in.tmpl->proc) instantiated.insert(in.tmpl->proc);
    size_t warnings = prog_.warnings.size();
    std::set<std::tuple<uint32_t, uint32_t, uint32_t>> done;  // (by place: copies of a template are one)
    for (int round = 0; round < 8; ++round) {  // (templates in the templates checked: the next round)
      std::vector<Symbol*> todo;
      for (size_t i = 0; i < prog_.symbols.size(); ++i) {
        Symbol* s = prog_.symbols[i].get();
        if (!s->proc || s->poisoned || s->proc->loc.line == 0 || poly_instances_.count(s->proc) ||
            !wanted(s->proc->loc))
          continue;
        bool poly = s->kind == SymKind::PolyProc;
        bool macro = s->kind == SymKind::Proc && s->proc->is_macro;
        if (poly ? instantiated.count(s->proc) > 0 : !macro || expanded_macros_.count(s->proc)) continue;
        if (!done.insert({s->proc->loc.file, s->proc->loc.line, s->proc->loc.col}).second) continue;
        todo.push_back(s);
      }
      if (todo.empty()) break;
      for (Symbol* s : todo) check_template(s);
    }
    prog_.warnings.resize(warnings);
  }

 private:
  bool in_template_ = false;  // checking a template (check_templates): its type variables are PolyVars
  std::unordered_set<const ProcLit*> expanded_macros_;  // the macros some call expanded

  // A copy of polymorphic procedure or macro `tmpl`, checked as a procedure:
  // its type variables are Polymorphic_Variable types, its compile-time
  // parameters ($N) and a macro's parameters ordinary ones. Errors are dropped.
  void check_template(Symbol* tmpl) {
    ErrorSink drop;  // (one per template: the limit on errors)
    ErrorSinkScope sink(&drop);
    Context saved = save();
    bool saved_in_run = in_run_operand_;
    in_run_operand_ = false;
    in_template_ = true;
    try {
      resolve(tmpl);
      ProcLit* src = tmpl->proc;
      Bindings b;
      if (src->is_poly) {
        b = poly_vars(src);
        for (PolyBinding& x : b) {
          bool value = false;
          for (Decl* d : src->params) value |= (d->is_baked || d->auto_bake) && d->names[0].name == x.name;
          if (value) {
            x.runtime = true;  // (not declared by the bindings: an ordinary parameter)
            continue;
          }
          x.bound = true;
          x.type = T.poly_var(x.name);
        }
      }
      auto* p = static_cast<ProcLit*>(clone_expr(ast_, src));
      p->is_poly = p->poly_returns = p->is_macro = false;
      p->modify = nullptr;
      for (Decl* d : p->params) d->is_baked = d->auto_bake = false;
      Scope* tscope = tmpl->scope ? tmpl->scope : global_;
      scope_ = bind_scope(tscope, b);  // (as with_bindings)
      proc_ = tscope->proc;
      loops_.clear();
      defer_depth_ = 0;
      macros_.clear();
      define_proc(p, /*for_codegen=*/false);
      if (p->body && !p->body_checked) {
        p->body_checked = true;
        attempt([&] { check_proc_body_inner(p); }, [] {});
      }
    } catch (const CompileError&) {
    } catch (const Poisoned&) {
    }
    try {
      finish_checking();  // (what it made others want)
    } catch (const CompileError&) {
    } catch (const Poisoned&) {
    }
    in_template_ = false;
    restore(saved);
    in_run_operand_ = saved_in_run;
  }

 public:
  void external_add(const std::string& text, bool is_file, SourceLoc loc) { compiler_add_build_string(text, is_file, loc); }

 private:
  // Everything before the message loops (#run,stallable, kept in stallable_):
  // the declarations, resolved, and the other top-level directives, run.
  std::vector<std::pair<Stmt*, Scope*>> stallable_;
  void prepare() {
    declare_program();
    for (size_t i = 0; i < global_order_.size(); ++i) {
      Symbol* g = global_order_[i];
      attempt([&] { resolve(g); }, [&] {
        g->poisoned = true;
        g->state = Symbol::State::Resolved;
      });
    }
    // Top-level #assert and #run, in order (#run,stallable: once the rest is
    // typechecked). Code a #run adds (add_build_string / add_build_file) is
    // compiled after it.
    run_top_directives(0, true);
    scope_ = global_;
  }
  // The scopes and the declarations of every unit (top-level #if decided).
  void declare_program() {
    universe_ = new_scope(nullptr, nullptr);
    setup_universe();
    setup_type_info();
    setup_scalar();
    setup_preload();
    for (auto& m : prog_.modules) {
      m.scope = new_scope(universe_, nullptr);
      m.scope->is_module = true;
      if (m.kind == ModuleUnit::Kind::Builtin) add_module_builtins(m.scope, m.name);
    }
    for (auto& m : prog_.modules)
      if (m.kind == ModuleUnit::Kind::Builtin) add_module_source(m.scope, m.name);
    global_ = prog_.modules[0].scope;
    // Imported modules first (they come later in the list), so #if conditions
    // can use the constants of the modules a unit imports.
    for (size_t i = prog_.modules.size(); i-- > 0;) {
      if (prog_.modules[i].kind == ModuleUnit::Kind::Builtin) continue;
      scope_ = prog_.modules[i].scope;
      // The Preload is visible in every module, after the module's own imports
      // (also to its top-level #if conditions: `#if CPU == .X64`).
      scope_->imports.push_back(preload_);
      scope_->imports.push_back(core_);
      collect_unit_ = (int)i;
      collect(prog_.modules[i].top_level, false);
      check_module_arguments_used((int)i);
      collect_unit_ = -1;
      auto& im = scope_->imports;
      std::erase(im, preload_);
      std::erase(im, core_);
      im.push_back(preload_);
      im.push_back(core_);
    }
    scope_ = global_;
    merge_equal_instances(1);
  }

  // Instances of a module (imports with arguments) whose parameters have the
  // same values are one: the later one's scope gives way to the first one's,
  // and its declarations and top-level directives are dropped. (The driver
  // makes an instance per argument list as written; the values are known
  // once every unit is declared.)
  void merge_equal_instances(size_t from) {
    std::map<Scope*, Scope*> redirect;
    for (size_t u = 1; u < prog_.modules.size(); ++u) {
      if (!units_with_params_.count((int)u) || merged_units_.count((int)u)) continue;
      ModuleUnit& m = prog_.modules[u];
      std::string key = m.name + "|";
      for (Symbol* s : unit_params_[(int)u]) {
        resolve(s);
        key += s->name + "=" + std::to_string((uintptr_t)s->type) + ":" + const_key(s->cv) + ";";
      }
      auto [it, fresh] = instance_by_values_.emplace(key, (int)u);
      if (fresh || u < from || it->second == (int)u) continue;
      redirect[m.scope] = prog_.modules[(size_t)it->second].scope;
      merged_units_.insert((int)u);
    }
    if (redirect.empty()) return;
    for (auto& m : prog_.modules)
      if (auto r = redirect.find(m.scope); r != redirect.end()) m.scope = r->second;
    for (auto& sc : prog_.scopes)
      for (Scope*& i : sc->imports)
        if (auto r = redirect.find(i); r != redirect.end()) i = r->second;
    std::set<uint32_t> dead_files;
    for (const auto& f : prog_.files)
      if (merged_units_.count(f.unit)) dead_files.insert(f.id);
    auto dead = [&](SourceLoc loc) { return dead_files.count(loc.file) != 0; };
    std::erase_if(global_order_, [&](Symbol* s) { return dead(s->loc); });
    std::erase_if(top_directives_, [&](const auto& d) { return dead(d.first->loc); });
    std::erase_if(context_additions_, [&](const auto& d) { return dead(d.first->loc); });
  }

  // The top-level directives from index `from` on that have not run yet
  // (#run,stallable ones into stallable_, when allowed). Code a #run adds is
  // compiled (and its own directives run) right after it.
  bool top_run_ = false;  // in a top-level #run (it may add code to the program)
  void run_top_directives(size_t from, bool stallable_allowed) {
    for (size_t i = from; i < top_directives_.size(); ++i) {
      auto [stmt, sc] = top_directives_[i];
      if (!directives_run_.insert(stmt).second) continue;
      auto* d = static_cast<DirectiveExpr*>(static_cast<ExprStmt*>(stmt)->expr);
      if (d->name == "run" && d->stallable) {
        if (!stallable_allowed) fail(d->loc, "#run,stallable cannot be added by add_build_string or add_build_file");
        stallable_.push_back({stmt, sc});
        continue;
      }
      scope_ = sc;
      bool was = top_run_;
      top_run_ = d->name == "run";
      attempt([&] { check_directive_stmt(stmt); }, [] {});
      top_run_ = was;
      if (!build_strings_.empty() && !in_stallable_) compile_build_strings(false);
    }
  }
  // The end of checking: the procedure bodies not checked yet, and main.
  bool program_finished_ = false;
  void finish_program() {
    finish_checking();
    if (program_finished_) return;
    program_finished_ = true;
    // `main` is optional (an object may be a library); when present it becomes
    // the program entry point.
    auto it = global_->syms.find("main");
    if (it == global_->syms.end()) {
      if (opts_.require_main) fail(SourceLoc{}, "no 'main' procedure found");
    } else {
      Symbol* m = it->second;
      if (m->kind != SymKind::Proc) fail(m->loc, "'main' must be a procedure");
      if (!m->type->params.empty() || !m->type->returns.empty())
        fail(m->loc, "'main' must take no arguments and return nothing: main :: () { ... }");
      prog_.main_proc = m->proc;
    }
    if (Symbol* a = preload_->syms.at("__command_line_arguments"); a->state == Symbol::State::Resolved)
      prog_.command_line_arguments = a;
  }

 private:
  AstContext& ast_;
  SourceManager& sm_;
  TypeTable& T;
  Program& prog_;
  SemaOptions opts_;

  Scope* universe_ = nullptr;
  Scope* global_ = nullptr;
  Scope* scope_ = nullptr;
  ProcLit* proc_ = nullptr;
  std::vector<Stmt*> loops_;
  int defer_depth_ = 0;
  // typecheck_code: the checked Code values, and (while one is checked) the
  // types of the nodes the checker replaced.
  std::unordered_map<int64_t, std::unique_ptr<TypedCode>> typed_codes_;
  std::unordered_map<const Node*, Type*>* replaced_types_ = nullptr;
  bool speculative_ = false;  // checking for typecheck_code: #run is typed but not run
  // Metaprogramming: the #expand macros being expanded (innermost last) and
  // the #code values (ids are index + 1).
  std::vector<MacroCtx> macros_;
  std::unordered_map<Type*, ProcLit*> initializers_;  // initializer_of(T)
  Type* result_hint_ = nullptr;  // the type the result of the call being resolved is expected to have
  std::unordered_set<Symbol*> constant_macro_params_;  // macro parameters given a constant: is_constant() is true
  int next_macro_id_ = 0;
  std::vector<CodeEntry> codes_;
  static constexpr size_t kMaxMacroDepth = 100;

  std::vector<Symbol*> global_order_;
  std::vector<std::pair<Stmt*, Scope*>> top_directives_;
  std::map<std::pair<Scope*, uint32_t>, Scope*> file_scopes_;  // (unit scope, file) -> the file's scope
  Scope* cur_file_scope_ = nullptr;  // collect: the file scope of nested statements
  Type* lambda_hint_ = nullptr;      // define_proc: the procedure type a short lambda is used as
  bool lambda_hint_results_ = true;  // ... including its results (else they are inferred)
  // The Preload (preload.jai): its declarations are resolved only when used.
  Scope* preload_ = nullptr;
  Scope* scalar_ = nullptr;         // scalar.jai: min, max and abs, shared by Basic, Math and the Preload
  Scope* core_ = nullptr;           // core.jai: For_Flags, Type_Info and the Type_Info_* structs
  Type* for_flags_t_ = nullptr;     // For_Flags
  Type* source_loc_t_ = nullptr;    // Source_Code_Location
  bool in_param_default_ = false;   // checking a parameter's default value (#caller_location is allowed)
  // Backtick declarations nested inside a macro body (e.g. `it in a
  // for_expansion's loop): Code from the caller inserted where they are
  // visible sees them.
  std::vector<std::pair<int, Symbol*>> nested_backticks_;  // (macro id, symbol)
  // `remove` targets: the loops being checked (innermost last). A for over
  // a value with a for_expansion has `inserts_depth`: the #insert (remove = ...)
  // that inserted its body comes after it in removes_.
  struct RemoveTarget {
    For* loop;
    bool expanded;
    size_t inserts_depth;
  };
  std::vector<RemoveTarget> remove_targets_;
  std::unordered_map<const Block*, For*> for_bodies_;  // the body Code of a for over a for_expansion -> the loop
  // While a for_expansion's #insert of a loop's body is checked: the loop, and
  // the loop of the macro around that #insert (null if none), which `continue x` continues.
  std::vector<std::pair<For*, Stmt*>> body_insert_loops_;
  struct InsertRemove {
    Block* code;
    Context ctx;  // where the #insert is (the macro's context)
    bool in_run_operand;
  };
  std::vector<InsertRemove> insert_removes_;
  // `#insert (break = ..., continue = ...) body;` being checked: the code, where
  // the #insert is, and how many loops were around it there (a break or
  // continue at that depth is the inserted loop body's own).
  struct InsertJumps {
    Block* break_code;
    Block* continue_code;
    Context ctx;
    bool in_run_operand;
    size_t loops_depth;
    For* loop;  // the for whose body is inserted (null for other Code)
  };
  std::vector<InsertJumps> insert_jumps_;
  // Set while a for_expansion call is being checked: the loop and its iterator names.
  For* pending_for_ = nullptr;
  std::unordered_map<For*, MacroExpansion*> for_expansions_;  // a for over a value -> its expansion
  Symbol* context_sym_ = nullptr;   // `context`
  bool lazy_collect_ = false;       // collecting the Preload: declarations are not resolved eagerly
  // Error recovery (an ErrorSink installed): the recovery points (each global
  // declaration, top-level directive, struct layout, procedure body and
  // statement) report an error and go on, unless they are inside a try of
  // their own (no_recover_depth() > 0), whose catch must see the error (to try
  // another overload, or to add a note such as "in the expansion of macro").
  struct NoRecover {
    explicit NoRecover(Checker&) { ++no_recover_depth(); }
    ~NoRecover() { --no_recover_depth(); }
  };
  bool recovering() const { return error_sink() && no_recover_depth() == 0; }
  // Runs f as a recovery point: an error is reported (a Poisoned one, from a
  // declaration that failed before, is not), the checker's state is restored,
  // and on_error runs. Without recovery, f just runs.
  template <typename F, typename G>
  bool attempt(F f, G on_error) {
    if (!recovering()) {
      f();
      return true;
    }
    Context ctx = save();
    bool in_run_operand = in_run_operand_;
    try {
      f();
      return true;
    } catch (const Poisoned&) {
    } catch (const CompileError& e) {
      error_sink()->report(e);
    }
    restore(ctx);
    in_run_operand_ = in_run_operand;
    on_error();
    return false;
  }
  // A statement or declaration that failed: its names, poisoned in `sc`.
  void poison_names(Decl* d, Scope* sc) {
    for (auto& n : d->names) {
      if (n.name.empty()) continue;
      auto it = sc->syms.find(n.name);
      Symbol* sym = it != sc->syms.end() ? it->second : declare(sc, n.name, SymKind::Var, n.loc);
      if (!sym->owner && !sym->is_global) sym->owner = sc->proc;  // (a local of the procedure, not of an outer one)
      sym->poisoned = true;
      sym->state = Symbol::State::Resolved;
    }
  }
  int collect_unit_ = -1;           // the unit (prog_.modules) whose top level is being collected
  std::set<int> units_with_params_; // units whose #module_parameters were declared
  std::map<int, std::vector<Symbol*>> unit_params_;  // a unit's module parameters (constants)
  std::map<std::string, int> instance_by_values_;    // a module's name and parameter values -> its instance
  std::set<int> merged_units_;                       // instances that are another one with the same values
  bool context_ready_ = false;
  bool context_resolving_ = false;
  Type* context_type_ = nullptr;
  std::vector<std::pair<Decl*, Scope*>> context_additions_;  // #add_context members
  int push_depth_ = 0;  // push_context blocks around the code being checked (in the current procedure)
  std::vector<ProcLit*> pending_;
  std::unordered_map<Type*, std::pair<StructDef*, Scope*>> struct_defs_;
  std::vector<Type*> all_structs_;
  std::unordered_set<std::string> libs_seen_;
  // gather_procs: how far each candidate is from the use (its own scopes
  // before their imports before outer scopes); equally good overloads are
  // decided in favor of the nearest.
  std::unordered_map<Symbol*, int> proc_distance_;

  // Compile-time execution. Code checked for #run only (the operand of a #run,
  // and the bodies of procedures that only #run calls) is in compile-time
  // mode: the procedures it uses are checked but not registered for code
  // generation. Inside the body of an unregistered procedure (`comptime_owner_`)
  // their registration is deferred until that procedure is registered, which
  // happens if runtime code uses it too.
  Interpreter interp_;
  bool comptime_ = false;
  ProcLit* comptime_owner_ = nullptr;
  bool in_run_operand_ = false;  // checking the expression of a #run itself
  std::unordered_map<ProcLit*, std::vector<ProcLit*>> deferred_regs_;

  struct ComptimeMode {
    Checker& c;
    bool comptime;
    ProcLit* owner;
    bool in_operand;
    ComptimeMode(Checker& ch, bool ct, ProcLit* own, bool operand)
        : c(ch), comptime(ch.comptime_), owner(ch.comptime_owner_), in_operand(ch.in_run_operand_) {
      c.comptime_ = ct;
      c.comptime_owner_ = own;
      c.in_run_operand_ = operand;
    }
    ~ComptimeMode() {
      c.comptime_ = comptime;
      c.comptime_owner_ = owner;
      c.in_run_operand_ = in_operand;
    }
  };

  // Registers `p` for body checking and code generation, with the procedures
  // its body needed while it was checked for compile-time execution only.
  void register_proc(ProcLit* p) {
    if (p->registered || p->is_macro) return;  // macros are expanded, never called
    if (p->is_compiler) compiler_proc_used(p, use_loc_.file ? use_loc_ : p->loc);
    p->registered = true;
    prog_.procs.push_back(p);
    if (p->body) pending_.push_back(p);
    auto it = deferred_regs_.find(p);
    if (it == deferred_regs_.end()) return;
    std::vector<ProcLit*> deps = std::move(it->second);
    deferred_regs_.erase(it);
    for (ProcLit* d : deps) register_proc(d);
  }

  // `p` is used by the code being checked.
  // The #run interpreter (never while a template is checked for an editor:
  // its values are Polymorphic_Variables).
  ConstValue interp_run(Expr* e, SourceLoc loc, bool want_value) {
    if (in_template_) fail(loc, "(a template: nothing runs)");
    return interp_.run(e, loc, want_value);
  }

  void want_proc(ProcLit* p) {
    if (p->registered || p->is_macro) return;
    if (!comptime_) return register_proc(p);
    if (comptime_owner_ && comptime_owner_ != p) {
      auto& deps = deferred_regs_[comptime_owner_];
      if (std::find(deps.begin(), deps.end(), p) == deps.end()) deps.push_back(p);
    }
  }

 public:
  // InterpHost: checks a procedure's body before #run executes it.
  void prepare_proc(ProcLit* p) override {
    if (p->has_errors) throw Poisoned{};  // (its errors are reported: the #run is dropped)
    if (p->body_checked || !p->body) return;
    ComptimeMode mode(*this, !p->registered, p, false);
    check_proc_body(p);
    if (p->has_errors) throw Poisoned{};
  }
  void prepare_type(Type* t) override { complete_type(t, SourceLoc{}); }
  Symbol* default_context() override { return prog_.default_context; }
  ProcLit* allocate_proc() override { return prog_.allocate_proc; }
  ProcLit* allocate_aligned_proc() override { return prog_.allocate_aligned_proc; }
  const Program::TypeInfoTypes& type_info_types() override { return prog_.type_info; }
  ProcLit* initializer_for(Type* t) override { return type_has_default(t) ? initializer_proc(t) : nullptr; }
  Type* code_node_type(const std::string& name) override {
    auto it = code_node_types_.find(name);
    if (it == code_node_types_.end())
      throw CompileError(SourceLoc{}, cat("internal error: module Compiler has no type '", name, "'"));
    return it->second;
  }
  void code_syntax(int64_t code, Expr** expr, Block** block, SourceLoc* loc) override {
    const CodeEntry& ce = code_entry(ConstValue::code((i128)code));
    *expr = ce.expr;
    *block = ce.block;
    *loc = ce.loc;
  }
  int64_t make_code(Expr* expr, Block* block, int64_t like) override {
    CodeEntry ce;
    ce.expr = expr;
    ce.block = block;
    if (like > 0 && (size_t)like <= codes_.size()) {
      const CodeEntry& l = codes_[(size_t)like - 1];
      ce.loc = l.loc;
      ce.scope = l.scope;
      ce.macro_id = l.macro_id;
    } else {  // nodes all made by the program: the code means what it means where it is inserted
      ce.loc = expr ? expr->loc : block->loc;
    }
    codes_.push_back(ce);
    return (int64_t)codes_.size();
  }
  AstContext& ast_context() override { return ast_; }

  const TypedCode& typecheck_code(int64_t code) override {
    auto found = typed_codes_.find(code);
    if (found != typed_codes_.end()) return *found->second;
    auto& slot = typed_codes_[code];
    slot = std::make_unique<TypedCode>();
    TypedCode& tc = *slot;
    CodeEntry ce = code_entry(ConstValue::code((i128)code));
    ContextGuard guard(*this);
    ComptimeMode mode(*this, true, nullptr, false);  // (registers nothing for code generation)
    size_t warnings = prog_.warnings.size();
    auto* saved_replaced = replaced_types_;
    replaced_types_ = &tc.replaced;
    bool saved_speculative = speculative_;
    speculative_ = true;
    Scope* base = ce.scope ? ce.scope : global_;
    proc_ = base->proc;
    scope_ = new_scope(base, proc_);
    loops_.clear();
    macros_.clear();
    Context start = save();
    // Each statement on its own: one that does not check leaves the rest checkable.
    auto attempt = [&](auto f) {
      try {
        NoRecover no_recover(*this);  // (errors here are this try's, not a recovery point's)
        f();
      } catch (const CompileError&) {
        restore(start);
      }
    };
    if (ce.expr) {
      Expr* x = clone_expr(ast_, ce.expr, &tc.twins);
      attempt([&] { check(x, nullptr); });
    } else {
      auto* b = static_cast<Block*>(clone_stmt(ast_, ce.block, &tc.twins));
      for (Stmt* st : b->stmts) attempt([&] { check_stmt(st); });
    }
    replaced_types_ = saved_replaced;
    speculative_ = saved_speculative;
    prog_.warnings.resize(warnings);
    return tc;
  }

 private:

  // ------------------------------------------------------------------ scopes

  Scope* new_scope(Scope* parent, ProcLit* proc) {
    prog_.scopes.push_back(std::make_unique<Scope>());
    Scope* s = prog_.scopes.back().get();
    s->parent = parent;
    s->proc = proc;
    return s;
  }

  Symbol* new_symbol(const std::string& name, SymKind k, SourceLoc loc) {
    prog_.symbols.push_back(std::make_unique<Symbol>());
    Symbol* s = prog_.symbols.back().get();
    s->name = name;
    s->kind = k;
    s->loc = loc;
    return s;
  }

  static bool is_proc_decl(const Decl* d, size_t i) {
    return d && d->is_const && d->values.size() == d->names.size() && d->values[i]->kind == NK::ProcLit;
  }
  // `name :: #bake_arguments f(...)`: a procedure once resolved (bake_proc
  // replaces the value with the baked procedure).
  static bool is_bake_decl(const Symbol* s) {
    const Decl* d = s->decl;
    if (!d || !d->is_const || d->values.size() != d->names.size()) return false;
    const Expr* v = d->values[s->decl_index];
    if (v->kind != NK::Directive) return false;
    const std::string& n = static_cast<const DirectiveExpr*>(v)->name;
    return n == "bake_arguments" || n == "bake_constants";
  }

  // Declares a constant from `d` (name `i`); procedures with the same name
  // form an overload set.
  Symbol* declare_const(Scope* sc, Decl* d, size_t i) {
    const std::string& name = d->names[i].name;
    auto it = sc->syms.find(name);
    if (it != sc->syms.end() && is_proc_decl(d, i) && is_proc_decl(it->second->decl, it->second->decl_index)) {
      Symbol* head = it->second;
      Symbol* s = new_symbol(name, SymKind::Const, d->names[i].loc);
      s->scope = sc;
      s->is_global = head->is_global;
      if (head->overloads.empty()) head->overloads.push_back(head);
      head->overloads.push_back(s);
      return s;
    }
    return declare(sc, name, SymKind::Const, d->names[i].loc);
  }

  Symbol* declare(Scope* sc, const std::string& name, SymKind k, SourceLoc loc) {
    if (name == "_") {  // `_, b := f();`: the value is dropped; `_` names nothing
      Symbol* s = new_symbol(name, k, loc);
      s->scope = sc;
      s->owner = proc_;
      return s;
    }
    auto it = sc->syms.find(name);
    if (it != sc->syms.end()) {
      fail(loc, "redeclaration of '", name, "' (previous declaration at ", sm_.describe(it->second->loc), ")");
    }
    Symbol* s = new_symbol(name, k, loc);
    s->scope = sc;
    s->is_global = sc->is_module || sc == universe_;
    sc->syms[name] = s;
    return s;
  }

  Context save() { return Context{scope_, proc_, loops_, defer_depth_, macros_, push_depth_}; }
  void restore(const Context& c) {
    scope_ = c.scope;
    proc_ = c.proc;
    loops_ = c.loops;
    defer_depth_ = c.defer_depth;
    macros_ = c.macros;
    push_depth_ = c.push_depth;
  }

  // Restores the context (and whether a #run expression is being checked)
  // when it goes out of scope.
  struct ContextGuard {
    Checker& c;
    Context ctx;
    bool in_run_operand;
    explicit ContextGuard(Checker& ch) : c(ch), ctx(ch.save()), in_run_operand(ch.in_run_operand_) {}
    ~ContextGuard() {
      c.restore(ctx);
      c.in_run_operand_ = in_run_operand;
    }
  };

  // Runs f; an error from it gets `note` (a line saying where the code came from).
  template <typename F>
  auto with_note(const std::string& note, F f) {
    try {
      NoRecover no_recover(*this);  // (errors here are this try's, not a recovery point's)
      return f();
    } catch (const FinalError&) {
      throw;
    } catch (const CompileError& e) {
      throw CompileError(e.loc, cat(e.what(), "\n    ", note));
    }
  }

  std::string insert_note(SourceLoc at) { return "in code inserted at " + sm_.describe(at); }


  // What a name refers to: a symbol, a member of a `using` variable, or a
  // member of a `using` enum.
  struct Found {
    Symbol* sym = nullptr;
    Symbol* via = nullptr;       // the name is a member of this variable's struct
    Type* enum_type = nullptr;   // the name is a member of this enum
  };

  void check_capture(Symbol* sym, const std::string& name, SourceLoc loc) {
    if (sym->kind == SymKind::Var && !sym->is_global && sym->owner != proc_)
      fail(loc, "cannot use local variable '", name, "' of an enclosing procedure (Jai procedures do not capture)");
  }

  Found find(const std::string& name, SourceLoc loc) {
    Found f = find_from(scope_, name, loc);
    if ((f.sym && f.sym->poisoned) || (f.via && f.via->poisoned)) throw Poisoned{};
    return f;
  }
  void index_usings(Scope* s) {
    if (s->using_indexed >= s->usings.size()) return;
    for (size_t i = s->using_indexed; i < s->usings.size(); ++i) {
      const UsingEntry& u = s->usings[i];
      if (u.var) {
        Type* t = u.var->type->is_pointer() ? u.var->type->elem : u.var->type;
        if (t && t->kind == TypeKind::Struct)
          for (const std::string& n : member_names(t)) s->using_index[n] = i;
      } else if (u.enum_type) {
        for (const auto& m : u.enum_type->members) s->using_index[m.name] = i;
      }
    }
    s->using_indexed = s->usings.size();
  }

  Found find_using(Scope* s, const std::string& name, bool exported_only, SourceLoc loc) {
    Found f;
    if (s->usings.empty()) return f;
    index_usings(s);
    auto it = s->using_index.find(name);
    if (it == s->using_index.end()) return f;
    size_t idx = it->second;
    if (exported_only && !s->usings[idx].exported) {
      // Fallback if an unexported `using` shadowed an earlier exported one.
      bool found = false;
      for (size_t i = idx; i-- > 0;) {
        const UsingEntry& u = s->usings[i];
        if (!u.exported) continue;
        if (u.var) {
          Type* t = u.var->type->is_pointer() ? u.var->type->elem : u.var->type;
          std::vector<int> path;
          if (t->kind == TypeKind::Struct && find_field(t, name, path)) { idx = i; found = true; break; }
        } else if (u.enum_type) {
          for (const auto& m : u.enum_type->members)
            if (m.name == name) { idx = i; found = true; break; }
          if (found) break;
        }
      }
      if (!found) return f;
    }
    const UsingEntry& u = s->usings[idx];
    if (u.var) {
      check_capture(u.var, name, loc);
      f.via = u.var;
    } else {
      f.enum_type = u.enum_type;
    }
    return f;
  }

  Found find_from(Scope* start, const std::string& name, SourceLoc loc) {
    Found f;
    Scope* also = nullptr;
    for (Scope* s = start; s; s = s->parent) {
      if (s->also && !also) also = s->also;
      auto it = s->syms.find(name);
      if (it != s->syms.end()) {
        check_capture(it->second, name, loc);
        f.sym = it->second;
        return f;
      }
      if (Found u = find_using(s, name, /*exported_only=*/false, loc); u.via || u.enum_type) return u;
      for (Scope* im : s->imports) {
        auto jt = im->syms.find(name);
        if (jt != im->syms.end()) {
          if (Symbol* e = exported_sym(jt->second)) {
            f.sym = e;
            return f;
          }
        }
      }
      for (Scope* im : s->imports) {
        if (Found u = find_using(im, name, /*exported_only=*/true, loc); u.via || u.enum_type) return u;
      }
    }
    if (also) return find_from(also, name, loc);
    return f;
  }

  // Every procedure named `name` visible from the current scope (the overloads
  // in each enclosing scope and imported module), and the first built-in with
  // that name. A non-procedure declaration hides the procedures outside it.
  void gather_procs(const std::string& name, std::vector<Symbol*>& procs, Builtin& builtin) {
    proc_distance_.clear();
    int distance = 0;
    auto add = [&](Symbol* s, bool imported = false) {
      if (s->kind == SymKind::Builtin) {
        if (builtin == Builtin::None) builtin = s->builtin;
        return true;
      }
      if (imported && !exported_sym(s)) return true;
      if (!is_proc_decl(s->decl, s->decl_index)) return false;
      for (Symbol* o : s->overloads.empty() ? std::vector<Symbol*>{s} : s->overloads)
        if ((!imported || exported(o)) && std::find(procs.begin(), procs.end(), o) == procs.end()) {
          procs.push_back(o);
          proc_distance_[o] = distance;
        }
      return true;
    };
    for (Scope* sc = scope_; sc; sc = sc->parent) {
      auto it = sc->syms.find(name);
      if (it != sc->syms.end() && !add(it->second)) return;
      ++distance;
      for (Scope* im : sc->imports) {
        auto jt = im->syms.find(name);
        if (jt != im->syms.end()) add(jt->second, /*imported=*/true);
      }
      ++distance;
    }
  }

  // The module scope `e` names, if it is the name of a named import.
  Scope* module_of(Expr* e) {
    if (e->kind != NK::Ident) return nullptr;
    auto* id = static_cast<Ident*>(e);
    Symbol* s = id->sym ? id->sym : find(id->name, id->loc).sym;
    if (!s || !s->decl || !s->decl->is_const) return nullptr;
    resolve(s);
    return s->kind == SymKind::Module ? s->module_scope : nullptr;
  }

  Symbol* module_member(Scope* ms, Member* m) {
    auto it = ms->syms.find(m->name);
    Symbol* s = it == ms->syms.end() ? nullptr : exported_sym(it->second);
    if (!s) fail(m->loc, "module '", static_cast<Ident*>(m->base)->name, "' has no member '", m->name, "'",
                 it == ms->syms.end() ? "" : " that it exports (it is declared after #scope_module or #scope_file)");
    return s;
  }

  Symbol* lookup(const std::string& name, SourceLoc loc) {
    Found f = find(name, loc);
    if (f.sym) return f.sym;
    if (f.via || f.enum_type) fail(loc, "'", name, "' (brought in by 'using') cannot be used here");
    for (Scope* sc = scope_; sc; sc = sc->parent)
      for (Scope* im : sc->imports)
        if (im->syms.count(name))
          fail(loc, "undeclared identifier '", name, "' (an imported module declares it after #scope_module or "
               "#scope_file, so it is private to that module)");
    if (is_basic_name(name)) {
      fail(loc, "undeclared identifier '", name, "' (did you forget #import \"Basic\"?)");
    }
    if (name == "context")
      fail(loc, "the context (context.allocator, context.logger, ...) is not supported yet");
    if (name == "compiler_get_nodes" || name == "Code_Node" || name.rfind("Code_", 0) == 0 ||
        name == "compiler_get_code" || name == "print_expression")
      fail(loc, "undeclared identifier '", name, "' (did you forget #import \"Compiler\" (or \"Program_Print\")?)");
    if (name == "volatile_load" || name == "volatile_store") {
      fail(loc, "undeclared identifier '", name, "' (did you forget #import \"Hardware\"?)");
    }
    if (is_math_name(name)) {
      fail(loc, "undeclared identifier '", name, "' (did you forget #import \"Math\"?)");
    }
    fail(loc, "undeclared identifier '", name, "'");
  }

  // ------------------------------------------------------------------ #location / #caller_location

  // `loc` as a Source_Code_Location constant. Text made by #insert has no file
  // of its own: it reports where it was inserted. Files report an absolute
  // path; the embedded sources keep their names (<Basic>, <core>, ...).
  ConstValue location_value(SourceLoc loc) {
    while (loc.file < sm_.count() && sm_.get(loc.file).origin.line != 0) loc = sm_.get(loc.file).origin;
    std::string path = loc.file < sm_.count() ? sm_.get(loc.file).path : std::string();
    if (!path.empty() && path[0] != '<') {
      std::error_code ec;
      std::filesystem::path abs = std::filesystem::absolute(path, ec);
      if (!ec) path = abs.lexically_normal().string();
    }
    return ConstValue::aggregate({ConstValue::of_string(path), ConstValue::of_int(loc.line), ConstValue::of_int(loc.col)});
  }

  static bool is_caller_location(const Expr* e) {
    return e && e->kind == NK::Directive && static_cast<const DirectiveExpr*>(e)->name == "caller_location";
  }
  static bool is_caller_code(const Expr* e) {
    return e && e->kind == NK::Directive && static_cast<const DirectiveExpr*>(e)->name == "caller_code";
  }

  // The argument a call passes for a `#caller_code` default: the call itself as Code,
  // meaning what it means where the call is.
  Expr* caller_code_of(Call* c) {
    CodeEntry ce;
    ce.expr = clone_expr(ast_, c);
    ce.loc = c->loc;
    ce.scope = scope_;
    ce.macro_id = macros_.empty() ? 0 : macros_.back().id;
    codes_.push_back(ce);
    auto* e = ast_.make<DirectiveExpr>(c->loc, "caller_code", nullptr);
    e->type = T.code_t;
    e->cv = ConstValue::code((i128)codes_.size());
    return e;
  }

  // The argument a call at `loc` passes for a `#caller_location` default.
  Expr* caller_location_at(SourceLoc loc) {
    auto* e = ast_.make<DirectiveExpr>(loc, "caller_location", nullptr);
    e->type = source_loc_t_;
    e->cv = location_value(loc);
    return e;
  }

  // `#location(x)`: where the declaration `x` names is (a procedure, variable,
  // constant, type or module member); any other expression gives its own location.
  Type* check_location(DirectiveExpr* d) {
    Expr* x = d->operand;
    Symbol* sym = nullptr;
    std::string name;
    if (x->kind == NK::Ident) {
      name = static_cast<Ident*>(x)->name;
      Found f = find(name, x->loc);
      if (f.via || f.enum_type) fail(x->loc, "#location: '", name, "' (brought in by 'using') is not a declaration");
      sym = f.sym ? f.sym : lookup(name, x->loc);
    } else if (x->kind == NK::Member && static_cast<Member*>(x)->base) {
      auto* m = static_cast<Member*>(x);
      if (Scope* ms = module_of(m->base)) {
        name = m->name;
        sym = module_member(ms, m);
      }
    }
    // An expression: where it starts (a Binary's own location is its operator).
    Expr* first = x;
    for (;;) {
      if (first->kind == NK::Binary) first = static_cast<Binary*>(first)->lhs;
      else if (first->kind == NK::Index) first = static_cast<Index*>(first)->base;
      else if (first->kind == NK::Call) first = static_cast<Call*>(first)->callee;
      else if (first->kind == NK::Member && static_cast<Member*>(first)->base) first = static_cast<Member*>(first)->base;
      else break;
    }
    SourceLoc at = first->loc;
    if (sym) {
      if (sym->loc.line == 0) fail(x->loc, "#location: '", name, "' is built in and has no source location");
      at = sym->loc;
    }
    d->type = source_loc_t_;
    d->cv = location_value(at);
    return d->type;
  }

  // ------------------------------------------------------------------ setup

  void add_type(Scope* sc, const char* name, Type* t) {
    Symbol* s = declare(sc, name, SymKind::Type, SourceLoc{});
    s->type = T.type_t;
    s->cv = ConstValue::of_type(t);
    s->state = Symbol::State::Resolved;
  }

  void add_builtin(Scope* sc, const char* name, Builtin b) {
    if (sc->syms.count(name)) return;
    Symbol* s = declare(sc, name, SymKind::Builtin, SourceLoc{});
    s->builtin = b;
    s->state = Symbol::State::Resolved;
  }

  void add_const(Scope* sc, const char* name, Type* t, ConstValue cv) {
    if (sc->syms.count(name)) return;
    Symbol* s = declare(sc, name, SymKind::Const, SourceLoc{});
    s->type = t;
    s->cv = std::move(cv);
    s->state = Symbol::State::Resolved;
  }

  void setup_universe() {
    add_type(universe_, "void", T.void_t);
    add_type(universe_, "bool", T.bool_t);
    add_type(universe_, "s8", T.s8);
    add_type(universe_, "s16", T.s16);
    add_type(universe_, "s32", T.s32);
    add_type(universe_, "s64", T.s64);
    add_type(universe_, "u8", T.u8);
    add_type(universe_, "u16", T.u16);
    add_type(universe_, "u32", T.u32);
    add_type(universe_, "u64", T.u64);
    add_type(universe_, "int", T.s64);
    add_type(universe_, "float32", T.f32);
    add_type(universe_, "float64", T.f64);
    add_type(universe_, "float", T.f32);
    add_type(universe_, "string", T.string_t);
    add_type(universe_, "Any", T.any_t);
    add_type(universe_, "Type", T.type_t);
    add_type(universe_, "Code", T.code_t);
    add_builtin(universe_, "size_of", Builtin::SizeOf);
    add_builtin(universe_, "type_of", Builtin::TypeOf);
    add_builtin(universe_, "type_info", Builtin::TypeInfo);
    add_builtin(universe_, "is_constant", Builtin::IsConstant);
    add_builtin(universe_, "initializer_of", Builtin::InitializerOf);
  }

  // ------------------------------------------------------------------ the context (Preload)

  // Parses the Preload into its own scope. Its declarations are only resolved
  // when something uses them; its procedures can use Basic's built-ins and the
  // runtime's raw allocator, which the program does not see.
  void setup_preload() {
    Scope* internals = new_scope(universe_, nullptr);
    internals->is_module = true;
    add_module_builtins(internals, "Basic");
    add_builtin(internals, "__ojay_raw_alloc", Builtin::RawAlloc);
    add_builtin(internals, "__ojay_raw_free", Builtin::RawFree);
    add_builtin(internals, "__ojay_raw_realloc", Builtin::RawRealloc);
    add_builtin(internals, "__ojay_raw_alloc_aligned", Builtin::RawAllocAligned);
    add_builtin(internals, "__ojay_heap_call", Builtin::HeapCall);
    preload_ = new_scope(universe_, nullptr);
    preload_->is_module = true;
    preload_->imports.push_back(internals);
    preload_->imports.push_back(core_);
    std::vector<Stmt*> stmts = parse_source_stmts(ast_, sm_, sm_.add("<preload>", kPreloadSource), true);
    Scope* saved = scope_;
    scope_ = preload_;
    lazy_collect_ = true;
    collect(stmts, true);
    lazy_collect_ = false;
    scope_ = saved;
    context_sym_ = declare(preload_, "context", SymKind::Var, SourceLoc{});
    context_sym_->is_context = true;
    context_sym_->is_global = true;
    context_sym_->state = Symbol::State::Resolved;
  }

  // The part of built-in module `module` that is written in Jai, collected
  // like the Preload: its declarations are only resolved when used. It sees
  // the module's built-ins and the Preload.
  void add_module_source(Scope* sc, const std::string& module) {
    const char* src = module == "Basic" ? kBasicSource : module == "Math" ? kMathSource : nullptr;
    if (!src) return;
    std::vector<Stmt*> stmts = parse_source_stmts(ast_, sm_, sm_.add("<" + module + ">", src), true);
    // (Imported first: a top-level #if is decided while collecting, and may
    // test the target constants, `#if OS == .NONE`.)
    sc->imports.push_back(preload_);
    sc->imports.push_back(core_);
    Scope* saved = scope_;
    scope_ = sc;
    lazy_collect_ = true;
    collect(stmts, true);
    lazy_collect_ = false;
    scope_ = saved;
  }

  Symbol* preload_sym(const char* name) { return preload_->syms.at(name); }

  // min, max and abs (scalar.jai), in a scope of their own. The modules that
  // offer them get the same symbols (add_module_builtins), so importing
  // several of those modules does not make the calls ambiguous.
  void setup_scalar() {
    scalar_ = new_scope(universe_, nullptr);
    scalar_->is_module = true;
    scalar_->imports.push_back(core_);
    std::vector<Stmt*> stmts = parse_source_stmts(ast_, sm_, sm_.add("<Basic>", kScalarSource), true);
    Scope* saved = scope_;
    scope_ = scalar_;
    lazy_collect_ = true;
    collect(stmts, true);
    lazy_collect_ = false;
    scope_ = saved;
  }
  void share_scalar(Scope* sc, const char* name) { sc->syms[name] = scalar_->syms.at(name); }

  // ------------------------------------------------------------------ runtime type information

  // Type_Info and the Type_Info_* structs, visible in every module. They are
  // resolved up front (they are only types: they cost nothing until used),
  // as codegen and the #run interpreter lay out every type's Type_Info with them.
  void setup_type_info() {
    core_ = new_scope(universe_, nullptr);
    core_->is_module = true;
    std::vector<Stmt*> stmts = parse_source_stmts(ast_, sm_, sm_.add("<core>", kCoreSource), true);
    std::string target = "CPU :: CPU_Tag." + opts_.cpu + ";\nOS :: Operating_System_Tag." + opts_.os + ";\n";
    for (Stmt* s : parse_source_stmts(ast_, sm_, sm_.add("<target>", target), true)) stmts.push_back(s);
    Scope* saved = scope_;
    scope_ = core_;
    lazy_collect_ = true;
    collect(stmts, true);
    lazy_collect_ = false;
    // Module Compiler's way into the compiler (compile time only).
    add_builtin(core_, "__ojay_code_to_nodes", Builtin::CodeToNodes);
    add_builtin(core_, "__ojay_nodes_to_code", Builtin::NodesToCode);
    add_builtin(core_, "__ojay_compiler_intercept", Builtin::CompilerIntercept);
    add_builtin(core_, "__ojay_compiler_wait_for_message", Builtin::CompilerWaitForMessage);
    add_builtin(core_, "__ojay_add_build_string", Builtin::AddBuildString);
    add_builtin(core_, "__ojay_workspace_call", Builtin::WorkspaceCall);
    add_builtin(core_, "__ojay_workspace_string", Builtin::WorkspaceString);
    auto get = [&](const char* name) {
      Symbol* sym = core_->syms.at(name);
      resolve(sym);
      Type* t = sym->cv.t;
      complete_type(t, SourceLoc{});
      return t;
    };
    auto& ti = prog_.type_info;
    ti.info = get("Type_Info");
    ti.integer = get("Type_Info_Integer");
    ti.float_ = get("Type_Info_Float");
    ti.pointer = get("Type_Info_Pointer");
    ti.array = get("Type_Info_Array");
    ti.struct_ = get("Type_Info_Struct");
    ti.member = get("Type_Info_Struct_Member");
    ti.enum_ = get("Type_Info_Enum");
    ti.procedure = get("Type_Info_Procedure");
    ti.variant = get("Type_Info_Variant");
    ti.overload_set = get("Type_Info_Overload_Set");
    ti.poly_var = get("Type_Info_Polymorphic_Variable");
    for_flags_t_ = get("For_Flags");
    source_loc_t_ = get("Source_Code_Location");
    scope_ = saved;
  }

  // The types of overload sets and polymorphic type variables: Type values
  // (type_of) describe them, but nothing has them.
  bool only_described(const Type* t) const {
    return t->kind == TypeKind::OverloadSet || (t->kind == TypeKind::PolyVar && !in_template_);
  }
  static constexpr const char* only_described_why = " (only Type values describe it; nothing has it)";

  // Whether t is Type_Info or one of the Type_Info_* structs that start with one.
  bool is_type_info_struct(const Type* t) const {
    const auto& ti = prog_.type_info;
    return t == ti.info || t == ti.integer || t == ti.float_ || t == ti.pointer || t == ti.array ||
           t == ti.struct_ || t == ti.enum_ || t == ti.procedure || t == ti.variant || t == ti.overload_set ||
           t == ti.poly_var;
  }
  bool is_type_info_ptr(const Type* t) const { return t->is_pointer() && is_type_info_struct(t->elem); }

  // The Type_Info_* struct type_info(t) returns for t.
  Type* type_info_struct_for(Type* t) const {
    const auto& ti = prog_.type_info;
    if (t->distinct_of) return ti.variant;
    switch (t->kind) {
      case TypeKind::Int: return ti.integer;
      case TypeKind::Float: return ti.float_;
      case TypeKind::Pointer: case TypeKind::Null: return ti.pointer;
      case TypeKind::Array: return ti.array;
      case TypeKind::Struct: return ti.struct_;
      case TypeKind::Enum: return ti.enum_;
      case TypeKind::Proc: return ti.procedure;
      case TypeKind::OverloadSet: return ti.overload_set;
      case TypeKind::PolyVar: return ti.poly_var;
      default: return ti.info;
    }
  }

  // The program uses the context (or something else of the Preload): from now
  // on allocations go through context.allocator, and code generation needs
  // the default context and __allocate.
  void ensure_context_support() {
    if (context_ready_ || context_resolving_) return;
    context_resolving_ = true;
    prog_.uses_context = true;
    Symbol* ctx = preload_sym("Context");
    resolve(ctx);
    context_type_ = ctx->cv.t;
    context_sym_->type = context_type_;
    Symbol* al = preload_sym("Allocator");
    resolve(al);
    prog_.allocator_type = al->cv.t;
    complete_type(context_type_, SourceLoc{});
    Symbol* dc = preload_sym("__default_context");
    resolve(dc);
    prog_.default_context = dc;
    Symbol* ap = preload_sym("__allocate");
    resolve(ap);
    prog_.allocate_proc = ap->proc;
    context_resolving_ = false;
    context_ready_ = true;
  }

  // New / NewArray of t, whose alignment (#align) may be more than the heap
  // guarantees: allocations go through __allocate_aligned.
  void want_aligned_allocation(Type* t) {
    if (t->align <= T.heap_align() || prog_.allocate_aligned_proc) return;
    Symbol* s = preload_sym("__allocate_aligned");
    resolve(s);
    prog_.allocate_aligned_proc = s->proc;
  }

  Type* allocator_type() {
    ensure_context_support();
    return prog_.allocator_type;
  }

  // Whether the code being checked has a context: everything but #c_call and
  // #no_context procedures, unless inside a push_context.
  bool has_context() const { return !proc_ || !(proc_->c_call || proc_->no_context) || push_depth_ > 0; }

  static std::string proc_desc(const ProcLit* p) { return p->name.empty() ? "<anonymous>" : "'" + p->name + "'"; }
  const char* no_context_why() const { return proc_->c_call ? "#c_call" : "#no_context"; }

  // `what` needs a context.
  void require_context(SourceLoc loc, const std::string& what) {
    if (has_context()) return;
    fail(loc, what, " needs a context, but ", no_context_why(), " procedure ", proc_desc(proc_),
         " has none (give it one with push_context)");
  }

  // `context`
  Type* check_context_ident(Ident* id) {
    ensure_context_support();
    if (!proc_ && !in_run_operand_) fail(id->loc, "'context' only exists inside procedures");
    if (!has_context())
      fail(id->loc, "cannot use 'context' in ", no_context_why(), " procedure ", proc_desc(proc_),
           ": it has no context (give it one with push_context)");
    complete_type(context_type_, id->loc);
    return context_type_;
  }

  void check_push_context(PushContext* pc) {
    ensure_context_support();
    if (!proc_) fail(pc->loc, "push_context is only allowed inside a procedure");
    Type* t = check_rv(pc->ctx, context_type_);
    if (t != context_type_)
      fail(pc->ctx->loc, "push_context needs a value of type Context, not ", type_name(t));
    ++push_depth_;
    check_block(pc->body);
    --push_depth_;
  }

  // The allocator argument of an allocating built-in.
  void set_allocator_arg(Call* c, Expr* a) {
    if (!a) return;
    check_value(a, allocator_type());
    c->allocator = a;
  }

  static bool is_basic_name(const std::string& n) {
    static const std::unordered_set<std::string> names = {
        "print", "sprint", "tprint", "write_string", "alloc", "free", "realloc", "New", "NewArray",
        "array_add", "array_free", "array_reset", "assert", "exit", "memcpy", "memset", "min", "max",
        "to_c_string", "get_command_line_arguments", "array_reserve", "array_resize", "array_copy", "array_find",
        "array_add_if_unique", "array_insert_at", "array_ordered_remove_by_index", "array_unordered_remove_by_index",
        "array_ordered_remove_by_value", "array_unordered_remove_by_value", "array_view", "peek", "peek_pointer",
        "pop", "swap", "c_style_strlen", "to_string", "alloc_string", "copy_string", "compare", "is_digit",
        "is_alpha", "is_alnum", "is_space", "String_Builder", "init_string_builder", "append", "print_to_builder",
        "builder_string_length", "builder_to_string", "free_buffers", "log_error"};
    return names.count(n) > 0;
  }
  static bool is_math_name(const std::string& n) {
    static const std::unordered_set<std::string> names = {
        "sqrt", "sin", "cos", "tan", "atan2", "pow", "floor", "ceil", "round", "exp", "log", "abs",
        "PI", "TAU", "S8_MIN", "S8_MAX", "S16_MIN", "S16_MAX", "S32_MIN", "S32_MAX", "S64_MIN",
        "S64_MAX", "U8_MAX", "U16_MAX", "U32_MAX", "U64_MAX", "FLOAT32_MAX", "FLOAT64_MAX", "PI64", "TAU64",
        "clamp", "lerp", "Vector2", "Vector3", "Vector4", "make_vector2", "make_vector3", "make_vector4", "dot",
        "cross", "length", "length_squared", "distance", "normalize"};
    return names.count(n) > 0;
  }

  void add_module_builtins(Scope* sc, const std::string& module) {
    auto limits = [&] {
      add_const(sc, "S8_MIN", T.untyped_int, ConstValue::of_int(INT8_MIN));
      add_const(sc, "S8_MAX", T.untyped_int, ConstValue::of_int(INT8_MAX));
      add_const(sc, "S16_MIN", T.untyped_int, ConstValue::of_int(INT16_MIN));
      add_const(sc, "S16_MAX", T.untyped_int, ConstValue::of_int(INT16_MAX));
      add_const(sc, "S32_MIN", T.untyped_int, ConstValue::of_int(INT32_MIN));
      add_const(sc, "S32_MAX", T.untyped_int, ConstValue::of_int(INT32_MAX));
      add_const(sc, "S64_MIN", T.untyped_int, ConstValue::of_int(INT64_MIN));
      add_const(sc, "S64_MAX", T.untyped_int, ConstValue::of_int(INT64_MAX));
      add_const(sc, "U8_MAX", T.untyped_int, ConstValue::of_int(UINT8_MAX));
      add_const(sc, "U16_MAX", T.untyped_int, ConstValue::of_int(UINT16_MAX));
      add_const(sc, "U32_MAX", T.untyped_int, ConstValue::of_int(UINT32_MAX));
      add_const(sc, "U64_MAX", T.untyped_int, ConstValue::of_int((i128)UINT64_MAX));
    };
    if (module == "Basic") {
      add_builtin(sc, "print", Builtin::Print);
      add_builtin(sc, "sprint", Builtin::Sprint);
      add_builtin(sc, "tprint", Builtin::Sprint);
      add_builtin(sc, "write_string", Builtin::WriteString);
      add_builtin(sc, "alloc", Builtin::Alloc);
      add_builtin(sc, "free", Builtin::Free);
      add_builtin(sc, "realloc", Builtin::Realloc);
      add_builtin(sc, "New", Builtin::New);
      add_builtin(sc, "NewArray", Builtin::NewArray);
      add_builtin(sc, "array_add", Builtin::ArrayAdd);
      add_builtin(sc, "array_reserve", Builtin::ArrayReserve);
      add_builtin(sc, "array_free", Builtin::ArrayFree);
      add_builtin(sc, "array_reset", Builtin::ArrayReset);
      add_builtin(sc, "assert", Builtin::Assert);
      add_builtin(sc, "exit", Builtin::Exit);
      add_builtin(sc, "memcpy", Builtin::Memcpy);
      add_builtin(sc, "memset", Builtin::Memset);
      share_scalar(sc, "min");
      share_scalar(sc, "max");
      add_builtin(sc, "to_c_string", Builtin::ToCString);
      add_builtin(sc, "get_command_line_arguments", Builtin::CommandLineArguments);
      limits();
    } else if (module == "Hardware") {
      add_builtin(sc, "volatile_load", Builtin::VolatileLoad);
      add_builtin(sc, "volatile_store", Builtin::VolatileStore);
    } else if (module == "Math") {
      add_builtin(sc, "sqrt", Builtin::Sqrt);
      add_builtin(sc, "sin", Builtin::Sin);
      add_builtin(sc, "cos", Builtin::Cos);
      add_builtin(sc, "tan", Builtin::Tan);
      add_builtin(sc, "atan2", Builtin::Atan2);
      add_builtin(sc, "pow", Builtin::Pow);
      add_builtin(sc, "floor", Builtin::Floor);
      add_builtin(sc, "ceil", Builtin::Ceil);
      add_builtin(sc, "round", Builtin::Round);
      add_builtin(sc, "exp", Builtin::Exp);
      add_builtin(sc, "log", Builtin::Log);
      share_scalar(sc, "abs");
      share_scalar(sc, "min");
      share_scalar(sc, "max");
      add_const(sc, "PI", T.untyped_float, ConstValue::of_float(3.14159265358979323846));
      add_const(sc, "TAU", T.untyped_float, ConstValue::of_float(6.28318530717958647692));
      add_const(sc, "FLOAT32_MAX", T.untyped_float, ConstValue::of_float(3.40282346638528859812e+38));
      add_const(sc, "FLOAT64_MAX", T.untyped_float, ConstValue::of_float(1.79769313486231570815e+308));
      limits();
    }
  }

  // ------------------------------------------------------------------ collection

  // The scope of a file's top level (`#scope_file` declarations), inside the
  // current unit's scope. Every top-level declaration is resolved in its
  // file's scope, so it sees the file's private declarations; the others are
  // in the unit's scope. The Preload and the built-in modules have none.
  Scope* file_scope_for(uint32_t file) {
    if (lazy_collect_) return scope_;
    Scope*& fs = file_scopes_[{scope_, file}];
    if (!fs) {
      fs = new_scope(scope_, nullptr);
      fs->is_module = true;
    }
    return fs;
  }

  static void set_vis(Stmt* s, ScopeVis vis) {
    s->vis = vis;
    if (s->kind == NK::StaticIf) {
      auto* si = static_cast<StaticIf*>(s);
      for (Stmt* x : si->then_s) set_vis(x, vis);
      for (Stmt* x : si->else_s) set_vis(x, vis);
    }
  }

  // Whether a declaration of an imported module is visible to the importer
  // (not #scope_module or #scope_file).
  static bool exported(const Symbol* s) { return !s->decl || s->decl->vis == ScopeVis::Export; }

  // Symbol `s` (from an imported module's table), or the first exported
  // procedure of its overload set when `s` itself is not exported.
  static Symbol* exported_sym(Symbol* s) {
    if (exported(s)) return s;
    for (Symbol* o : s->overloads)
      if (exported(o)) return o;
    return nullptr;
  }

  // `nested`: statements of a taken #if branch or a top-level #insert, which
  // belong to the file of the statement that made them (cur_file_scope_).
  // `#module_parameters (A := 1, B: int = 2) (C := false);`: constants of the
  // module, given by the import that made this instance (else their defaults),
  // and the program parameters, given by the main program.
  void declare_module_parameters(ModuleParams* mp) {
    if (collect_unit_ <= 0) fail(mp->loc, "#module_parameters is only allowed in a module");
    ModuleUnit& u = prog_.modules[(size_t)collect_unit_];
    if (!units_with_params_.insert(collect_unit_).second) fail(mp->loc, "a module can only have one #module_parameters");
    auto declare_list = [&](std::vector<Decl*>& params, const std::vector<ImportArg>* args, int importer,
                            const char* what) {
      if (args)
        for (const ImportArg& a : *args) {
          bool found = false;
          for (Decl* p : params) found |= p->names[0].name == a.name;
          if (!found)
            fail(a.loc, "'", a.name, "' is not one of module \"", u.name, "\"'s ", what, " (#module_parameters at ",
                 sm_.get(mp->loc.file).path, ":", mp->loc.line, ")");
        }
      std::vector<Stmt*> decls;
      for (Decl* p : params) {
        const ImportArg* given = nullptr;
        if (args)
          for (const ImportArg& a : *args)
            if (a.name == p->names[0].name) given = &a;
        auto* c = ast_.make<Decl>(p->loc);
        c->names = p->names;
        c->is_const = true;
        c->type_expr = p->type_expr;
        if (given) {
          auto* v = ast_.make<DirectiveExpr>(given->loc, "module_argument", given->value);
          v->arg_unit = importer;
          c->values.push_back(v);
        } else if (!p->values.empty()) {
          c->values.push_back(p->values[0]);
        } else {
          fail(p->loc, "module parameter '", p->names[0].name, "' has no default value, and the #import of \"", u.name,
               "\" does not give it one");
        }
        decls.push_back(c);
      }
      collect(decls, false);
      if (&params == &mp->module)
        for (Stmt* s : decls)
          for (Symbol* sym : static_cast<Decl*>(s)->syms) unit_params_[collect_unit_].push_back(sym);
    };
    if (!mp->block.empty()) collect(mp->block, false);
    declare_list(mp->module, u.args ? &u.args->module : nullptr, u.importer, "module parameters");
    auto pp = prog_.program_params.find(u.name);
    declare_list(mp->program, pp != prog_.program_params.end() ? &pp->second->program : nullptr, 0,
                 "program parameters (the second list of #module_parameters)");
  }

  // An import gave arguments to a module that has no #module_parameters.
  void check_module_arguments_used(int unit) {
    if (unit <= 0 || units_with_params_.count(unit)) return;
    ModuleUnit& u = prog_.modules[(size_t)unit];
    if (u.args && !u.args->module.empty())
      fail(u.args->module[0].loc, "module \"", u.name, "\" has no #module_parameters");
    auto pp = prog_.program_params.find(u.name);
    if (pp != prog_.program_params.end())
      fail(pp->second->program[0].loc, "module \"", u.name, "\" has no #module_parameters");
  }

  void collect(const std::vector<Stmt*>& stmts, bool nested) {
    std::vector<std::pair<StaticIf*, Scope*>> static_ifs;
    std::vector<std::pair<UsingStmt*, Scope*>> top_usings;
    std::vector<std::pair<Insert*, Scope*>> inserts;
    for (Stmt* s : stmts) {
      Scope* fs = lazy_collect_ ? scope_ : nested ? cur_file_scope_ : file_scope_for(s->loc.file);
      switch (s->kind) {
        case NK::Decl: {
          auto* d = static_cast<Decl*>(s);
          d->is_global = true;
          if (d->add_context) {  // a member of Context, added when Context is laid out
            if (context_type_ && context_type_->layout_state != Type::LayoutState::None)
              fail(d->loc, "#add_context after Context has been used (by #run code that ran earlier)");
            context_additions_.push_back({d, fs});
            break;
          }
          Scope* into = d->vis == ScopeVis::File ? fs : scope_;
          for (size_t i = 0; i < d->names.size(); ++i) {
            Symbol* sym = d->is_const ? declare_const(into, d, i)
                                      : declare(into, d->names[i].name, SymKind::Var, d->names[i].loc);
            sym->scope = fs;  // resolved in its file's scope
            sym->decl = d;
            sym->decl_index = (int)i;
            sym->is_global = true;
            d->syms.push_back(sym);
            if (!lazy_collect_) global_order_.push_back(sym);
          }
          break;
        }
        case NK::Import: {
          Scope* m = prog_.modules.at(static_cast<Import*>(s)->module_id).scope;
          if (m != scope_ && std::find(scope_->imports.begin(), scope_->imports.end(), m) == scope_->imports.end())
            scope_->imports.push_back(m);
          break;
        }
        case NK::ModuleParams:
          declare_module_parameters(static_cast<ModuleParams*>(s));
          break;
        case NK::Load:  // read by the driver; under an #if its statements are here
          if (!static_cast<Load*>(s)->stmts.empty()) collect(static_cast<Load*>(s)->stmts, false);
          break;
        case NK::StaticIf:
          static_ifs.push_back({static_cast<StaticIf*>(s), fs});
          break;
        case NK::Using:  // `using x;` at top level: once the unit's declarations are known
          top_usings.push_back({static_cast<UsingStmt*>(s), fs});
          break;
        case NK::Insert:
          inserts.push_back({static_cast<Insert*>(s), fs});
          break;
        case NK::ExprStmt:
          if (static_cast<ExprStmt*>(s)->expr->kind == NK::Directive) {
            top_directives_.push_back({s, fs});
            break;
          }
          fail(s->loc, "only declarations are allowed at top level");
        default:
          fail(s->loc, "only declarations are allowed at top level");
      }
    }
    Scope* unit = scope_;
    Scope* saved_fs = cur_file_scope_;
    for (auto [si, fs] : static_ifs) {
      scope_ = fs;
      bool taken = eval_static_cond(si->cond);
      scope_ = unit;
      si->taken = taken ? 1 : 0;
      cur_file_scope_ = fs;
      collect(taken ? si->then_s : si->else_s, true);
      cur_file_scope_ = saved_fs;
    }
    // Top-level #insert: declarations made at compile time. They are
    // evaluated once the unit's own declarations are known.
    for (auto [ins, fs] : inserts) {
      scope_ = fs;
      ConstValue v = insert_operand(ins->operand);
      scope_ = unit;
      auto* blk = ast_.make<Block>(ins->loc);
      ins->result = blk;
      with_note(insert_note(ins->loc), [&] {
        if (v.kind == ConstValue::String) {
          blk->stmts = parse_source_stmts(ast_, sm_, insert_source(v.s, ins->loc), true);
        } else {
          const CodeEntry& c = code_entry(v);
          if (!c.block) fail(c.loc, "only a #code block of declarations can be inserted at top level");
          blk->stmts = static_cast<Block*>(clone_stmt(ast_, c.block))->stmts;
        }
        for (Stmt* x : blk->stmts) {
          if (x->kind == NK::Decl) static_cast<Decl*>(x)->is_global = true;
          set_vis(x, ins->vis);  // the #scope_* of the #insert
        }
        cur_file_scope_ = fs;
        collect(blk->stmts, true);
        cur_file_scope_ = saved_fs;
        return 0;
      });
    }
    // A top-level `using` applies to the whole unit (its file with #scope_file);
    // under #scope_export it is also visible to importers of this module.
    for (auto [u, fs] : top_usings) {
      ContextGuard guard(*this);
      scope_ = fs;
      cur_file_scope_ = fs;
      Scope* into = u->vis == ScopeVis::File ? fs : unit;
      size_t before = fs->usings.size();
      check_using(u);
      cur_file_scope_ = saved_fs;
      if (fs->usings.size() > before) {
        UsingEntry entry = fs->usings.back();
        entry.exported = u->vis == ScopeVis::Export;
        if (into != fs) {
          fs->usings.pop_back();
          fs->using_index.clear();
          fs->using_indexed = 0;
          into->usings.push_back(entry);
        } else {
          fs->usings.back().exported = entry.exported;
        }
      }
    }
  }

  // A #if condition: a constant bool, or a number or enum (`#if flags & .REVERSE`) that is not zero.
  bool eval_static_cond(Expr*& cond) {
    Type* t = check_value(cond, nullptr);
    // A constant procedure (`#if table.given_hash_function`): true; null: false.
    if ((t->is_proc() || t->is_pointer() || t->kind == TypeKind::Null) && cond->is_const()) {
      if (cond->cv.kind == ConstValue::Null) return false;
      if (cond->cv.kind == ConstValue::Proc || cond->cv.kind == ConstValue::Address) return cond->cv.i != 0 || cond->cv.proc;
    }
    if (t->is_untyped() || t->kind == TypeKind::Int || t->kind == TypeKind::Enum) {
      if (cond->is_const() && cond->cv.kind == ConstValue::Int) return cond->cv.i != 0;
    } else {
      coerce(cond, T.bool_t);
    }
    if (!cond->is_const() || cond->cv.kind != ConstValue::Bool)
      fail(cond->loc, "#if condition must be a compile-time constant (a bool, number or enum)");
    return cond->cv.b;
  }

  // `#assert cond;` and `#run expr;` statements (at top level or in a body).
  void check_directive_stmt(Stmt* s) {
    auto* d = static_cast<DirectiveExpr*>(static_cast<ExprStmt*>(s)->expr);
    if (d->name == "run") {
      check_run(d, nullptr, /*statement=*/true);
      return;
    }
    if (d->name != "assert") fail(d->loc, "#", d->name, " is not supported as a statement yet");
    check_value(d->operand, T.bool_t);
    if (!d->operand->is_const()) fail(d->loc, "#assert condition must be a compile-time constant");
    if (!d->operand->cv.b) {
      std::string msg;
      if (d->message) {
        check_value(d->message, T.string_t);
        if (d->message->is_const() && d->message->cv.kind == ConstValue::String) msg = d->message->cv.s;
      }
      fail(d->loc, "#assert failed", msg.empty() ? "" : ": ", msg);
    }
  }

  // `#run expr`: checks `expr` for compile-time execution and evaluates it.
  // As an expression, the result becomes the constant value of the #run; as
  // a statement, it is run for its side effects and its value is discarded.
  Type* check_run(DirectiveExpr* d, Type* hint, bool statement) {
    if (d->host && !host_mode_ && !host_is_target()) return check_host_run(d, hint, statement);
    Type* t;
    {
      ComptimeMode mode(*this, true, nullptr, true);
      if (statement) {
        t = check(d->operand, nullptr);
        if (t->is_untyped()) default_untyped(d->operand);
      } else {
        t = check_rv(d->operand, hint);
      }
    }
    if (speculative_) {  // (typecheck_code: typed, not run; as an expression it has no value)
      if (statement) d->type = T.void_t;
      return statement ? T.void_t : t;
    }
    if (statement) {
      if (!d->operand->is_const()) interp_run(d->operand, d->loc, false);
      d->type = T.void_t;
      return T.void_t;
    }
    if (d->operand->is_const()) {  // nothing to execute: `#run 1 + 2`
      d->cv = d->operand->cv;
      return t;
    }
    complete_type(t, d->loc);
    d->cv = interp_run(d->operand, d->loc, true);
    want_const_procs(d->cv);
    if (d->cv.kind == ConstValue::None) fail(d->loc, "#run expression does not produce a value");
    return t;
  }


  // ------------------------------------------------------------------ #run,host

  // `#run,host expr`: checked and run in a second check of the program (a
  // HostSide), made with the host's settings: its CPU and OS, and its own
  // type table laid out for the host's pointer size. Where host and target
  // are the same it is a plain #run. The host's check sees the program's
  // declarations (top-level #if decided for the host) but checks only what
  // the code reaches; the result comes back by value when the target has the
  // same type (numbers, bools, strings, enums, and fixed arrays and structs
  // of them).
  bool host_mode_ = false;  // this is the host's check
  std::unique_ptr<HostSide> host_;
  std::unordered_map<const Type*, SourceLoc> def_locs_;  // a struct, enum or distinct type -> its definition

  bool host_is_target() const {
    return opts_.cpu == host_cpu() && opts_.os == host_os() && T.target().pointer_size == (int)sizeof(void*);
  }
  static std::string host_note() {
    return cat("in #run,host (checked and run again with the host's settings: CPU .", host_cpu(), ", OS .",
               host_os(), ", ", sizeof(void*), "-byte pointers)");
  }

  HostSide& host_side();

  // The host's check: its scopes and declarations, nothing resolved yet.
  void prepare_host() {
    host_mode_ = true;
    declare_program();
  }
  // The scope a #run,host written at `site` (in the target's sources) is
  // checked in: its file's.
  Scope* host_site_scope(SourceLoc site) {
    SourceLoc l = site;
    for (int guard = 0; guard < 1000; ++guard) {
      for (auto& f : prog_.files)
        if (f.id == l.file) {
          scope_ = prog_.modules[(size_t)f.unit].scope;
          Scope* fs = file_scope_for(l.file);
          return fs;
        }
      if (l.file < sm_.count() && sm_.get(l.file).origin.line != 0) l = sm_.get(l.file).origin;
      else break;
    }
    return global_;
  }
  // Checks the operand `x` (in this host check) and returns its type.
  Type* host_check(Expr*& x, SourceLoc site, Type* hint, bool statement, bool speculative) {
    ContextGuard guard(*this);
    Scope* sc = host_site_scope(site);
    scope_ = sc;
    proc_ = nullptr;
    loops_.clear();
    macros_.clear();
    defer_depth_ = 0;
    push_depth_ = 0;
    bool saved_speculative = speculative_;
    speculative_ = speculative;
    struct Restore {
      bool& b;
      bool v;
      ~Restore() { b = v; }
    } restore_speculative{speculative_, saved_speculative};
    ComptimeMode mode(*this, true, nullptr, true);
    Type* t;
    if (statement) {
      t = check(x, nullptr);
      if (t->is_untyped()) default_untyped(x);
    } else {
      t = check_rv(x, hint);
    }
    return t;
  }
  // Runs the checked operand `x` of type t.
  ConstValue host_eval(Expr* x, SourceLoc loc, Type* t, bool statement) {
    ContextGuard guard(*this);
    if (statement) {
      if (!x->is_const()) interp_run(x, loc, false);
      return ConstValue{};
    }
    if (x->is_const()) return x->cv;
    complete_type(t, loc);
    ConstValue v = interp_run(x, loc, true);
    if (v.kind == ConstValue::None) fail(loc, "#run expression does not produce a value");
    return v;
  }

  Type* check_host_run(DirectiveExpr* d, Type* hint, bool statement) {
    HostSide& h = host_side();
    CloneMap copies;
    Expr* x = clone_expr(host_ast(h), d->operand, &copies);
    Checker& hc = host_checker(h);
    std::string note = host_note();
    Type* ht = with_note(note, [&] { return hc.host_check(x, d->loc, host_hint(h, hint), statement, speculative_); });
    check_host_names(copies);
    Type* tt = statement ? T.void_t : host_type_to_target(hc, ht, d->loc, "");
    if (speculative_) {  // (typecheck_code: typed, not run)
      if (statement) d->type = T.void_t;
      return tt;
    }
    ConstValue v = with_note(note, [&] { return hc.host_eval(x, d->loc, ht, statement); });
    // (The operand stays unchecked here: it is the host's code. It gets the result.)
    d->operand->type = tt;
    if (statement) {
      d->type = T.void_t;
      return T.void_t;
    }
    d->cv = host_value_to_target(v, ht, tt);
    d->operand->cv = d->cv;
    if (!tt->is_untyped()) complete_type(tt, d->loc);
    return tt;
  }

  // The target's hint for a #run,host result, as a host type (scalars only).
  Type* host_hint(HostSide& h, Type* hint);
  AstContext& host_ast(HostSide& h);
  Checker& host_checker(HostSide& h);

  // A name the host's check found outside procedures, which here (where the
  // #run,host is written) means something local: the host would silently use
  // another declaration.
  void check_host_names(const CloneMap& copies) {
    for (auto& [orig, copy] : copies) {
      if (copy->kind != NK::Ident) continue;
      auto* id = static_cast<Ident*>(copy);
      if (!id->sym || !id->sym->is_global) continue;
      Found f;
      try {
        NoRecover no_recover(*this);  // (errors here are this try's, not a recovery point's)
        f = find_from(scope_, id->name, id->loc);
      } catch (const CompileError&) {
        continue;
      }
      if ((f.sym && !f.sym->is_global) || f.via || f.enum_type)
        fail(id->loc, "#run,host cannot use '", id->name, "' here: it is ",
             f.sym ? "declared inside the procedure (or struct)" : "brought in by 'using'",
             ", but #run,host code is checked again with the host's settings and sees only the declarations "
             "outside procedures (there '", id->name, "' is the one at ", sm_.describe(id->sym->loc), ")");
    }
  }

  // Where a type is defined, as (path, line, col): the same in the host's
  // check (which parsed the sources again; built-in sources get new file ids).
  std::tuple<std::string, uint32_t, uint32_t> def_key(SourceLoc l) const {
    return {l.file < sm_.count() ? sm_.get(l.file).path : std::string(), l.line, l.col};
  }
  // The target's type defined where the host's type `ht` is (null if none).
  Type* target_def(Checker& hc, Type* ht) {
    auto it = hc.def_locs_.find(ht);
    if (it == hc.def_locs_.end()) return nullptr;
    auto key = def_key(it->second);
    for (auto& up : prog_.symbols) {
      Symbol* s = up.get();
      if (!s->is_global || !s->decl || !s->decl->is_const || s->name != ht->name) continue;
      if ((size_t)s->decl_index >= s->decl->values.size()) continue;
      if (def_key(s->decl->values[(size_t)s->decl_index]->loc) != key) continue;
      resolve(s);
      if (s->kind == SymKind::Type && s->cv.kind == ConstValue::TypeV) return s->cv.t;
    }
    return nullptr;
  }

  // The target's type for the host's type of a #run,host result (`what`:
  // which part of the result); an error if the value cannot come back.
  Type* host_type_to_target(Checker& hc, Type* ht, SourceLoc loc, const std::string& what) {
    auto no = [&](const std::string& why) -> Type* {
      fail(loc, "#run,host result", what.empty() ? "" : "'s " + what, " has type ", type_name(ht),
           ", which cannot come back from the host (", why, "; only numbers, bools, strings, enums, and fixed "
           "arrays and structs of them can)");
    };
    if (ht->is_poly_source || ht->poly_source) return no("an instance of a polymorphic struct");
    if (ht->distinct_of || ht->kind == TypeKind::Enum || ht->kind == TypeKind::Struct) {
      if (ht->kind == TypeKind::Struct && ht->is_union) return no("a union");
      if (ht->kind == TypeKind::Struct && ht->has_place) return no("a struct with #place members");
      Type* tt = target_def(hc, ht);
      if (!tt)
        return no(cat("the program has no such type: it is declared inside a procedure, or only for the host"));
      if (ht->distinct_of) {
        Type* base = host_type_to_target(hc, ht->distinct_of, loc, what);
        if (tt->distinct_of != base) return no(cat("on the target ", type_name(tt), " is a distinct ", type_name(tt->distinct_of)));
        return tt;
      }
      if (tt->kind != ht->kind) return no(cat("on the target ", type_name(tt), " is not the same kind of type"));
      if (ht->kind == TypeKind::Enum) {
        if (host_type_to_target(hc, ht->elem, loc, what) != tt->elem)
          return no(cat("on the target its base type is ", type_name(tt->elem)));
        return tt;
      }
      hc.complete_type(ht, loc);
      complete_type(tt, loc);
      if (tt->fields.size() != ht->fields.size()) return no("it has other members on the target");
      for (size_t i = 0; i < ht->fields.size(); ++i) {
        const StructField& hf = ht->fields[i];
        const StructField& tf = tt->fields[i];
        std::string sub = what.empty() ? hf.name : what + "." + hf.name;
        if (hf.name != tf.name) return no("it has other members on the target");
        if (hf.type->kind == TypeKind::Void && tf.type->kind == TypeKind::Void) continue;
        if (host_type_to_target(hc, hf.type, loc, sub) != tf.type)
          return no(cat("member ", hf.name, " has type ", type_name(tf.type), " on the target"));
      }
      return tt;
    }
    switch (ht->kind) {
      case TypeKind::UntypedInt: return T.untyped_int;
      case TypeKind::UntypedFloat: return T.untyped_float;
      case TypeKind::Bool: return T.bool_t;
      case TypeKind::Int: return T.int_type(ht->bits, ht->is_signed);
      case TypeKind::Float: return ht->bits == 32 ? T.f32 : T.f64;
      case TypeKind::String: return T.string_t;
      case TypeKind::Array:
        if (ht->is_fixed_array())
          return T.array_of(host_type_to_target(hc, ht->elem, loc, what.empty() ? "items" : what + " items"),
                            ArrayKind::Fixed, ht->count);
        return no("an array view or dynamic array points to memory of the host's run");
      case TypeKind::Pointer: return no("a pointer into the host's compile-time memory");
      case TypeKind::Null: return no("a pointer");
      case TypeKind::Proc: return no("a procedure of the host's check");
      case TypeKind::Any: return no("an Any points to memory of the host's run");
      case TypeKind::TypeT: return no("a Type of the host's check");
      case TypeKind::Code: return no("Code of the host's check");
      default: return no("not a value");
    }
  }

  // A #run,host result `v` (host type ht) as a value of target type tt.
  ConstValue host_value_to_target(const ConstValue& v, Type* ht, Type* tt) {
    ht = const_cast<Type*>(ht->underlying());
    tt = const_cast<Type*>(tt->underlying());
    if (v.kind != ConstValue::Aggregate || !v.elems) return v;
    std::vector<ConstValue> es;
    if (ht->kind == TypeKind::Struct) {
      for (size_t i = 0; i < v.elems->size() && i < ht->fields.size(); ++i)
        es.push_back(ht->fields[i].type->kind == TypeKind::Void
                         ? (*v.elems)[i]
                         : host_value_to_target((*v.elems)[i], ht->fields[i].type, tt->fields[i].type));
    } else if (ht->is_fixed_array()) {
      for (auto& e : *v.elems) es.push_back(host_value_to_target(e, ht->elem, tt->elem));
    } else {
      return v;
    }
    return ConstValue::aggregate(std::move(es));
  }

  // Laying out a struct can register procedures (its constants), and
  // checking a body can make structs: until neither has more to do.
  size_t structs_done_ = 0, pending_done_ = 0;
  void finish_checking() {
    while (structs_done_ < all_structs_.size() || pending_done_ < pending_.size()) {
      for (; structs_done_ < all_structs_.size(); ++structs_done_) complete_struct_recovering(all_structs_[structs_done_]);
      for (; pending_done_ < pending_.size(); ++pending_done_) {
        ProcLit* p = pending_[pending_done_];
        attempt([&] { check_proc_body(p); }, [&] { p->has_errors = true; });
      }
    }
  }
  // A struct whose layout fails is poisoned: laid out as empty, and its uses are dropped.
  void complete_struct_recovering(Type* t) {
    attempt([&] { complete_type(t, SourceLoc{}); }, [&] {
      t->poisoned = true;
      t->layout_state = Type::LayoutState::Done;
    });
  }

  // ------------------------------------------------------------------ the message loop (#run,stallable)

  bool in_stallable_ = false;
  bool intercepting_ = false;
  std::unordered_set<Stmt*> directives_run_;  // the top-level directives run (or kept as message loops)
  struct MessageState {
    bool started = false;
    bool complete = false;
    std::deque<CompilerMessage> queue;
  } message_state_;
  // The backend's progress (SemaOptions::build_target_code / write_output),
  // run from a message loop: 0 nothing yet, 1 the code is built, 2 the
  // PRE_WRITE_EXECUTABLE message is out (the file is written before the next
  // message), 3 written.
  int backend_stage_ = 0;
  struct BuildSource {  // (add_build_string / add_build_file)
    bool is_file;
    std::string text;
    SourceLoc at;
  };
  std::vector<BuildSource> build_strings_;
  int build_string_count_ = 0;

  // The workspaces this program made whose messages it intercepts (in the
  // order compiler_begin_intercept named them), and those of them that gave
  // their COMPLETE message.
  std::vector<int64_t> intercepted_others_;
  std::unordered_set<int64_t> others_complete_;
  size_t next_source_ = 0;  // compiler_wait_for_message takes turns among the intercepted workspaces
  void compiler_intercept(int64_t w, bool on, SourceLoc loc) override {
    if (w == opts_.workspace) {
      if (on && !in_stallable_)
        fail(loc, "compiler_begin_intercept: only a top-level #run,stallable can intercept the compilation of the "
             "current workspace (a workspace made by compiler_create_workspace can be intercepted from any "
             "compile-time code)");
      intercepting_ = on;
      return;
    }
    auto it = std::find(intercepted_others_.begin(), intercepted_others_.end(), w);
    if (on && it != intercepted_others_.end()) return;  // (already)
    std::string e = workspaces(loc).intercept(w, on);
    if (!e.empty()) fail(loc, e);
    if (on) intercepted_others_.push_back(w);
    else if (it != intercepted_others_.end()) intercepted_others_.erase(it);
  }

  // The top-level declarations of the main program and its modules from
  // global_order_[from..].
  std::vector<Symbol*> unit_declarations(size_t from) {
    std::unordered_set<Scope*> units;
    for (auto& m : prog_.modules) units.insert(m.scope);
    std::vector<Symbol*> out;
    for (size_t i = from; i < global_order_.size(); ++i) {
      Symbol* s = global_order_[i];
      bool in_unit = false;  // (a unit's scope, or one of its files' scopes)
      for (Scope* sc = s->scope; sc && !in_unit; sc = sc->parent) in_unit = units.count(sc) > 0;
      if (!in_unit) continue;
      if (s->kind == SymKind::Builtin || s->kind == SymKind::Library || s->kind == SymKind::Module) continue;
      out.push_back(s);
    }
    return out;
  }

  // The procedure bodies checked since the last call.
  std::vector<ProcLit*> checked_bodies_;
  size_t bodies_reported_ = 0;
  std::vector<ProcLit*> new_bodies() {
    std::vector<ProcLit*> out(checked_bodies_.begin() + (long)bodies_reported_, checked_bodies_.end());
    bodies_reported_ = checked_bodies_.size();
    return out;
  }

  // Whether `name` can be found from scope `s` (without resolving anything;
  // names that a `using` may provide count as found).
  bool name_visible(Scope* s, const std::string& name) {
    for (; s; s = s->parent) {
      if (s->syms.count(name) || !s->usings.empty()) return true;
      for (Scope* im : s->imports) {
        auto it = im->syms.find(name);
        if (it != im->syms.end() && exported_sym(it->second)) return true;
      }
      if (s->also && name_visible(s->also, name)) return true;
    }
    return false;
  }

  // Whether every name procedure p's body uses is declared (in the body, as
  // a parameter, or visible where p is): a body that uses names a message
  // loop has not added yet waits for them.
  bool body_ready(ProcLit* p) {
    CloneMap map;
    clone_stmt(ast_, p->body, &map);
    for (Decl* d : p->params) clone_stmt(ast_, d, &map);
    std::unordered_set<std::string> local{"it", "it_index"};
    std::vector<const Ident*> used;
    for (auto& [orig, copy] : map) {
      switch (orig->kind) {
        case NK::Ident: {
          auto* id = static_cast<const Ident*>(orig);
          if (id->poly) local.insert(id->name);
          else if (!id->backtick) used.push_back(id);
          break;
        }
        case NK::Decl:
          for (const DeclName& n : static_cast<const Decl*>(orig)->names) local.insert(n.name);
          break;
        case NK::For:
          local.insert(static_cast<const For*>(orig)->it_name);
          local.insert(static_cast<const For*>(orig)->index_name);
          break;
        default:
          break;
      }
    }
    for (const Ident* id : used)
      if (!local.count(id->name) && !name_visible(p->scope, id->name)) return false;
    return true;
  }

  // Checks the procedure bodies (and lays out the structs) that can be
  // checked now: those whose names are all declared.
  void check_ready_bodies() {
    ContextGuard guard(*this);
    ComptimeMode mode(*this, false, nullptr, false);
    std::vector<MacroCtx> saved_macros = std::move(macros_);
    macros_.clear();
    for (bool progress = true; progress;) {
      progress = false;
      for (; structs_done_ < all_structs_.size(); ++structs_done_) complete_struct_recovering(all_structs_[structs_done_]);
      for (size_t i = pending_done_; i < pending_.size(); ++i) {
        ProcLit* p = pending_[i];
        if (p->body_checked || !body_ready(p)) continue;
        attempt([&] { check_proc_body(p); }, [&] { p->has_errors = true; });
        progress = true;
      }
    }
    macros_ = std::move(saved_macros);
  }

  // The next message of the intercepted workspaces: each in turn gives its
  // next one (a workspace that gave COMPLETE gives no more); once all of
  // them are complete, COMPLETE again.
  CompilerMessage compiler_next_message(SourceLoc loc) override {
    std::vector<int64_t> sources;
    if (intercepting_) sources.push_back(opts_.workspace);
    sources.insert(sources.end(), intercepted_others_.begin(), intercepted_others_.end());
    if (sources.empty())
      fail(loc, "compiler_wait_for_message: call compiler_begin_intercept(w) first (for the current workspace, in a "
           "top-level #run,stallable; or for a workspace made by compiler_create_workspace)");
    auto complete = [&](int64_t w) {
      return w == opts_.workspace ? message_state_.complete : others_complete_.count(w) > 0;
    };
    int64_t w = sources[0];
    for (size_t i = 0; i < sources.size(); ++i) {
      int64_t c = sources[(next_source_ + i) % sources.size()];
      if (!complete(c)) {
        w = c;
        next_source_ = (next_source_ + i + 1) % sources.size();
        break;
      }
    }
    if (w == opts_.workspace) return own_next_message(loc);
    CompilerMessage m = workspaces(loc).next_message(w, loc);
    m.workspace = w;
    if (m.kind == 5) others_complete_.insert(w);
    return m;
  }

  // The next message of this workspace's own compilation.
  CompilerMessage own_next_message(SourceLoc loc) {
    MessageState& st = message_state_;
    if (st.queue.empty()) {
      auto typechecked = [&](std::vector<Symbol*> decls) {
        check_ready_bodies();
        CompilerMessage m;
        m.kind = 4;  // TYPECHECKED
        m.declarations = std::move(decls);
        m.bodies = new_bodies();
        st.queue.push_back(std::move(m));
        CompilerMessage p;
        p.kind = 3;  // PHASE
        p.phase = 1; // TYPECHECKED_ALL_WE_CAN
        st.queue.push_back(p);
      };
      auto phase = [&](int p) {
        CompilerMessage m;
        m.kind = 3;  // PHASE
        m.phase = p;
        m.executable_name = p >= 3 ? opts_.output_name : "";
        return m;
      };
      if (!st.started) {
        st.started = true;
        // The modules and files, then ALL_SOURCE_CODE_PARSED.
        for (size_t u = 1; u < prog_.modules.size(); ++u) {
          CompilerMessage m;
          m.kind = 2;  // IMPORT
          m.unit = (int)u;
          m.name = prog_.modules[u].name;
          m.path = "<" + m.name + ">";
          for (const Program::File& f : prog_.files)
            if (f.unit == (int)u) {
              m.path = f.path;
              break;
            }
          st.queue.push_back(m);
          for (const Program::File& f : prog_.files) {
            if (f.unit != (int)u) continue;
            CompilerMessage fm;
            fm.kind = 1;  // FILE
            fm.unit = (int)u;
            fm.file = f.id;
            fm.path = f.path;
            st.queue.push_back(fm);
          }
        }
        for (const Program::File& f : prog_.files) {
          if (f.unit != 0) continue;
          CompilerMessage fm;
          fm.kind = 1;
          fm.unit = 0;
          fm.file = f.id;
          fm.path = f.path;
          st.queue.push_back(fm);
        }
        st.queue.push_back(phase(0));  // ALL_SOURCE_CODE_PARSED
        typechecked(unit_declarations(0));
      } else if (!build_strings_.empty()) {
        size_t before = global_order_.size();
        size_t files_before = prog_.files.size();
        size_t units_before = prog_.modules.size();
        compile_build_strings();
        // The modules imported by the new code, their files, then the program's new files.
        for (size_t u = units_before; u < prog_.modules.size(); ++u) {
          CompilerMessage m;
          m.kind = 2;  // IMPORT
          m.unit = (int)u;
          m.name = prog_.modules[u].name;
          m.path = "<" + m.name + ">";
          for (size_t i = files_before; i < prog_.files.size(); ++i)
            if (prog_.files[i].unit == (int)u) {
              m.path = prog_.files[i].path;
              break;
            }
          st.queue.push_back(m);
          for (size_t i = files_before; i < prog_.files.size(); ++i) {
            if (prog_.files[i].unit != (int)u) continue;
            CompilerMessage fm;
            fm.kind = 1;  // FILE
            fm.unit = (int)u;
            fm.file = prog_.files[i].id;
            fm.path = prog_.files[i].path;
            st.queue.push_back(fm);
          }
        }
        for (size_t i = files_before; i < prog_.files.size(); ++i) {
          if (prog_.files[i].unit != 0) continue;
          CompilerMessage fm;
          fm.kind = 1;  // FILE
          fm.unit = 0;
          fm.file = prog_.files[i].id;
          fm.path = prog_.files[i].path;
          st.queue.push_back(fm);
        }
        typechecked(unit_declarations(before));
      } else if (backend_stage_ == 0 && [&] {
                   // The bodies that waited for names: checked now (or the errors are reported).
                   ContextGuard guard(*this);
                   ComptimeMode mode(*this, false, nullptr, false);
                   std::vector<MacroCtx> saved_macros = std::move(macros_);
                   macros_.clear();
                   size_t before = checked_bodies_.size();
                   finish_checking();
                   macros_ = std::move(saved_macros);
                   bool waited = checked_bodies_.size() > before;
                   // The bodies checked since the last message (also those the
                   // message loop's own calls needed): reported; after the ones
                   // that waited, the compiler is out of work again.
                   if (checked_bodies_.size() > bodies_reported_) {
                     CompilerMessage m;
                     m.kind = 4;  // TYPECHECKED
                     m.bodies = new_bodies();
                     st.queue.push_back(std::move(m));
                     if (waited) st.queue.push_back(phase(1));  // TYPECHECKED_ALL_WE_CAN
                   }
                   return !st.queue.empty();
                 }()) {
      } else if (backend_stage_ == 0 && opts_.build_target_code) {
        // Nothing more to add: the rest of the program is checked and its code generated.
        finish_program();
        backend_stage_ = 1;
        opts_.build_target_code();
        st.queue.push_back(phase(2));  // ALL_TARGET_CODE_BUILT
      } else if (backend_stage_ == 1 && opts_.write_output) {
        backend_stage_ = 2;
        st.queue.push_back(phase(3));  // PRE_WRITE_EXECUTABLE
      } else if (backend_stage_ == 2) {
        backend_stage_ = 3;
        CompilerMessage m = phase(4);  // POST_WRITE_EXECUTABLE
        m.write_failed = !opts_.write_output();
        st.queue.push_back(m);
      } else {
        CompilerMessage c;
        c.kind = 5;  // COMPLETE
        st.queue.push_back(c);
        st.complete = true;
      }
    }
    CompilerMessage m = st.queue.front();
    if (!(st.complete && st.queue.size() == 1)) st.queue.pop_front();  // (COMPLETE stays)
    m.workspace = opts_.workspace;
    return m;
  }

  // ---- other workspaces (compiler_create_workspace): handed to the driver.
  WorkspaceHost& workspaces(SourceLoc loc) {
    if (host_mode_)
      fail(loc, "workspaces (compiler_create_workspace, build options) are not available to #run,host code");
    if (!opts_.workspaces) fail(loc, "compiler_create_workspace: this compilation has no other workspaces");
    return *opts_.workspaces;
  }
  int64_t workspace_call(int op, int64_t w, const std::string& text, SourceLoc loc) override {
    if (op == 1) return opts_.workspace;
    if (op == 0) {  // (text: the name, a newline, and where the call is)
      size_t nl = text.rfind('\n');
      return workspaces(loc).create(text.substr(0, nl), nl == std::string::npos ? sm_.describe(loc) : text.substr(nl + 1));
    }
    if (w == opts_.workspace)
      fail(loc, op == 2   ? "add_build_string: internal error (the current workspace)"
                : op == 3 ? "add_build_file: internal error (the current workspace)"
                          : "set_build_options: the current workspace's output is given on the command line (-o); "
                            "set_build_options changes a workspace made by compiler_create_workspace");
    std::string e = op == 2 ? workspaces(loc).add_string(w, text, loc)
                    : op == 3 ? workspaces(loc).add_file(w, text, loc)
                    : op == 4 || op == 5 ? workspaces(loc).set_option(w, op - 4, text)
                                         : cat("internal error: workspace operation ", op);
    if (!e.empty()) fail(loc, e);
    return 0;
  }
  std::string workspace_string(int op, int64_t w, SourceLoc loc) override {
    if (w == opts_.workspace) {
      if (op == 0) return std::string(llvm_stem(opts_.output_name));
      return llvm_parent(opts_.output_name);
    }
    std::string v;
    std::string e = workspaces(loc).get_option(w, op, &v);
    if (!e.empty()) fail(loc, e);
    return v;
  }
  // (The output file's name without directory and extension, and its directory.)
  static std::string llvm_stem(const std::string& path) {
    size_t slash = path.find_last_of('/');
    std::string base = slash == std::string::npos ? path : path.substr(slash + 1);
    size_t dot = base.find_last_of('.');
    return dot == std::string::npos || dot == 0 ? base : base.substr(0, dot);
  }
  static std::string llvm_parent(const std::string& path) {
    size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
  }

  void compiler_add_build_string(const std::string& text, bool is_file, SourceLoc loc) override {
    const char* what = is_file ? "add_build_file" : "add_build_string";
    if (host_mode_)
      fail(loc, what, ": #run,host code cannot add code to the program (it runs in a separate check with the "
           "host's settings)");
    if (!in_stallable_ && !top_run_)
      fail(loc, what, ": only a top-level #run (or a message loop, #run,stallable) can add code to the current "
           "workspace");
    if (message_state_.complete) fail(loc, what, ": the compilation is complete (after .COMPLETE)");
    if (backend_stage_ > 0)
      fail(loc, what, ": the program's code is already generated (after the ALL_TARGET_CODE_BUILT phase)");
    build_strings_.push_back({is_file, text, loc});
  }

  // Compiles the build strings and files added so far as top-level code of
  // the main program (its declarations are resolved and checked like the
  // others; the modules it imports are added).
  void compile_build_strings(bool check_bodies = true) {
    while (!build_strings_.empty()) {
      std::vector<BuildSource> sources = std::move(build_strings_);
      build_strings_.clear();
      ContextGuard guard(*this);
      ComptimeMode mode(*this, false, nullptr, false);
      std::vector<MacroCtx> saved_macros = std::move(macros_);
      macros_.clear();
      proc_ = nullptr;
      loops_.clear();
      for (auto& [is_file, text, at] : sources) {
        size_t before = global_order_.size();
        size_t units_before = prog_.modules.size();
        std::vector<Stmt*> stmts;
        if (opts_.load_source) {
          std::string name = is_file ? text : cat("<build string ", ++build_string_count_, " from ", sm_.describe(at), ">");
          stmts = opts_.load_source(is_file, text, name, at);
        } else {
          if (is_file) fail(at, "add_build_file: this compilation cannot load files");
          std::string name = cat("<build string ", ++build_string_count_, " from ", sm_.describe(at), ">");
          uint32_t id = sm_.add(name, text, at);
          prog_.files.push_back({id, 0, name});  // (a file of the main program: a .FILE message)
          stmts = parse_source_stmts(ast_, sm_, id, true);
          auto& tl = prog_.modules[0].top_level;
          tl.insert(tl.end(), stmts.begin(), stmts.end());
        }
        size_t directives_before = top_directives_.size();
        add_units(units_before);
        scope_ = global_;
        collect(stmts, false);
        for (size_t i = before; i < global_order_.size(); ++i) resolve(global_order_[i]);
        run_top_directives(directives_before, false);
        scope_ = global_;
        if (!in_stallable_ && check_bodies) finish_checking();
      }
      macros_ = std::move(saved_macros);
    }
  }

  // The modules (prog_.modules[from..]) that code added while compiling
  // imports: their scopes and declarations, as at the start.
  void add_units(size_t from) {
    if (from >= prog_.modules.size()) return;
    for (size_t i = from; i < prog_.modules.size(); ++i) {
      auto& m = prog_.modules[i];
      m.scope = new_scope(universe_, nullptr);
      m.scope->is_module = true;
      if (m.kind == ModuleUnit::Kind::Builtin) add_module_builtins(m.scope, m.name);
    }
    for (size_t i = from; i < prog_.modules.size(); ++i)
      if (prog_.modules[i].kind == ModuleUnit::Kind::Builtin) add_module_source(prog_.modules[i].scope, prog_.modules[i].name);
    Scope* saved = scope_;
    for (size_t i = prog_.modules.size(); i-- > from;) {
      if (prog_.modules[i].kind == ModuleUnit::Kind::Builtin) continue;
      scope_ = prog_.modules[i].scope;
      scope_->imports.push_back(preload_);
      scope_->imports.push_back(core_);
      collect_unit_ = (int)i;
      collect(prog_.modules[i].top_level, false);
      check_module_arguments_used((int)i);
      collect_unit_ = -1;
      auto& im = scope_->imports;
      std::erase(im, preload_);
      std::erase(im, core_);
      im.push_back(preload_);
      im.push_back(core_);
    }
    scope_ = saved;
    merge_equal_instances(from);
  }

  // ------------------------------------------------------------------ symbol resolution

  void resolve(Symbol* s) {
    if (s->poisoned) throw Poisoned{};
    if (s->decl && s->decl->broken) {  // the parser's error is reported
      s->poisoned = true;
      s->state = Symbol::State::Resolved;
      throw Poisoned{};
    }
    // Anything from the Preload brings in the context machinery.
    if (s->scope == preload_ && !context_ready_) ensure_context_support();
    if (s->state == Symbol::State::Resolved) return;
    if (s->state == Symbol::State::Resolving)
      fail(s->loc, "circular dependency: '", s->name, "' depends on itself");
    s->state = Symbol::State::Resolving;
    // A global declaration is the same wherever it is first used from: its
    // procedures are registered even if a #run triggered its resolution.
    std::optional<ComptimeMode> mode;
    if (s->is_global) mode.emplace(*this, false, nullptr, false);
    Context c = save();
    scope_ = s->scope;
    proc_ = s->scope->proc;
    loops_.clear();
    defer_depth_ = 0;
    if (s->is_global) macros_.clear();
    try {
      NoRecover no_recover(*this);  // (errors here are this try's, not a recovery point's)
      if (s->decl->is_const) resolve_const(s);
      else resolve_global_var(s);
    } catch (...) {
      // Overload resolution may catch the error (a polymorphic candidate that
      // does not fit); the symbol must then be resolvable again.
      restore(c);
      s->state = Symbol::State::Unresolved;
      throw;
    }
    restore(c);
    s->state = Symbol::State::Resolved;
  }

  void resolve_const(Symbol* s) {
    Decl* d = s->decl;
    if (d->values.size() != d->names.size())
      fail(d->loc, "constant declaration needs one value per name");
    Expr*& v = d->values[s->decl_index];
    Type* declared = d->type_expr ? resolve_type(d->type_expr) : nullptr;
    switch (v->kind) {
      case NK::ProcLit: {
        auto* p = static_cast<ProcLit*>(v);
        if (p->name.empty()) p->name = s->name;
        if (!p->is_foreign)  // `t: *Table`: any instance of polymorphic struct Table
          for (Decl* d : p->params)
            if (complete_struct_patterns(d->type_expr)) p->is_poly = true;
        if (p->is_poly || p->poly_returns) {
          validate_poly_proc(p);
          s->kind = SymKind::PolyProc;
          s->proc = p;
          return;
        }
        s->kind = SymKind::Proc;
        s->proc = p;
        define_proc(p);
        s->type = p->type;
        v->type = p->type;
        return;
      }
      case NK::StructDef: {
        auto* sd = static_cast<StructDef*>(v);
        if (!sd->params.empty()) {
          validate_poly_struct(sd, s->name);
          s->kind = SymKind::PolyStruct;
          return;
        }
        s->kind = SymKind::Type;
        s->type = T.type_t;
        s->cv = ConstValue::of_type(define_struct(sd, s->name));
        v->type = T.type_t;
        v->cv = s->cv;
        return;
      }
      case NK::EnumDef: {
        auto* ed = static_cast<EnumDef*>(v);
        s->kind = SymKind::Type;
        s->type = T.type_t;
        s->cv = ConstValue::of_type(define_enum(ed, s->name));
        v->type = T.type_t;
        v->cv = s->cv;
        return;
      }
      case NK::Library: {
        auto* lib = static_cast<LibraryExpr*>(v);
        s->kind = SymKind::Library;
        s->library = lib;
        if (lib->system && libs_seen_.insert(lib->lib_name).second) prog_.system_libraries.push_back(lib->lib_name);
        return;
      }
      case NK::Directive: {
        auto* de = static_cast<DirectiveExpr*>(v);
        if (de->name.rfind("import:", 0) == 0) {
          if (de->module_id < 0) fail(de->loc, "a named #import must be at the top level of a file");
          s->kind = SymKind::Module;
          s->module_scope = prog_.modules.at(de->module_id).scope;
          return;
        }
        if (de->name == "bake_arguments" || de->name == "bake_constants") {
          bake_proc(s, de);
          v->type = s->type;
          return;
        }
        if (de->name == "distinct" || de->name == "isa") {
          s->kind = SymKind::Type;
          s->type = T.type_t;
          s->cv = ConstValue::of_type(define_distinct(de, s->name));
          v->type = T.type_t;
          v->cv = s->cv;
          return;
        }
        break;
      }
      default:
        break;
    }
    Type* t = check_rv(v, declared);
    if (declared) {
      coerce(v, declared);
      t = declared;
    }
    if (!v->is_const()) fail(v->loc, "value of constant '", s->name, "' is not a compile-time constant");
    if (v->cv.kind == ConstValue::TypeV) {
      s->kind = SymKind::Type;
      s->type = T.type_t;
      s->cv = v->cv;
      return;
    }
    s->kind = SymKind::Const;
    s->type = t;
    s->cv = v->cv;
  }

  void resolve_global_var(Symbol* s) {
    Decl* d = s->decl;
    Type* declared = nullptr;
    if (d->type_expr) declared = d->declared_type ? d->declared_type : resolve_type(d->type_expr);
    d->declared_type = declared;
    Expr* init = nullptr;
    if (!d->values.empty()) {
      if (d->values.size() != d->names.size()) fail(d->loc, "global declaration needs one value per name");
      Expr*& v = d->values[s->decl_index];
      check_value(v, declared);
      if (!is_static_init(v)) fail(v->loc, "global variable initializer must be a compile-time constant");
      init = v;
      if (!declared) declared = v->type;
    }
    if (!declared) fail(s->loc, "global variable '", s->name, "' needs a type or a value");
    if (only_described(declared)) fail(s->loc, "variable cannot have type ", type_name(declared), only_described_why);
    if (declared->kind == TypeKind::Void) fail(s->loc, "variable cannot have type void");
    complete_type(declared, s->loc);
    s->kind = SymKind::Var;
    s->type = declared;
    s->align = align_value(d->align);
    s->init = init;
    s->is_global = true;
    if (d->elsewhere) {
      if (d->elsewhere_lib) {
        check(d->elsewhere_lib, nullptr);
        auto* id = static_cast<Ident*>(d->elsewhere_lib);
        if (!id->sym || id->sym->kind != SymKind::Library)
          fail(id->loc, "'", id->name, "' is not a library (declare it with #system_library or #library)");
      }
      s->extern_name = d->elsewhere_name.empty() ? s->name : d->elsewhere_name;
    }
    prog_.global_vars.push_back(s);
  }

  bool is_static_init(Expr* e) {
    if (e->is_const()) return true;
    switch (e->kind) {
      case NK::StructLit:
        for (Expr* f : static_cast<StructLit*>(e)->field_values)
          if (f && !is_static_init(f)) return false;
        return true;
      case NK::ArrayLit:
        for (Expr* x : static_cast<ArrayLit*>(e)->elems)
          if (!is_static_init(x)) return false;
        return true;
      case NK::ProcLit:
        return true;
      case NK::Ident:
        return static_cast<Ident*>(e)->sym->kind == SymKind::Proc;
      case NK::Unary: {  // the address of a global variable
        auto* u = static_cast<Unary*>(e);
        if (u->op != UnOp::AddrOf || u->operand->kind != NK::Ident) return false;
        Symbol* g = static_cast<Ident*>(u->operand)->sym;
        return g->kind == SymKind::Var && g->is_global && !g->is_context;
      }
      case NK::ImplicitConv: {
        auto* ic = static_cast<ImplicitConv*>(e);
        return ic->type->kind != TypeKind::Any && ic->operand->type->kind != TypeKind::Array &&
               is_static_init(ic->operand);
      }
      default:
        return false;
    }
  }

  // ------------------------------------------------------------------ definitions

  Type* define_struct(StructDef* sd, const std::string& name) {
    if (sd->struct_type) return sd->struct_type;
    Type* t = T.new_struct(name.empty() ? (sd->is_union ? "union" : "struct") : name);
    t->is_union = sd->is_union;
    t->no_padding = sd->no_padding;
    t->struct_notes = sd->notes;
    sd->struct_type = t;
    def_locs_[t] = sd->loc;
    // The body's own scope holds its constants; #this names the struct there.
    Scope* ss = new_scope(scope_, scope_->proc);
    ss->this_type = t;
    struct_defs_[t] = {sd, ss};
    all_structs_.push_back(t);
    for (Decl* d : sd->members)
      if (d->is_const) declare_struct_constant(ss, d);
    return t;
  }

  // Declares the names of constant member `d` (`N :: 3;`) in struct scope ss;
  // they are resolved when used, and all of them once the struct is laid out.
  void declare_struct_constant(Scope* ss, Decl* d) {
    if (d->values.size() != d->names.size()) fail(d->loc, "constant declaration needs one value per name");
    for (size_t i = 0; i < d->names.size(); ++i) {
      Symbol* sym = declare_const(ss, d, i);
      sym->decl = d;
      sym->decl_index = (int)i;
      sym->is_global = ss->proc == nullptr;
      d->syms.push_back(sym);
    }
  }

  // The constant `name` of struct t (or of the struct a distinct type copies), or null.
  Symbol* struct_constant(Type* t, const std::string& name, SourceLoc loc) {
    while (t->distinct_of) t = t->distinct_of;
    auto it = struct_defs_.find(t);
    if (it == struct_defs_.end()) return nullptr;
    Scope* ss = it->second.second;
    auto jt = ss->syms.find(name);
    if (jt == ss->syms.end() && t->layout_state == Type::LayoutState::None) {
      complete_type(t, loc);  // constants made by an #insert in the body
      jt = ss->syms.find(name);
    }
    return jt == ss->syms.end() ? nullptr : jt->second;
  }

  // `S.N` or `value.N` (also through a pointer): the struct constant it names, if any.
  Symbol* member_constant(Member* m) {
    Type* bt = check_rv(m->base, nullptr);
    Type* st = nullptr;
    bool type_base = m->base->is_const() && m->base->cv.kind == ConstValue::TypeV;
    if (type_base) st = m->base->cv.t;
    else st = bt->is_pointer() ? bt->elem : bt;
    if (!st || st->kind != TypeKind::Struct) return nullptr;
    if (!type_base) {
      complete_type(st, m->loc);
      std::vector<int> path;
      if (find_field(st, m->name, path)) return nullptr;  // a field
    }
    return struct_constant(st, m->name, m->loc);
  }

  // `name :: #type,distinct Base;`
  Type* define_distinct(DirectiveExpr* de, const std::string& name) {
    Type* base = resolve_type(de->operand);
    switch (base->kind) {
      case TypeKind::Void: case TypeKind::Tuple: case TypeKind::Code: case TypeKind::UntypedInt:
      case TypeKind::UntypedFloat: case TypeKind::Null:
        fail(de->loc, "a distinct type of ", type_name(base), " is not supported");
      default:
        break;
    }
    Type* t = T.new_distinct(name, base, de->name == "isa");
    def_locs_[t] = de->loc;
    if (t->kind == TypeKind::Struct) all_structs_.push_back(t);  // laid out as its base is
    return t;
  }

  Type* define_enum(EnumDef* ed, const std::string& name) {
    if (ed->enum_type) return ed->enum_type;
    Type* base = T.s64;
    if (ed->base_type) {
      base = resolve_type(ed->base_type);
      if (base->kind != TypeKind::Int) fail(ed->base_type->loc, "enum base type must be an integer type");
    }
    Type* t = T.new_enum(name.empty() ? "enum" : name, base, ed->is_flags);
    def_locs_[t] = ed->loc;
    t->struct_notes = ed->notes;
    ed->enum_type = t;
    i128 next = ed->is_flags ? 1 : 0;
    std::unordered_set<std::string> seen;
    for (auto& m : ed->members) {
      if (!seen.insert(m.name).second) fail(m.loc, "duplicate enum member '", m.name, "'");
      i128 val = next;
      if (m.value) {
        check_value(m.value, base);
        if (!m.value->is_const() || m.value->cv.kind != ConstValue::Int)
          fail(m.value->loc, "enum value must be a compile-time integer constant");
        val = m.value->cv.i;
      }
      if (!int_fits(val, base)) fail(m.loc, "enum value ", i128_str(val), " does not fit in ", type_name(base));
      t->members.push_back({m.name, val, m.notes, m.loc});
      if (ed->is_flags) {
        next = 1;
        while (next <= val && next > 0) next <<= 1;
      } else {
        next = val + 1;
      }
    }
    return t;
  }

  // Checks a procedure's signature. Procedures are registered for code
  // generation and body checking right away, except polymorphic instances,
  // which are registered once a call actually uses them (use_instance).
  void define_proc(ProcLit* p, bool for_codegen = true) {
    // The procedure type a short lambda is used as (check of a ProcLit): it
    // gives untyped parameters their types and, unless written, the results.
    Type* hint = lambda_hint_;
    bool hint_results = lambda_hint_results_;
    lambda_hint_ = nullptr;
    lambda_hint_results_ = true;
    if (p->signature_done) return;
    if (hint && (!p->lambda || hint->params.size() != p->params.size())) hint = nullptr;
    if (p->modify && !poly_instances_.count(p))
      fail(p->modify->loc, "#modify is only allowed on polymorphic procedures");
    p->scope = scope_;
    p->enclosing = proc_;
    std::vector<Type*> params;
    std::unordered_set<std::string> names;
    for (size_t i = 0; i < p->params.size(); ++i) {
      Decl* d = p->params[i];
      if (!names.insert(d->names[0].name).second) fail(d->loc, "duplicate parameter '", d->names[0].name, "'");
      if (d->is_vararg && vararg_index(p) != (int)i) fail(d->loc, "a procedure can have only one variadic parameter");
      Type* t = nullptr;
      if (d->type_expr) {
        t = resolve_type(d->type_expr);
        if (d->is_vararg) t = T.array_of(t, ArrayKind::View);
      } else if (d->values.empty()) {  // a short lambda's `(x) => ...`
        if (!hint)
          fail(d->loc, "parameter '", d->names[0].name, "' needs a type: give it one ('", d->names[0].name,
               ": int'), or use the lambda where a procedure type is expected (a typed variable or parameter)");
        t = hint->params[i];
      }
      if (!d->values.empty()) {
        bool caller_loc = is_caller_location(d->values[0]);
        if (caller_loc && t && t != source_loc_t_)
          fail(d->values[0]->loc, "#caller_location is a Source_Code_Location, but parameter '", d->names[0].name,
               "' has type ", type_name(t));
        bool caller_code = is_caller_code(d->values[0]);
        if (caller_code && t && t != T.code_t)
          fail(d->values[0]->loc, "#caller_code is a Code, but parameter '", d->names[0].name, "' has type ",
               type_name(t));
        bool saved = in_param_default_;
        in_param_default_ = caller_loc || caller_code;
        check_value(d->values[0], t);
        in_param_default_ = saved;
        if (!t) t = d->values[0]->type;
      }
      if (t->kind == TypeKind::Void) fail(d->loc, "parameter cannot have type void");
      if (only_described(t)) fail(d->loc, "parameter cannot have type ", type_name(t), only_described_why);
      d->declared_type = t;
      params.push_back(t);
    }
    std::vector<Type*> rets;
    // The return types can name the parameters' type constants: `(t: *Table) -> t.Value_Type`.
    Scope* saved_scope = scope_;
    if (!p->returns.empty() && !p->params.empty()) {
      scope_ = new_scope(scope_, proc_);
      for (size_t i = 0; i < p->params.size(); ++i) {
        Symbol* ps = declare(scope_, p->params[i]->names[0].name, SymKind::Var, p->params[i]->loc);
        ps->type = params[i];
        ps->owner = proc_;
        ps->state = Symbol::State::Resolved;
      }
    }
    struct RestoreScope {
      Scope*& s;
      Scope* v;
      ~RestoreScope() { s = v; }
    } restore_scope{scope_, saved_scope};
    for (auto& r : p->returns) {
      Type* t = resolve_type(r.type_expr);
      if (t->kind == TypeKind::Void) {
        if (p->returns.size() == 1) continue;  // `-> void` is the same as no return
        fail(r.loc, "void is not allowed in a return list");
      }
      rets.push_back(t);
    }
    if (rets.empty()) p->returns.clear();
    if (p->lambda) {
      if (p->returns.empty()) {
        // Without `-> T`: the results of the procedure type it is used as (if
        // the parameters match), else the type of the expression.
        bool same = hint != nullptr && hint_results;
        for (size_t i = 0; same && i < params.size(); ++i) same = hint->params[i] == params[i];
        if (same) {
          rets = hint->returns;
          if (hint->c_call) p->c_call = true;
        } else if (p->short_expr) {
          rets = short_lambda_results(p, params);
        }  // (a block body without `-> T` or a procedure type to take them from: no results)
      }
      if (!p->body) {
        p->body = ast_.make<Block>(p->short_expr->loc);
        if (rets.empty()) {
          p->body->stmts.push_back(ast_.make<ExprStmt>(p->short_expr->loc, p->short_expr));
        } else {
          auto* r = ast_.make<Return>(p->short_expr->loc);
          r->values.push_back(p->short_expr);
          p->body->stmts.push_back(r);
        }
      }
    }
    if (p->is_macro && p->c_call) fail(p->loc, "an #expand macro cannot be #c_call");
    p->type = T.proc(params, rets, p->c_call, vararg_index(p));
    if (p->variadic && p->c_call) {  // C varargs: `args: ..` (or ..Any) as the last parameter
      int va = vararg_index(p);
      if (!p->is_foreign)
        fail(p->params[va]->loc, "a #c_call procedure written in Jai cannot be variadic (only #foreign ones can: C varargs)");
      if (va != (int)p->params.size() - 1)
        fail(p->params[va]->loc, "the C variadic parameter must be the last parameter of a #foreign procedure");
    }
    if (p->program_export) {  // without #c_call: ojay's own convention (other objects' #elsewhere)
      if (p->is_foreign) fail(p->loc, "a #foreign procedure cannot be #program_export");
      if (p->elsewhere) fail(p->loc, "an #elsewhere procedure cannot be #program_export (it is defined elsewhere)");
      if (p->is_macro) fail(p->loc, "an #expand macro cannot be #program_export");
    }
    if (p->elsewhere) {
      if (p->is_foreign) fail(p->loc, "a procedure cannot be both #foreign and #elsewhere");
      if (p->c_call)
        fail(p->loc, "an #elsewhere procedure has ojay's calling convention; a C function is declared #foreign");
      if (p->is_macro) fail(p->loc, "an #expand macro cannot be #elsewhere");
    }
    if (p->c_call) {
      for (size_t i = 0; i < params.size(); ++i)
        if (!p->params[i]->is_vararg) check_c_type(params[i], p->params[i]->loc, false);
      if (rets.size() > 1) fail(p->loc, "#c_call/#foreign procedures cannot return multiple values");
      if (rets.size() == 1) check_c_type(rets[0], p->returns.empty() ? p->loc : p->returns[0].loc, true);
    }
    if (p->is_foreign || p->elsewhere) {
      if (p->foreign_lib) {
        Expr* lib = p->foreign_lib;
        check(lib, nullptr);
        auto* id = static_cast<Ident*>(lib);
        if (!id->sym || id->sym->kind != SymKind::Library)
          fail(lib->loc, "'", id->name, "' is not a library (declare it with #system_library or #library)");
      }
      if (p->foreign_name.empty()) p->foreign_name = p->name;
      if (p->foreign_name.empty())
        fail(p->loc, "anonymous #", p->elsewhere ? "elsewhere" : "foreign", " procedures need an explicit symbol name");
    }
    p->signature_done = true;
    if (for_codegen && !p->is_compiler) want_proc(p);  // (#compiler: never code in the program)
  }

  // The result types of short lambda `p` without `-> T`: the type of its
  // expression, checked (as a copy) with the parameters as locals; none if
  // the expression has no value, several for a call with several results.
  std::vector<Type*> short_lambda_results(ProcLit* p, const std::vector<Type*>& params) {
    ContextGuard guard(*this);  // restores the context however this ends
    in_run_operand_ = false;    // the parameters are the lambda's own, also in a #run expression
    proc_ = p;
    scope_ = new_scope(p->scope, p);
    loops_.clear();
    macros_.clear();
    for (size_t i = 0; i < p->params.size(); ++i) {
      Symbol* s = declare(scope_, p->params[i]->names[0].name, SymKind::Var, p->params[i]->names[0].loc);
      s->type = params[i];
      s->owner = p;
      s->state = Symbol::State::Resolved;
    }
    Expr* e = clone_expr(ast_, p->short_expr);
    std::vector<Type*> rets;
    Type* t = check(e, nullptr);
    if (t->kind == TypeKind::Tuple) {
      rets = t->elems;
    } else if (t->kind != TypeKind::Void) {
      default_untyped(e);
      rets.push_back(e->type);
    }
    return rets;
  }

  // Parameters and results of #c_call procedures must be C types (abi.h).
  void check_c_type(Type* t, SourceLoc loc, bool is_return) {
    // Its layout decides (#align / #place); codegen checks again the structs
    // that are still being laid out here (a member's procedure type).
    if (t->kind == TypeKind::Struct && t->layout_state == Type::LayoutState::None) complete_type(t, loc);
    std::string why = c_abi_unsupported(t);
    if (why.empty()) return;
    if (is_return) fail(loc, "#c_call/#foreign return type ", type_name(t), " is not supported: ", why);
    fail(loc, "#c_call/#foreign parameters of type ", type_name(t), " are not supported: ", why);
  }

  void complete_type(Type* t, SourceLoc loc) {
    if (t->poisoned) throw Poisoned{};
    switch (t->kind) {
      case TypeKind::Struct: {
        if (t->layout_state == Type::LayoutState::Done) return;
        if (t->distinct_of) {  // laid out as its base
          complete_type(t->distinct_of, loc);
          TypeTable::copy_distinct(t);
          return;
        }
        if (t->layout_state == Type::LayoutState::InProgress)
          fail(loc, "struct '", t->name, "' contains itself by value (use a pointer)");
        t->layout_state = Type::LayoutState::InProgress;
        // A layout that fails is tried again when the error is caught (another
        // overload, ...); when it is reported (recovering), the struct is poisoned.
        struct ResetOnError {
          Checker& c;
          Type* t;
          int unwinding = std::uncaught_exceptions();
          ~ResetOnError() {
            if (std::uncaught_exceptions() <= unwinding || t->layout_state != Type::LayoutState::InProgress) return;
            if (c.recovering()) {
              t->poisoned = true;
              t->layout_state = Type::LayoutState::Done;
            } else {
              t->layout_state = Type::LayoutState::None;
            }
          }
        } reset_on_error{*this, t};
        if (poly_struct_types_.count(t)) {  // an instance of a polymorphic struct: say which one
          try {
            NoRecover no_recover(*this);  // (errors here are this try's, not a recovery point's)
            complete_struct(t);
          } catch (const CompileError& e) {
            throw CompileError(e.loc, cat(e.what(), "\n    in ", t->name, ", used at ", sm_.describe(loc)));
          }
        } else {
          complete_struct(t);
        }
        return;
      }
      case TypeKind::Array:
        if (t->array_kind == ArrayKind::Fixed) {
          if (t->distinct_of) complete_type(t->distinct_of, loc);
          complete_type(t->elem, loc);
          t->size = t->elem->size * t->count;
          t->align = t->elem->align;
        }
        return;
      case TypeKind::Tuple:
        for (Type* e : t->elems) complete_type(e, loc);
        return;
      default:
        return;
    }
  }

  // Resolves the members of struct `t` and lays it out.
  void complete_struct(Type* t) {
    auto [sd, sc] = struct_defs_.at(t);
    Context c = save();
    scope_ = sc;
    proc_ = sc->proc;
    macros_.clear();
    std::unordered_set<std::string> names;
    // A stack (next member last) of members and the scopes they are checked in.
    std::vector<std::pair<Decl*, Scope*>> todo;
    if (t == context_type_)  // #add_context members come after Context's own
      for (auto it = context_additions_.rbegin(); it != context_additions_.rend(); ++it) todo.push_back(*it);
    for (auto it = sd->members.rbegin(); it != sd->members.rend(); ++it) todo.push_back({*it, sc});
    struct ConstMember { Symbol* sym; size_t pos; bool listed; };  // pos: the number of fields before it
    std::vector<ConstMember> consts;
    int place = -1;  // a `#place m;` before the next member: m's field index
    while (!todo.empty()) {
      auto [d, dsc] = todo.back();
      todo.pop_back();
      scope_ = dsc;
      proc_ = dsc->proc;
      if (d->insert) {  // `#insert x;`: its members come next
        std::vector<Decl*> more = with_note(insert_note(d->loc), [&] { return inserted_members(d); });
        for (auto it = more.rbegin(); it != more.rend(); ++it) todo.push_back({*it, dsc});
        continue;
      }
      if (d->is_const) {  // a constant (declared with the struct, or made by an #insert just now)
        if (d->syms.empty()) declare_struct_constant(sc, d);
        for (size_t i = 0; i < d->syms.size(); ++i) {
          // A further procedure of an overload set is not listed again.
          bool further = sc->syms.at(d->names[i].name) != d->syms[i];
          if (!further && !names.insert(d->names[i].name).second)
            fail(d->names[i].loc, "duplicate member '", d->names[i].name, "'");
          consts.push_back({d->syms[i], t->fields.size(), !further});
        }
        continue;
      }
      if (!d->place_name.empty()) {  // `#place m;`
        if (t->is_union) fail(d->loc, "#place is not allowed in a union (its members all start at offset 0)");
        place = -1;
        for (size_t j = 0; j < t->fields.size(); ++j)
          if (!t->fields[j].anonymous && t->fields[j].name == d->place_name) place = (int)j;
        if (place < 0)
          fail(d->loc, "#place ", d->place_name, ": '", d->place_name, "' is not an earlier member of struct ",
               type_name(t));
        t->has_place = true;
        continue;
      }
      int64_t align = align_value(d->align);
      if (align) t->has_align = true;
      Type* ft = d->type_expr ? resolve_type(d->type_expr) : nullptr;
      if (ft && ft->kind == TypeKind::Void && !d->values.empty()) fail(d->loc, "a void member cannot have a value");
      if (!d->values.empty() && d->values.size() != 1 && d->values.size() != d->names.size())
        fail(d->loc, "member declaration needs one value per name");
      for (size_t i = 0; i < d->names.size(); ++i) {
        StructField f;
        f.name = d->names[i].name;
        f.loc = d->names[i].loc;
        f.anonymous = f.name.empty();
        f.is_using = d->is_using;
        f.is_as = d->is_as;
        f.notes = d->notes;
        if (f.is_as && d->names.size() != 1) fail(d->loc, "#as needs a declaration of one member");
        if (!f.anonymous && !names.insert(f.name).second)
          fail(d->names[i].loc, "duplicate member '", f.name, "'");
        if (f.anonymous || f.is_using) {
          // `using p: *T;` brings in the members of the struct p points to.
          Type* st = ft && f.is_using && ft->is_pointer() ? ft->elem : ft;
          if (!st || st->kind != TypeKind::Struct)
            fail(d->loc, "'using' needs a struct member (or a pointer to a struct)");
          if (st == t) fail(d->loc, "'using' of a pointer to the struct itself");
          complete_type(st, d->loc);
          for (const std::string& n : member_names(st))
            if (!names.insert(n).second) fail(d->loc, "duplicate member '", n, "'");
        }
        f.uninit = d->uninit;
        Type* mt = ft;
        if (!d->values.empty()) {
          Expr*& v = d->values[d->values.size() == 1 ? 0 : i];
          check_value(v, mt);
          if (!is_static_init(v)) fail(v->loc, "default member value must be a compile-time constant");
          f.default_value = v;
          if (!mt) mt = v->type;
        }
        if (!mt) fail(d->loc, "member '", f.name, "' needs a type");
        if (mt->kind == TypeKind::Void) {  // a marker (for #place): no storage
          if (t->is_union) fail(d->loc, "a union member cannot have type void");
          if (!d->values.empty()) fail(d->loc, "a void member cannot have a value");
        }
        complete_type(mt, d->loc);
        f.type = mt;
        f.align = align;
        if (i == 0) {
          f.place = place;
          place = -1;
        }
        t->fields.push_back(f);
      }
    }
    restore(c);
    T.layout_struct(t);
    if (t->has_place) check_overlapping_defaults(t);
    // Every constant, now that the struct's size is known (`N :: size_of(S);`).
    for (auto& [sym, pos, listed] : consts) {
      resolve(sym);
      if (!listed) continue;
      Type* ct = nullptr;
      switch (sym->kind) {
        case SymKind::Const:
          ct = sym->type->kind == TypeKind::UntypedInt ? T.s64 : sym->type->kind == TypeKind::UntypedFloat ? T.f32
               : sym->type->kind == TypeKind::Null ? T.void_ptr : sym->type;
          break;
        case SymKind::Type: ct = T.type_t; break;
        case SymKind::Proc: ct = sym->type; break;
        default: break;  // polymorphic procedures and structs, libraries, modules: not in Type_Info
      }
      if (ct) t->constants.push_back({sym->name, ct, pos});
    }
    // The first instance of a polymorphic struct to be laid out describes
    // the members of the struct itself (polymorph_source_struct).
    if (t->poly_source && !t->poly_source->poly_source_described) {
      auto it = poly_struct_types_.find(t);
      if (it != poly_struct_types_.end()) describe_poly_source(it->second.tmpl, t, it->second.args);
    }
  }

  // The N of `#align N` (null: 0), a power-of-two constant.
  int64_t align_value(Expr*& e) {
    if (!e) return 0;
    check_value(e, nullptr);
    if (!e->is_const() || e->cv.kind != ConstValue::Int || !e->type->is_integer())
      fail(e->loc, "#align needs a compile-time integer constant");
    i128 n = e->cv.i;
    if (n <= 0 || (n & (n - 1)) != 0 || n > (i128(1) << 30))
      fail(e->loc, "#align ", i128_str(n), ": the alignment must be a power of two");
    return (int64_t)n;
  }

  // A value other than zero initializes member f (its default, or its type's).
  bool has_default(const StructField& f) {
    if (f.uninit) return false;
    return f.default_value || type_has_default(f.type);
  }
  bool type_has_default(Type* t) {
    if (t->is_fixed_array()) return t->count > 0 && type_has_default(t->elem);
    if (t->kind != TypeKind::Struct || t->is_union) return false;
    for (auto& f : t->fields)
      if (has_default(f)) return true;
    return false;
  }

  // Overlapping members (#place) are initialized by at most one default.
  void check_overlapping_defaults(Type* t) {
    for (size_t i = 0; i < t->fields.size(); ++i)
      for (size_t j = i + 1; j < t->fields.size(); ++j)
        if (fields_overlap(t, i, j) && has_default(t->fields[i]) && has_default(t->fields[j]))
          fail(t->fields[j].default_value ? t->fields[j].default_value->loc : struct_defs_.at(t).first->loc, "members '",
               t->fields[i].name, "' and '", t->fields[j].name, "' of ", type_name(t),
               " overlap (#place) and both have default values; at most one of them may");
  }

  // ------------------------------------------------------------------ procedure bodies

  void check_proc_body(ProcLit* p) {
    if (p->body_checked) return;
    p->body_checked = true;
    auto inst = poly_instances_.find(p);
    struct MarkOnError {  // a body whose check stopped at an error never runs (#run)
      ProcLit* p;
      int unwinding = std::uncaught_exceptions();
      ~MarkOnError() {
        if (std::uncaught_exceptions() > unwinding) p->has_errors = true;
      }
    } mark_on_error{p};
    if (inst == poly_instances_.end()) {
      check_proc_body_inner(p);
      if (!p->has_errors) checked_bodies_.push_back(p);  // (typechecked: for message loops)
      return;
    }
    try {
      NoRecover no_recover(*this);  // (errors here are this try's, not a recovery point's)
      check_proc_body_inner(p);
    } catch (const CompileError& e) {
      throw CompileError(e.loc, cat(e.what(), "\n    in polymorphic procedure '", p->name, "' with ",
                                    inst->second.desc, ", first called at ", sm_.describe(inst->second.use)));
    }
    if (!p->has_errors) checked_bodies_.push_back(p);
  }

  void check_proc_body_inner(ProcLit* p) {
    Context c = save();
    proc_ = p;
    scope_ = new_scope(p->scope, p);
    loops_.clear();
    defer_depth_ = 0;
    push_depth_ = 0;
    macros_.clear();
    for (size_t i = 0; i < p->params.size(); ++i) {
      Decl* d = p->params[i];
      Symbol* s = declare(scope_, d->names[0].name, SymKind::Var, d->names[0].loc);
      s->type = p->type->params[i];
      s->owner = p;
      s->decl = d;
      s->state = Symbol::State::Resolved;
      complete_type(s->type, d->loc);
      d->syms = {s};
      if (d->is_using) add_using_var(s, d->loc);
    }
    for (Type* r : p->type->returns) complete_type(r, p->loc);
    check_block(p->body, /*new_scope=*/false);
    if (!p->type->returns.empty() && !always_returns(p->body)) {
      fail(p->loc, "procedure '", p->name.empty() ? "<anonymous>" : p->name,
           "' does not return a value on all paths");
    }
    restore(c);
  }

  bool contains_break_to(Stmt* s, Stmt* loop) {
    if (!s) return false;
    switch (s->kind) {
      case NK::Break:
        if (static_cast<BreakContinue*>(s)->lowered) return contains_break_to(static_cast<BreakContinue*>(s)->lowered, loop);
        return static_cast<BreakContinue*>(s)->target == loop;
      case NK::Continue: return contains_break_to(static_cast<BreakContinue*>(s)->lowered, loop);
      case NK::Insert: return contains_break_to(static_cast<Insert*>(s)->result, loop);
      case NK::PushContext: return contains_break_to(static_cast<PushContext*>(s)->body, loop);
      case NK::ExprStmt: {
        Expr* e = static_cast<ExprStmt*>(s)->expr;
        return e->kind == NK::Expansion && contains_break_to(static_cast<MacroExpansion*>(e)->body, loop);
      }
      case NK::Block:
        for (Stmt* x : static_cast<Block*>(s)->stmts)
          if (contains_break_to(x, loop)) return true;
        return false;
      case NK::If: {
        auto* i = static_cast<If*>(s);
        return contains_break_to(i->then_s, loop) || contains_break_to(i->else_s, loop);
      }
      case NK::Switch:
        for (auto& c : static_cast<Switch*>(s)->cases)
          for (Stmt* x : c.body)
            if (contains_break_to(x, loop)) return true;
        return false;
      case NK::While: return contains_break_to(static_cast<While*>(s)->body, loop);
      case NK::For: {
        auto* f = static_cast<For*>(s);
        return contains_break_to(f->expansion ? f->expansion : f->body, loop);
      }
      case NK::Remove: return contains_break_to(static_cast<Remove*>(s)->lowered, loop);
      case NK::StaticIf: {
        auto* si = static_cast<StaticIf*>(s);
        for (Stmt* x : si->taken == 1 ? si->then_s : si->else_s)
          if (contains_break_to(x, loop)) return true;
        return false;
      }
      default: return false;
    }
  }

  // Whether `s` always returns from the procedure (or, with `exp`, leaves
  // that macro expansion with a value).
  bool always_returns(Stmt* s, MacroExpansion* exp = nullptr) {
    if (!s) return false;
    switch (s->kind) {
      case NK::Return: {
        MacroExpansion* t = static_cast<Return*>(s)->expand_target;
        return t == nullptr || t == exp;
      }
      case NK::Insert: return always_returns(static_cast<Insert*>(s)->result, exp);
      case NK::PushContext: return always_returns(static_cast<PushContext*>(s)->body, exp);
      case NK::Block:
        for (Stmt* x : static_cast<Block*>(s)->stmts)
          if (always_returns(x, exp)) return true;
        return false;
      case NK::If: {
        auto* i = static_cast<If*>(s);
        return i->else_s && always_returns(i->then_s, exp) && always_returns(i->else_s, exp);
      }
      case NK::Switch: {
        auto* sw = static_cast<Switch*>(s);
        bool has_default = false;
        for (auto& c : sw->cases) {
          if (c.values.empty()) has_default = true;
          if (c.fallthrough) continue;
          bool r = false;
          for (Stmt* x : c.body)
            if (always_returns(x, exp)) r = true;
          if (!r) return false;
        }
        return has_default;
      }
      case NK::While: {
        auto* w = static_cast<While*>(s);
        return w->cond->is_const() && w->cond->cv.kind == ConstValue::Bool && w->cond->cv.b &&
               !contains_break_to(w->body, w);
      }
      case NK::StaticIf: {
        auto* si = static_cast<StaticIf*>(s);
        for (Stmt* x : si->taken == 1 ? si->then_s : si->else_s)
          if (always_returns(x, exp)) return true;
        return false;
      }
      case NK::ExprStmt: {
        // A call to exit() never returns.
        Expr* e = static_cast<ExprStmt*>(s)->expr;
        // A macro expansion whose every path does `return.
        if (e->kind == NK::Expansion) return always_returns(static_cast<MacroExpansion*>(e)->body, exp);
        return e->kind == NK::Call && static_cast<Call*>(e)->builtin == Builtin::Exit;
      }
      default: return false;
    }
  }

  // ------------------------------------------------------------------ statements

  void check_block(Block* b, bool make_scope = true) {
    Scope* saved = scope_;
    if (make_scope) scope_ = new_scope(scope_, proc_);
    b->scope = scope_;
    for (Stmt* s : b->stmts) {
      if (s->kind == NK::Decl && static_cast<Decl*>(s)->broken) {  // (the parser's error is reported)
        poison_names(static_cast<Decl*>(s), scope_);
        continue;
      }
      Scope* here = scope_;
      attempt([&] { check_stmt(s); }, [&] {
        if (s->kind == NK::Decl) poison_names(static_cast<Decl*>(s), here);
        if (proc_) proc_->has_errors = true;  // (restored: the procedure the statement is in)
      });
    }
    scope_ = saved;
  }

  // Bodies of if/while/for get their own scope even when they are single statements.
  void check_body(Stmt* s) {
    if (s->kind == NK::Block) {
      check_block(static_cast<Block*>(s));
      return;
    }
    Scope* saved = scope_;
    scope_ = new_scope(scope_, proc_);
    check_stmt(s);
    scope_ = saved;
  }

  void check_stmt(Stmt* s) {
    switch (s->kind) {
      case NK::Block: check_block(static_cast<Block*>(s)); return;
      case NK::ExprStmt: {
        auto* es = static_cast<ExprStmt*>(s);
        if (es->expr->kind == NK::Directive) {
          check_directive_stmt(s);
          return;
        }
        check_rv_allow_void(es->expr);
        check_must_use(es->expr);
        return;
      }
      case NK::Decl: check_local_decl(static_cast<Decl*>(s)); return;
      case NK::Assign: check_assign(static_cast<Assign*>(s)); return;
      case NK::If: {
        auto* i = static_cast<If*>(s);
        check_cond(i->cond);
        check_body(i->then_s);
        if (i->else_s) check_body(i->else_s);
        return;
      }
      case NK::Switch: check_switch(static_cast<Switch*>(s)); return;
      case NK::While: {
        auto* w = static_cast<While*>(s);
        check_cond(w->cond);
        loops_.push_back(w);
        check_body(w->body);
        loops_.pop_back();
        return;
      }
      case NK::For: check_for(static_cast<For*>(s)); return;
      case NK::Return: check_return(static_cast<Return*>(s)); return;
      case NK::Break:
      case NK::Continue: {
        auto* bc = static_cast<BreakContinue*>(s);
        const char* what = s->kind == NK::Break ? "break" : "continue";
        if (defer_depth_ > 0) fail(s->loc, "'", what, "' is not allowed inside defer");
        if (bc->backtick) {  // `break / `continue: the loop around the macro's call
          if (macros_.empty()) fail(s->loc, "`", what, " is only allowed in the body of an #expand macro");
          const MacroCtx& m = macros_.back();
          if (!bc->label.empty()) fail(s->loc, "`", what, " takes no label");
          if (!m.caller_loop)
            fail(s->loc, "`", what, ": macro '", m.exp->macro->name, "' is not called inside a loop",
                 m.caller_in_run_operand ? " (of the same #run expression)" : "", " (or the call is inside a defer)");
          bc->target = m.caller_loop;
          return;
        }
        if (!insert_jumps_.empty()) {  // `#insert (break = ..., continue = ...) body;`
          InsertJumps j = insert_jumps_.back();
          Block* code = s->kind == NK::Break ? j.break_code : j.continue_code;
          bool ours = bc->label.empty() ? loops_.size() == j.loops_depth : j.loop && j.loop->it_name == bc->label;
          if (code && ours) {
            bc->lowered = static_cast<Block*>(clone_stmt(ast_, code));
            insert_jumps_.pop_back();  // (a `break` in the code is the macro's own)
            {
              ContextGuard guard(*this);
              restore(j.ctx);
              in_run_operand_ = j.in_run_operand;
              check_block(bc->lowered);
            }
            insert_jumps_.push_back(j);
            return;
          }
        }
        if (!bc->label.empty()) {  // `break x` of a loop with a for_expansion: leaves the expansion
          for (auto it = remove_targets_.rbegin(); it != remove_targets_.rend(); ++it) {
            if (it->loop->it_name != bc->label) continue;
            if (!it->expanded) break;
            if (s->kind == NK::Continue) {  // the next iteration of the macro's loop around `#insert body`
              for (auto b = body_insert_loops_.rbegin(); b != body_insert_loops_.rend(); ++b) {
                if (b->first != it->loop) continue;
                if (!b->second)
                  fail(s->loc, "'continue ", bc->label, "': the for_expansion of this loop does not insert the body "
                               "inside a loop of its own");
                bc->target = b->second;
                return;
              }
              fail(s->loc, "'continue ", bc->label, "' must be in the body of that loop");
            }
            auto x = for_expansions_.find(it->loop);
            if (x == for_expansions_.end()) break;
            bc->leave = x->second;
            return;
          }
        }
        if (loops_.empty()) fail(s->loc, "'", what, "' outside of a loop");
        if (bc->label.empty()) {
          bc->target = loops_.back();
        } else {
          for (auto it = loops_.rbegin(); it != loops_.rend(); ++it) {
            if ((*it)->kind == NK::For && static_cast<For*>(*it)->it_name == bc->label) {
              bc->target = *it;
              break;
            }
          }
          if (!bc->target) fail(s->loc, "no enclosing loop with iterator named '", bc->label, "'");
        }
        return;
      }
      case NK::Defer: {
        auto* d = static_cast<Defer*>(s);
        if (d->backtick) {
          const MacroCtx& m = top_level_macro(s->loc, "`defer");
          if (m.caller_in_run_operand) fail(s->loc, "`defer is not allowed in a macro expanded in a #run expression");
          d->target = m.exp;
        }
        ++defer_depth_;
        check_body(d->body);
        --defer_depth_;
        return;
      }
      case NK::Insert: check_insert(static_cast<Insert*>(s)); return;
      case NK::Remove: check_remove(static_cast<Remove*>(s)); return;
      case NK::StaticIf: {
        auto* si = static_cast<StaticIf*>(s);
        bool taken = eval_static_cond(si->cond);
        si->taken = taken ? 1 : 0;
        si->in_template = in_template_;
        for (Stmt* x : taken ? si->then_s : si->else_s) check_stmt(x);
        return;
      }
      case NK::Using: check_using(static_cast<UsingStmt*>(s)); return;
      case NK::PushContext: check_push_context(static_cast<PushContext*>(s)); return;
      case NK::Asm: check_asm(static_cast<AsmStmt*>(s)); return;
      case NK::Import:
      case NK::Load:
        fail(s->loc, "#import and #load are only allowed at top level");
      default:
        fail(s->loc, "unexpected statement");
    }
  }

  void check_local_decl(Decl* d) {
    Scope* into = scope_;  // `x := ...; in a macro: the caller's scope
    bool nested_backtick = false;
    if (d->backtick) {
      if (macros_.empty()) fail(d->loc, "a backtick declaration is only allowed in the body of an #expand macro");
      const MacroCtx& m = macros_.back();
      if (m.caller_scope->is_module || !m.caller_scope->proc)
        fail(d->loc, "a backtick declaration needs a caller inside a procedure");
      // A for_expansion's `it and `it_index take the names of `for x, i: ...`.
      for (DeclName& n : d->names) {
        if (n.name == "it" && !m.rename_it.empty()) n.name = m.rename_it;
        else if (n.name == "it_index" && !m.rename_index.empty()) n.name = m.rename_index;
      }
      if (scope_ == m.body_scope) {
        into = m.caller_scope;
      } else {
        // Nested in the macro body (e.g. in its loop): declared there, and
        // visible to the caller's Code inserted within that block.
        if (d->is_const) fail(d->loc, "a backtick constant must be at the top level of the macro body");
        nested_backtick = true;
      }
    }
    if (d->is_const) {
      if (d->values.size() != d->names.size()) fail(d->loc, "constant declaration needs one value per name");
      for (size_t i = 0; i < d->names.size(); ++i) {
        Symbol* s = declare_const(into, d, i);
        s->decl = d;
        s->decl_index = (int)i;
        d->syms.push_back(s);
        resolve(s);
      }
      return;
    }
    Type* declared = d->type_expr ? resolve_type(d->type_expr) : nullptr;
    d->declared_type = declared;
    std::vector<Type*> types(d->names.size(), declared);
    if (!d->values.empty()) {
      if (d->values.size() == 1 && d->names.size() > 1) {
        // a, b := multi_return();
        Type* t = check(d->values[0], nullptr);
        if (t->kind != TypeKind::Tuple) fail(d->loc, "expected ", d->names.size(), " values, got 1");
        if (t->elems.size() < d->names.size())
          fail(d->loc, "procedure returns ", t->elems.size(), " values but ", d->names.size(), " are declared");
        for (size_t i = 0; i < d->names.size(); ++i) {
          if (declared && t->elems[i] != declared && !implicit_ok(t->elems[i], declared))
            fail(d->loc, "cannot assign ", type_name(t->elems[i]), " to ", type_name(declared));
          if (!declared) types[i] = t->elems[i];
        }
      } else {
        if (d->values.size() != d->names.size())
          fail(d->loc, "expected ", d->names.size(), " values, got ", d->values.size());
        for (size_t i = 0; i < d->names.size(); ++i) {
          check_value(d->values[i], declared);
          if (!declared) types[i] = d->values[i]->type;
          if (types[i]->kind == TypeKind::Null) fail(d->values[i]->loc, "cannot infer a type from null");
        }
      }
    } else if (!declared) {
      fail(d->loc, "declaration needs a type or a value");
    }
    for (size_t i = 0; i < d->names.size(); ++i) {
      if (types[i]->kind == TypeKind::Void) fail(d->loc, "variable cannot have type void");
      if (only_described(types[i])) fail(d->loc, "variable cannot have type ", type_name(types[i]), only_described_why);
      if (types[i]->kind == TypeKind::TypeT && !d->values.empty() && d->values.size() == d->names.size() &&
          d->values[i]->is_const()) {
        // `T := int;` is legal (a runtime Type value) - keep it as a variable.
      }
      complete_type(types[i], d->loc);
      Symbol* s = declare(into, d->names[i].name, SymKind::Var, d->names[i].loc);
      s->type = types[i];
      s->owner = proc_;
      s->decl = d;
      s->decl_index = (int)i;
      s->state = Symbol::State::Resolved;
      s->align = align_value(d->align);
      d->syms.push_back(s);
      if (nested_backtick) nested_backticks_.push_back({macros_.back().id, s});
      if (d->is_using) add_using_var(s, d->loc);
    }
    if (d->names.size() == 1) d->declared_type = types[0];
    // `ctx: #Context;`: give each local #Context its own stack Temporary_Storage,
    // freed automatically when leaving this scope (works in #c_call callbacks too).
    if (!d->uninit && d->values.empty() && d->type_expr && d->type_expr->kind == NK::Directive &&
        static_cast<DirectiveExpr*>(d->type_expr)->name == "Context") {
      Symbol* ts_type_sym = preload_sym("Temporary_Storage");
      resolve(ts_type_sym);
      Type* ts_type = ts_type_sym->cv.t;
      complete_type(ts_type, d->loc);
      Symbol* free_ts = preload_sym("__free_temporary_storage");
      resolve(free_ts);
      SourceLoc synth{};
      for (Symbol* ctx_sym : d->syms) {
        if (!ctx_sym || ctx_sym->name == "_") continue;
        // Synthetic local Temporary_Storage (not inserted into scope_->syms so it stays hidden).
        auto* ts_decl = ast_.make<Decl>(synth);
        ts_decl->names.push_back({"__ojay_ts", synth});
        ts_decl->declared_type = ts_type;
        Symbol* ts_sym = new_symbol("__ojay_ts", SymKind::Var, synth);
        ts_sym->scope = into;
        ts_sym->type = ts_type;
        ts_sym->owner = proc_;
        ts_sym->decl = ts_decl;
        ts_sym->state = Symbol::State::Resolved;
        ts_decl->syms.push_back(ts_sym);
        d->extra_stmts.push_back(ts_decl);

        // ctx.temporary_storage = *__ojay_ts;
        auto* ctx_id = ast_.make<Ident>(synth, ctx_sym->name);
        ctx_id->sym = ctx_sym;
        auto* field = ast_.make<Member>(synth, ctx_id, "temporary_storage");
        auto* ts_id1 = ast_.make<Ident>(synth, "__ojay_ts");
        ts_id1->sym = ts_sym;
        auto* addr1 = ast_.make<Unary>(synth, UnOp::AddrOf, ts_id1);
        auto* asgn = ast_.make<Assign>(synth, Tok::Eq);
        asgn->lhs.push_back(field);
        asgn->rhs.push_back(addr1);
        check_stmt(asgn);
        d->extra_stmts.push_back(asgn);

        // defer __free_temporary_storage(*__ojay_ts);
        auto* fn_id = ast_.make<Ident>(synth, "__free_temporary_storage");
        fn_id->sym = free_ts;
        auto* ts_id2 = ast_.make<Ident>(synth, "__ojay_ts");
        ts_id2->sym = ts_sym;
        auto* addr2 = ast_.make<Unary>(synth, UnOp::AddrOf, ts_id2);
        auto* call = ast_.make<Call>(synth, fn_id);
        call->args.push_back({"", synth, addr2, false});
        auto* defer_stmt = ast_.make<Defer>(synth, ast_.make<ExprStmt>(synth, call));
        check_stmt(defer_stmt);
        d->extra_stmts.push_back(defer_stmt);
      }
    }
  }

  void add_using_var(Symbol* s, SourceLoc loc) {
    Type* t = s->type->is_pointer() ? s->type->elem : s->type;
    if (t->kind != TypeKind::Struct)
      fail(loc, "'using' needs a struct or a pointer to a struct, not ", type_name(s->type));
    complete_type(t, loc);
    scope_->usings.push_back({s, nullptr});
  }

  void check_using(UsingStmt* u) {
    Expr*& e = u->target;
    if (e->kind == NK::Ident) {
      check(e, nullptr);
      auto* id = static_cast<Ident*>(e);
      if (id->sym->kind == SymKind::Var) return add_using_var(id->sym, u->loc);
    } else {
      check(e, nullptr);
    }
    if (e->is_const() && e->cv.kind == ConstValue::TypeV && e->cv.t->is_enum()) {
      scope_->usings.push_back({nullptr, e->cv.t});
      return;
    }
    fail(u->loc, "'using' needs a variable or an enum type");
  }

  void require_lvalue(Expr* e, const char* what) {
    if (e->kind == NK::Ident && static_cast<Ident*>(e)->sym && static_cast<Ident*>(e)->sym->kind == SymKind::Const)
      fail(e->loc, "cannot ", what, " constant '", static_cast<Ident*>(e)->name, "'");
    if (!is_lvalue(e)) fail(e->loc, "cannot ", what, " this expression (not an lvalue)");
  }

  void check_assign(Assign* a) {
    // v[i] op= x with `operator []` and `operator []=`: v[i] = v[i] op x
    if (a->op != Tok::Eq && a->lhs.size() == 1 && a->rhs.size() == 1 && a->lhs[0]->kind == NK::Index) {
      auto* ix = static_cast<Index*>(a->lhs[0]);
      Type* bt = check_value(ix->base, nullptr);
      if (bt->kind == TypeKind::Struct) {
        Expr* elem = operator_call("*[]", {ix->base, ix->index}, ix->loc);
        if (elem) {
          Expr* d = ast_.make<Unary>(ix->loc, UnOp::Deref, elem);
          check(d, nullptr);
          a->lhs[0] = d;
        } else {
          std::string op = tok_name(a->op);
          op = op.substr(1, op.size() - 3);  // "'+='" -> "+"
          BinOp bop = BinOp::Add;
          for (int k = 0; k <= (int)BinOp::LogOr; ++k)
            if (op == binop_str((BinOp)k)) bop = (BinOp)k;
          auto* read = ast_.make<Index>(ix->loc, ix->base, ix->index);
          a->rhs[0] = ast_.make<Binary>(a->loc, bop, read, a->rhs[0]);
          a->op = Tok::Eq;
        }
      }
    }
    // v[i] = x with `operator []=` (and no `operator *[]`, which makes v[i] an lvalue)
    if (a->op == Tok::Eq && a->lhs.size() == 1 && a->rhs.size() == 1 && a->lhs[0]->kind == NK::Index) {
      auto* ix = static_cast<Index*>(a->lhs[0]);
      Type* bt = check_value(ix->base, nullptr);
      if (bt->kind == TypeKind::Struct) {
        if (Expr* p = operator_call("*[]", {ix->base, ix->index}, ix->loc)) {
          if (!p->type->is_pointer()) fail(ix->loc, "'operator *[]' must return a pointer");
          Expr* d = ast_.make<Unary>(ix->loc, UnOp::Deref, p);
          check(d, nullptr);
          a->lhs[0] = d;
        } else {
          if ((a->overload_call = operator_call("[]=", {ix->base, ix->index, a->rhs[0]}, ix->loc))) return;
          fail(ix->loc, "cannot assign to an element of ", type_name(bt), " (no 'operator []=' or 'operator *[]' fits)");
        }
      }
    }
    if (a->op == Tok::Eq) {
      for (Expr*& l : a->lhs) {
        check_rv(l, nullptr);
        require_lvalue(l, "assign to");
      }
      if (a->rhs.size() == 1 && a->lhs.size() > 1) {
        Type* t = check(a->rhs[0], nullptr);
        if (t->kind != TypeKind::Tuple || t->elems.size() < a->lhs.size())
          fail(a->loc, "expected ", a->lhs.size(), " values on the right side of '='");
        for (size_t i = 0; i < a->lhs.size(); ++i)
          if (t->elems[i] != a->lhs[i]->type && !implicit_ok(t->elems[i], a->lhs[i]->type))
            fail(a->loc, "cannot assign ", type_name(t->elems[i]), " to ", type_name(a->lhs[i]->type));
        return;
      }
      if (a->rhs.size() != a->lhs.size())
        fail(a->loc, "assignment has ", a->lhs.size(), " targets but ", a->rhs.size(), " values");
      for (size_t i = 0; i < a->lhs.size(); ++i) check_value(a->rhs[i], a->lhs[i]->type);
      return;
    }
    if (a->lhs.size() != 1 || a->rhs.size() != 1) fail(a->loc, "compound assignment takes exactly one target");
    Expr*& l = a->lhs[0];
    Expr*& r = a->rhs[0];
    Type* lt = check_rv(l, nullptr);
    require_lvalue(l, "assign to");
    if (overloadable(lt)) {
      std::string op = tok_name(a->op);  // "'+='"
      op = op.substr(1, op.size() - 2);
      check_rv(r, lt);
      // `operator +=` if there is one, else v = v + x with `operator +`.
      if ((a->overload_call = operator_call(op, {l, r}, a->loc))) return;
      std::string bin = op.substr(0, op.size() - 1);
      if (Expr* call = operator_call(bin, {l, r}, a->loc)) {
        a->op = Tok::Eq;
        r = call;
        coerce(r, lt);
        return;
      }
      fail(a->loc, "no 'operator ", op, "' or 'operator ", bin, "' for ", type_name(lt), " and ", type_name(r->type));
    }
    BinOp op;
    switch (a->op) {
      case Tok::PlusEq: op = BinOp::Add; break;
      case Tok::MinusEq: op = BinOp::Sub; break;
      case Tok::StarEq: op = BinOp::Mul; break;
      case Tok::SlashEq: op = BinOp::Div; break;
      case Tok::PercentEq: op = BinOp::Mod; break;
      case Tok::AmpEq: op = BinOp::BitAnd; break;
      case Tok::PipeEq: op = BinOp::BitOr; break;
      case Tok::CaretEq: op = BinOp::BitXor; break;
      case Tok::ShlEq: op = BinOp::Shl; break;
      case Tok::ShrEq: op = BinOp::Shr; break;
      case Tok::RotlEq: op = BinOp::Rotl; break;
      case Tok::RotrEq: op = BinOp::Rotr; break;
      default: fail(a->loc, "bad assignment operator");
    }
    if (lt->is_pointer() && (op == BinOp::Add || op == BinOp::Sub)) {
      check_value(r, nullptr);
      if (!r->type->is_integer()) fail(r->loc, "pointer arithmetic needs an integer offset");
      return;
    }
    if (is_shift(op)) {
      if (lt->kind != TypeKind::Int) fail(l->loc, "shift needs an integer");
      check_value(r, nullptr);
      if (r->type->kind != TypeKind::Int) fail(r->loc, "shift amount must be an integer");
      return;
    }
    check_value(r, lt);
    check_binop_types(op, lt, a->loc);
  }

  void check_switch(Switch* sw) {
    Type* t = check_value(sw->subject, nullptr);
    if (!t->is_intlike() && t->kind != TypeKind::Bool && t->kind != TypeKind::String)
      fail(sw->subject->loc, "'if ==' switch needs an integer, enum, bool or string, not ", type_name(t));
    std::unordered_set<std::string> seen;
    bool has_default = false;
    for (auto& c : sw->cases) {
      if (c.values.empty()) {
        if (has_default) fail(c.loc, "duplicate default case");
        has_default = true;
      }
      for (Expr*& v : c.values) {
        check_value(v, t);
        if (!v->is_const()) fail(v->loc, "case value must be a compile-time constant");
        std::string key = v->cv.kind == ConstValue::Bool     ? (v->cv.b ? "1" : "0")
                          : v->cv.kind == ConstValue::String ? "s" + v->cv.s
                                                             : i128_str(v->cv.i);
        if (!seen.insert(key).second) fail(v->loc, "duplicate case value");
      }
      Scope* saved = scope_;
      scope_ = new_scope(scope_, proc_);
      c.scope = scope_;
      for (Stmt* s : c.body) check_stmt(s);
      scope_ = saved;
    }
    if (sw->complete && t->is_enum()) {
      for (auto& m : t->members)
        if (!seen.count(i128_str(m.value)))
          fail(sw->loc, "#complete switch is missing enum member '", m.name, "'");
    }
  }

  void check_for(For* f) {
    Type* it_type = nullptr;
    if (f->range_lo) {
      if (f->by_pointer) fail(f->loc, "cannot iterate a range by pointer");
      Type* lt = check_rv(f->range_lo, nullptr);
      Type* ht = check_rv(f->range_hi, nullptr);
      if (lt->is_untyped() && ht->is_untyped()) {
        coerce(f->range_lo, T.s64);
        coerce(f->range_hi, T.s64);
      } else if (lt->is_untyped()) {
        coerce(f->range_lo, ht);
      } else if (ht->is_untyped()) {
        coerce(f->range_hi, lt);
      } else if (lt != ht) {
        if (implicit_ok(lt, ht)) coerce(f->range_lo, ht);
        else if (implicit_ok(ht, lt)) coerce(f->range_hi, lt);
        else fail(f->loc, "range bounds have different types: ", type_name(lt), " and ", type_name(ht));
      }
      it_type = f->range_lo->type;
      if (it_type->kind != TypeKind::Int) fail(f->loc, "range bounds must be integers, not ", type_name(it_type));
    } else {
      Type* t = check_value(f->iterable, nullptr);
      if (t->kind != TypeKind::Array) {
        expand_for(f, t);
        return;
      }
      if (f->by_pointer && t->is_fixed_array() && !is_lvalue(f->iterable))
        fail(f->iterable->loc, "cannot iterate by pointer over a temporary array");
      it_type = f->by_pointer ? T.pointer_to(t->elem) : t->elem;
    }
    Scope* saved = scope_;
    scope_ = new_scope(scope_, proc_);
    f->scope = scope_;
    f->it_sym = declare(scope_, f->it_name, SymKind::Var, f->loc);
    f->it_sym->type = it_type;
    f->it_sym->owner = proc_;
    f->it_sym->state = Symbol::State::Resolved;
    if (f->index_name != f->it_name) {
      f->index_sym = declare(scope_, f->index_name, SymKind::Var, f->loc);
      f->index_sym->type = T.s64;
      f->index_sym->owner = proc_;
      f->index_sym->state = Symbol::State::Resolved;
    }
    loops_.push_back(f);
    remove_targets_.push_back({f, false, 0});
    check_body(f->body);
    remove_targets_.pop_back();
    loops_.pop_back();
    scope_ = saved;
  }

  // `for x, i: value { body }` over a value that is not an array: a call of
  // the #expand macro for_expansion(value, #code body, flags), as in Jai. The
  // macro declares `it and `it_index (here x and i) and inserts the body;
  // flags (For_Flags: POINTER for `for *`, REVERSE for `for <`) is a constant
  // in it. A first parameter that is a pointer gets the value's address.
  void expand_for(For* f, Type* t) {
    std::vector<Symbol*> cands;
    Builtin no_builtin = Builtin::None;
    gather_procs("for_expansion", cands, no_builtin);
    if (cands.empty())
      fail(f->iterable->loc, "cannot iterate over a value of type ", type_name(t),
           " (it is not an array, and no for_expansion is declared for it)");
    auto flags_arg = [&] {
      int v = (f->by_pointer ? 1 : 0) | (f->reverse ? 2 : 0);
      auto* e = ast_.make<IntLit>(f->loc, (uint64_t)v);
      e->type = for_flags_t_;
      e->cv = ConstValue::of_int(v);
      return e;
    };
    // The value's address when an overload takes a pointer to it (the usual
    // `for_expansion :: (list: *List, ...)`), else the value. Only the
    // signatures are matched here.
    Expr* subject = f->iterable;
    if (!t->is_pointer() && is_lvalue(subject)) {
      auto* addr = ast_.make<Unary>(subject->loc, UnOp::AddrOf, subject);
      Expr* probe_addr = addr;
      check(probe_addr, nullptr);
      auto* probe = ast_.make<Call>(f->loc, ast_.make<Ident>(f->loc, "for_expansion"));
      probe->args.push_back(Arg{"", f->loc, probe_addr});
      probe->args.push_back(Arg{"", f->loc, ast_.make<CodeLit>(f->loc)});
      probe->args.push_back(Arg{"", f->loc, flags_arg()});
      bool fits = false;
      Context ctx = save();
      try {
        NoRecover no_recover(*this);  // (errors here are this try's, not a recovery point's)
        fits = pick_overload(probe, cands, "for_expansion", /*builtin_fallback=*/true) != nullptr;
      } catch (const CompileError&) {
      }
      restore(ctx);
      if (fits) subject = ast_.make<Unary>(subject->loc, UnOp::AddrOf, subject);
    }
    Block* body;
    if (f->body->kind == NK::Block) {
      body = static_cast<Block*>(f->body);
    } else {
      body = ast_.make<Block>(f->body->loc);
      body->stmts.push_back(f->body);
    }
    auto* code = ast_.make<CodeLit>(f->body->loc);
    code->code_block = body;
    for_bodies_[body] = f;
    Expr* flags = flags_arg();
    auto* callee = ast_.make<Ident>(f->loc, "for_expansion");
    auto* call = ast_.make<Call>(f->loc, callee);
    call->args.push_back(Arg{"", f->loc, subject});
    call->args.push_back(Arg{"", f->loc, code});
    call->args.push_back(Arg{"", f->loc, flags});
    Expr* e = call;
    For* saved_pending = pending_for_;
    pending_for_ = f;
    remove_targets_.push_back({f, true, insert_removes_.size()});
    Scope* saved_scope = scope_;
    scope_ = new_scope(scope_, proc_);  // the loop's own scope: `it and `it_index go here
    f->scope = scope_;
    with_note(cat("in the for_expansion for ", type_name(t), " (the for at ", sm_.describe(f->loc), ")"), [&] {
      check(e, nullptr);
      return 0;
    });
    scope_ = saved_scope;
    remove_targets_.pop_back();
    pending_for_ = saved_pending;
    if (e->kind != NK::Expansion)
      fail(f->loc, "for_expansion for ", type_name(t), " must be an #expand macro");
    f->expansion = ast_.make<ExprStmt>(f->loc, e);
  }

  // `remove x;`
  void check_remove(Remove* r) {
    for (auto it = remove_targets_.rbegin(); it != remove_targets_.rend(); ++it) {
      For* f = it->loop;
      if (f->it_name != r->name) continue;
      if (!it->expanded) {
        Type* at = f->iterable ? f->iterable->type : nullptr;
        if (!at) fail(r->loc, "cannot remove from a range ('", r->name, "' is a number)");
        if (at->is_fixed_array()) fail(r->loc, "cannot remove from a fixed array (", type_name(at), ")");
        if (!is_lvalue(f->iterable))
          fail(r->loc, "cannot remove from this array: it is not a variable (or other lvalue)");
        if (f->reverse && f->by_pointer) {}  // fine
        r->target = f;
        f->has_remove = true;
        return;
      }
      // A for_expansion: the code of the #insert (remove = { ... }) that inserted this body.
      if (insert_removes_.size() <= it->inserts_depth)
        fail(r->loc, "the for_expansion of this loop does not support 'remove' (it inserts the body without "
                     "#insert (remove = { ... }) body;)");
      const InsertRemove& ir = insert_removes_.back();
      r->lowered = static_cast<Block*>(clone_stmt(ast_, ir.code));
      ContextGuard guard(*this);
      restore(ir.ctx);
      in_run_operand_ = ir.in_run_operand;
      check_block(r->lowered);
      return;
    }
    fail(r->loc, "'remove ", r->name, "': no enclosing for loop with iterator '", r->name, "'");
  }

  void check_return(Return* r) {
    if (defer_depth_ > 0) fail(r->loc, "'return' is not allowed inside defer");
    // A plain return in a macro body leaves the expansion; `return leaves
    // the macro's caller (a procedure, or the expansion of an outer macro).
    size_t level = macros_.size();
    if (r->backtick) {
      if (level == 0) fail(r->loc, "`return is only allowed in the body of an #expand macro");
      const MacroCtx& m = macros_[--level];
      if (m.caller_defer_depth > 0) fail(r->loc, "`return is not allowed in a macro expanded inside defer");
    }
    bool run_operand = level < macros_.size() ? macros_[level].caller_in_run_operand : in_run_operand_;
    if (level > 0) {
      r->expand_target = macros_[level - 1].exp;
    } else {
      if (run_operand) fail(r->loc, "'return' is not allowed in a #run expression");
      if (!proc_) fail(r->loc, "'return' outside of a procedure");
    }
    const auto& rets = r->expand_target ? r->expand_target->macro->type->returns : proc_->type->returns;
    if (r->values.size() == 1 && rets.size() > 1) {
      Type* t = check(r->values[0], nullptr);
      if (t->kind == TypeKind::Tuple && t->elems == rets) return;
    }
    if (r->values.size() != rets.size()) {
      fail(r->loc, "procedure returns ", rets.size(), " value", rets.size() == 1 ? "" : "s", ", but ",
           r->values.size(), " ", r->values.size() == 1 ? "was" : "were", " given");
    }
    for (size_t i = 0; i < rets.size(); ++i) check_value(r->values[i], rets[i]);
  }

  // ------------------------------------------------------------------ conversions

  bool implicit_ok(Type* from, Type* to) {
    if (from == to) return true;
    if (to->kind == TypeKind::Any) return from->kind != TypeKind::Void && from->kind != TypeKind::Tuple;
    // A distinct type converts to and from nothing implicitly (cast or xx it);
    // an isa type converts to its base (and so to what the base converts to).
    if (from->isa && !to->distinct_of) return implicit_ok(from->distinct_of, to);
    if (from->isa && to->distinct_of) {
      for (Type* b = from->distinct_of; b; b = b->isa ? b->distinct_of : nullptr)
        if (b == to) return true;
      return false;
    }
    if (from->distinct_of || to->distinct_of) return false;
    if (!as_path(from, to).empty()) return true;  // #as members
    if (from->is_pointer() && to->is_pointer() && !as_path(from->elem, to->elem).empty()) return true;
    if (from->kind == TypeKind::Int && to->kind == TypeKind::Int) {
      if (from->is_signed == to->is_signed) return from->bits < to->bits;
      return !from->is_signed && to->is_signed && from->bits < to->bits;
    }
    if (from == T.f32 && to == T.f64) return true;  // (distinct types never get here)
    if (from->is_pointer() && to->is_pointer()) {
      if (to->elem == prog_.type_info.info && is_type_info_struct(from->elem)) return true;  // *Type_Info_Struct -> *Type_Info
      return to->elem->kind == TypeKind::Void || from->elem->kind == TypeKind::Void;
    }
    // A Type is a pointer to its Type_Info.
    if (from->kind == TypeKind::TypeT && to->is_pointer() && to->elem == prog_.type_info.info) return true;
    if (is_type_info_ptr(from) && to->kind == TypeKind::TypeT) return true;
    if (from->kind == TypeKind::Array && to->is_view()) {
      return from->array_kind != ArrayKind::View && from->elem == to->elem;
    }
    return false;
  }

  // The #as members that lead from struct `from` to a value of type `to`
  // (field indices, outermost first; empty if none).
  std::vector<int> as_path(Type* from, Type* to, int depth = 0) {
    if (from->kind != TypeKind::Struct || depth > 16) return {};
    complete_type(from, SourceLoc{});
    for (size_t i = 0; i < from->fields.size(); ++i) {
      const StructField& f = from->fields[i];
      if (!f.is_as) continue;
      if (f.type == to) return {(int)i};
      std::vector<int> rest = as_path(f.type, to, depth + 1);
      if (!rest.empty()) {
        rest.insert(rest.begin(), (int)i);
        return rest;
      }
    }
    return {};
  }

  // A conversion through #as members: `d` (a Derived) as a Base is `d.base`,
  // and a *Derived as a *Base is `*d.base`. Returns false if there is none.
  bool apply_as(Expr*& e, Type* to) {
    Type* from = e->type;
    bool ptr = from->is_pointer() && to->is_pointer();
    std::vector<int> path = ptr ? as_path(from->elem, to->elem) : as_path(from, to);
    if (path.empty()) return false;
    Type* t = ptr ? from->elem : from;
    Expr* cur = e;
    bool through = ptr;
    for (int i : path) {
      const StructField& f = t->fields[i];
      auto* m = ast_.make<Member>(e->loc, cur, f.name);
      m->mkind = MemberKind::Field;
      m->field_path = {i};
      m->through_pointer = through;
      m->type = f.type;
      through = false;
      cur = m;
      t = f.type;
    }
    if (ptr) {
      auto* a = ast_.make<Unary>(e->loc, UnOp::AddrOf, cur);
      a->type = to;
      cur = a;
    }
    e = cur;
    return true;
  }

  void coerce(Expr*& e, Type* to) {
    Type* from = e->type;
    if (from == to) return;
    // A string constant is zero-terminated: it converts to *u8 (for C).
    if (from->kind == TypeKind::String && e->is_const() && e->cv.kind == ConstValue::String &&
        to->is_pointer() && to->elem == T.u8) {
      Expr* data = ast_.make<Member>(e->loc, e, "data");
      check(data, nullptr);
      e = data;
      return;
    }
    if (to->kind == TypeKind::Any) {
      if (from->kind == TypeKind::Code)
        fail(e->loc, "a Code value cannot be converted to Any (Code only exists at compile time)");
      if (from->is_untyped()) default_untyped(e);
      if (e->type->kind == TypeKind::Any) return;
      if (e->type->kind == TypeKind::Void) fail(e->loc, "cannot pass a void expression as Any");
      e = ast_.make<ImplicitConv>(e->loc, e, to);
      return;
    }
    if (from->kind == TypeKind::UntypedInt) {
      if (to->kind == TypeKind::Int) {
        if (!int_fits(e->cv.i, to))
          fail(e->loc, "constant ", i128_str(e->cv.i), " does not fit in ", type_name(to));
        e->type = to;
        return;
      }
      if (to->kind == TypeKind::Float) {
        e->cv = ConstValue::of_float((double)e->cv.i);
        if (to->is_f32()) e->cv.f = (float)e->cv.f;
        e->type = to;
        return;
      }
      if (to->is_enum() && to->is_flags) {
        // enum_flags accept raw integer constants (e.g. `(f & .A) != 0`).
        if (!int_fits(e->cv.i, to->elem))
          fail(e->loc, "constant ", i128_str(e->cv.i), " does not fit in ", type_name(to));
        e->type = to;
        return;
      }
      fail(e->loc, "cannot use an integer constant as ", type_name(to));
    }
    if (from->kind == TypeKind::UntypedFloat) {
      if (to->kind == TypeKind::Float) {
        if (to->is_f32()) e->cv.f = (float)e->cv.f;
        e->type = to;
        return;
      }
      fail(e->loc, "cannot use a float constant as ", type_name(to));
    }
    if (from->kind == TypeKind::Null) {
      if (to->is_pointer() || to->is_proc()) {
        e->type = to;
        return;
      }
      fail(e->loc, "cannot use null as ", type_name(to));
    }
    if (apply_as(e, to)) return;
    if (implicit_ok(from, to)) {
      e = ast_.make<ImplicitConv>(e->loc, e, to);
      return;
    }
    std::string want = type_name(to), got = type_name(from);
    if (want == got) {  // two types of one name (instances of a module, or files' #scope_file types)
      want += declared_at(to);
      got += declared_at(from);
    }
    fail(e->loc, "type mismatch: expected ", want, ", got ", got);
  }

  // " (declared at file:line)" for a struct, enum or distinct type, else empty.
  std::string declared_at(const Type* t) {
    auto it = def_locs_.find(t);
    if (it == def_locs_.end() || it->second.file >= sm_.count()) return "";
    std::string path = sm_.get(it->second.file).path;
    for (const auto& f : prog_.files)  // a module instance made by an import with arguments
      if (f.id == it->second.file && f.unit > 0 && prog_.modules[(size_t)f.unit].args)
        return cat(" (declared at ", path, ":", it->second.line, ", in the instance of module \"",
                   prog_.modules[(size_t)f.unit].name, "\" imported with arguments)");
    return cat(" (declared at ", path, ":", it->second.line, ")");
  }

  void default_untyped(Expr*& e) {
    switch (e->type->kind) {
      case TypeKind::UntypedInt:
        if (!int_fits(e->cv.i, T.s64))
          fail(e->loc, "constant ", i128_str(e->cv.i), " does not fit in int (s64); cast it to u64");
        e->type = T.s64;
        return;
      case TypeKind::UntypedFloat:
        e->type = T.f32;  // Jai float literals default to float32
        e->cv.f = (float)e->cv.f;
        return;
      case TypeKind::Null:
        e->type = T.void_ptr;
        return;
      default:
        return;
    }
  }

  // ------------------------------------------------------------------ expressions

  // Checks an expression; the result may be untyped, a tuple, or void.
  SourceLoc use_loc_;  // the latest identifier or call checked (#compiler errors point there)
  std::unordered_map<std::string, Type*> code_node_types_;  // module Compiler's Code_* structs

  // The Code_* and Message_* types, from the scope of the call (module Compiler).
  void load_code_node_types(SourceLoc loc) {
    if (!code_node_types_.empty()) return;
    for (const char* tn : {"Code_Node", "Code_Literal", "Code_Ident", "Code_Unary_Operator", "Code_Binary_Operator",
                           "Code_Argument", "Code_Procedure_Call", "Code_Cast", "Code_Array_Subscript",
                           "Code_If_Expression", "Code_Block", "Code_Declaration", "Code_If", "Code_While", "Code_For",
                           "Code_Return", "Code_Break_Continue", "Code_Defer", "Code_Note", "Code_Struct",
                           "Code_Procedure_Header", "Code_Struct_Literal_Info", "Code_Array_Literal_Info",
                           "Code_Case", "Code_Directive", "Code_Directive_Insert", "Code_Directive_Assert",
                           "Code_Procedure_Body", "Code_Type_Instantiation", "Code_Enum", "Code_Using",
                           "Code_Push_Context", "Code_Compound_Declaration", "Code_Comma_Separated_Arguments",
                           "Code_Remove", "Code_Asm", "Message", "Message_Typechecked", "Message_Phase",
                           "Message_Import", "Message_File", "Message_Complete"}) {
      Found f = find(tn, loc);
      if (!f.sym || f.sym->kind != SymKind::Type) fail(loc, "internal error: module Compiler has no '", tn, "'");
      resolve(f.sym);
      complete_type(f.sym->cv.t, loc);
      code_node_types_[tn] = f.sym->cv.t;
    }
  }

  // `p` (#compiler) is used by code that goes into the program.
  [[noreturn]] void compiler_proc_used(ProcLit* p, SourceLoc at) {
    fail(at, "'", p->name.empty() ? std::string("procedure") : p->name, "' is a #compiler procedure: it only runs at "
         "compile time (in #run, #insert or #modify code, or in another #compiler procedure), but this is code that "
         "goes into the program\n    note: '", p->name, "' is declared at ", sm_.describe(p->loc));
  }
  Type* check(Expr*& e, Type* hint) {
    // Checking is idempotent: an expression is checked once (e.g. call
    // arguments are checked before an overload is chosen).
    if (e->type) return e->type;
    if (e->kind == NK::Ident || e->kind == NK::Call) use_loc_ = e->loc;
    SourceLoc at = e->loc;
    Expr* orig = e;
    Type* t = check_inner(e, hint);
    e->type = t;
    if (replaced_types_ && orig != e) (*replaced_types_)[orig] = t;
    if (!comptime_) {  // code for the program: no #compiler procedures
      Expr* callee = e->kind == NK::Call ? static_cast<Call*>(e)->callee : e;
      if (callee && callee->kind == NK::Ident) {
        Symbol* s = static_cast<Ident*>(callee)->sym;
        if (s && s->kind == SymKind::Proc && s->proc && s->proc->is_compiler) compiler_proc_used(s->proc, at);
      }
    }
    return t;
  }

  // Checks an expression used as a single value (extracts the first value of a
  // multi-value call); the result may still be untyped.
  Type* check_rv(Expr*& e, Type* hint) {
    Type* t = check(e, hint);
    if (t->kind == TypeKind::Tuple) {
      auto* g = ast_.make<TupleGet>(e->loc, e, 0);
      g->type = t->elems[0];
      e = g;
      t = g->type;
    }
    if (t->kind == TypeKind::Void) fail(e->loc, "expression does not produce a value");
    return t;
  }

  void check_rv_allow_void(Expr*& e) { check(e, nullptr); }

  // Checks an expression used as a value of type `target` (or its natural type
  // if `target` is null), inserting conversions as needed.
  Type* check_value(Expr*& e, Type* target) {
    check_rv(e, target);
    if (target) coerce(e, target);
    else default_untyped(e);
    return e->type;
  }

  void check_cond(Expr*& e) {
    Type* t = check_value(e, nullptr);
    switch (t->kind) {
      case TypeKind::Bool: case TypeKind::Int: case TypeKind::Pointer: case TypeKind::Enum:
      case TypeKind::Proc: case TypeKind::Float:
        return;
      default:
        fail(e->loc, "condition must be a bool, number or pointer, not ", type_name(t));
    }
  }

  Type* resolve_type(Expr*& e) {
    check(e, nullptr);
    if (!e->is_const() || e->cv.kind != ConstValue::TypeV) fail(e->loc, "expected a type");
    return e->cv.t;
  }

  bool is_lvalue(Expr* e) {
    switch (e->kind) {
      case NK::Ident: return static_cast<Ident*>(e)->sym->kind == SymKind::Var;
      case NK::Unary: return static_cast<Unary*>(e)->op == UnOp::Deref;
      case NK::Index: {
        auto* i = static_cast<Index*>(e);
        if (i->base->type->is_fixed_array()) return is_lvalue(i->base);
        return true;
      }
      case NK::Member: {
        auto* m = static_cast<Member*>(e);
        switch (m->mkind) {
          case MemberKind::Field:
          case MemberKind::ArrayCount:
          case MemberKind::ArrayData:
          case MemberKind::ArrayAllocated:
          case MemberKind::ArrayAllocator:
          case MemberKind::StringCount:
          case MemberKind::StringData:
            if (m->base->type->is_fixed_array() && !m->through_pointer) return false;
            return m->through_pointer || is_lvalue(m->base);
          default:
            return false;
        }
      }
      default: return false;
    }
  }

  Type* check_inner(Expr*& e, Type* hint) {
    switch (e->kind) {
      case NK::IntLit: {
        auto* l = static_cast<IntLit*>(e);
        e->cv = ConstValue::of_int((i128)l->value);
        return T.untyped_int;
      }
      case NK::FloatLit:
        e->cv = ConstValue::of_float(static_cast<FloatLit*>(e)->value);
        if (int bits = static_cast<FloatLit*>(e)->bits) return bits == 64 ? T.f64 : T.f32;
        return T.untyped_float;
      case NK::StringLit:
        e->cv = ConstValue::of_string(static_cast<StringLit*>(e)->value);
        return T.string_t;
      case NK::BoolLit:
        e->cv = ConstValue::of_bool(static_cast<BoolLit*>(e)->value);
        return T.bool_t;
      case NK::NullLit:
        e->cv = ConstValue::null();
        return T.null_t;
      case NK::Ident: {
        auto* id = static_cast<Ident*>(e);
        if (id->backtick && !id->sym) return check_backtick_name(e, hint);
        return check_name(e, hint);
      }
      case NK::Unary: {
        auto* u = static_cast<Unary*>(e);
        Type* t = check_unary(u, hint);
        if (u->overload) {
          e = u->overload;
          return e->type;
        }
        return t;
      }
      case NK::Binary: {
        auto* b = static_cast<Binary*>(e);
        Type* t = check_binary(b, hint);
        if (b->overload) {  // rewritten into a call of `operator<op>`
          e = b->overload;
          return e->type;
        }
        return t;
      }
      case NK::Call: {
        auto* c = static_cast<Call*>(e);
        Type* t = check_call(c, hint);
        if (c->expansion) e = c->expansion;  // a call of an #expand macro
        return t;
      }
      case NK::Index: {
        auto* ix = static_cast<Index*>(e);
        Type* t = check_index(ix);
        if (ix->overload) {
          e = ix->overload;
          return e->type;
        }
        return t;
      }
      case NK::Member: {
        auto* m = static_cast<Member*>(e);
        if (m->base)
          if (Scope* ms = module_of(m->base)) {  // Module.name
            auto it = ms->syms.find(m->name);
            Symbol* s = it == ms->syms.end() ? nullptr : exported_sym(it->second);
            if (!s) {
              Found u = find_using(ms, m->name, /*exported_only=*/true, m->loc);
              if (u.via) {
                auto* base = ast_.make<Ident>(m->loc, u.via->name);
                base->sym = u.via;
                m->base = base;
                return check_member(m, hint);
              }
              if (u.enum_type) {
                m->base = nullptr;
                return enum_member(m, u.enum_type);
              }
              s = module_member(ms, m);  // reports the error
            }
            if (s->overloads.size() > 1) {
              Symbol* pick = nullptr;
              for (Symbol* o : s->overloads) {
                resolve(o);
                if (hint && o->type == hint) pick = o;
              }
              if (!pick) fail(m->loc, "'", m->name, "' is overloaded; the expected procedure type is needed to pick one");
              s = pick;
            }
            auto* id = ast_.make<Ident>(m->loc, m->name);
            id->sym = s;
            e = id;
            return check_ident(id, hint);
          }
        if (m->base)
          if (Symbol* s = member_constant(m)) {  // S.N / value.N: a constant of the struct
            auto* id = ast_.make<Ident>(m->loc, m->name);
            if (s->overloads.size() > 1) {
              Symbol* pick = nullptr;
              for (Symbol* o : s->overloads) {
                resolve(o);
                if (hint && o->type == hint) pick = o;
              }
              if (!pick) fail(m->loc, "'", m->name, "' is overloaded; the expected procedure type is needed to pick one");
              s = pick;
            }
            id->sym = s;
            e = id;
            return check_ident(id, hint);
          }
        return check_member(m, hint);
      }
      case NK::Cast: return check_cast(static_cast<Cast*>(e));
      case NK::AutoCast: {
        auto* a = static_cast<AutoCast*>(e);
        if (!hint || hint->is_untyped() || hint->kind == TypeKind::Any)
          fail(e->loc, "cannot infer the target type of 'xx' here");
        auto* c = ast_.make<Cast>(e->loc, nullptr, a->operand);
        Type* t = do_cast(c, hint);
        e = c;
        return t;
      }
      case NK::StructLit: return check_struct_lit(static_cast<StructLit*>(e), hint);
      case NK::ArrayLit: return check_array_lit(static_cast<ArrayLit*>(e), hint);
      case NK::ProcLit: {
        auto* p = static_cast<ProcLit*>(e);
        if (p->is_poly || p->poly_returns) {  // `f: (int) -> int = (x: $T) -> T {...};`: the instance for that type
          if (!hint || !hint->is_proc())
            fail(e->loc, "a polymorphic procedure literal can only be used where a procedure type is expected "
                 "(f: (int) -> int = (x: $T) -> T {...};), or declared as a named constant");
          if (p->name.empty()) p->name = "polymorphic procedure literal";
          validate_poly_proc(p);
          Symbol* tmpl = new_symbol(p->name, SymKind::PolyProc, p->loc);
          tmpl->scope = scope_;
          tmpl->proc = p;
          tmpl->state = Symbol::State::Resolved;
          Symbol* inst = poly_for_type(tmpl, hint, e->loc);
          use_instance(inst, e->loc);
          e = inst->proc;
          return inst->type;
        }
        if (lambda_hint_ != hint) {  // (infer_poly sets the hint itself, with lambda_hint_results_)
          lambda_hint_ = hint && hint->is_proc() ? hint : nullptr;
          lambda_hint_results_ = true;
        }
        define_proc(p);
        return p->type;
      }
      case NK::StructDef:
        if (!static_cast<StructDef*>(e)->params.empty())
          fail(e->loc, "a polymorphic struct must be declared as a named constant (Name :: struct ($T: Type) {...})");
        e->cv = ConstValue::of_type(define_struct(static_cast<StructDef*>(e), ""));
        return T.type_t;
      case NK::EnumDef:
        e->cv = ConstValue::of_type(define_enum(static_cast<EnumDef*>(e), ""));
        return T.type_t;
      case NK::PtrType: {
        auto* p = static_cast<PtrType*>(e);
        e->cv = ConstValue::of_type(T.pointer_to(resolve_type(p->elem)));
        return T.type_t;
      }
      case NK::ArrType: return check_arr_type(static_cast<ArrType*>(e));
      case NK::ProcType: {
        auto* p = static_cast<ProcTypeExpr*>(e);
        std::vector<Type*> ps, rs;
        for (Expr*& x : p->params) ps.push_back(resolve_type(x));
        for (Expr*& x : p->returns) {
          Type* r = resolve_type(x);
          if (r->kind != TypeKind::Void) rs.push_back(r);
        }
        if (p->c_call) {
          if (p->vararg >= 0 && p->vararg != (int)ps.size() - 1)
            fail(e->loc, "the C variadic parameter must be the last parameter of a #c_call procedure type");
          if (rs.size() > 1) fail(e->loc, "#c_call/#foreign procedures cannot return multiple values");
          for (size_t i = 0; i < ps.size(); ++i)
            if ((int)i != p->vararg) check_c_type(ps[i], p->params[i]->loc, false);
          if (rs.size() == 1) check_c_type(rs[0], e->loc, true);
        }
        e->cv = ConstValue::of_type(T.proc(ps, rs, p->c_call, p->vararg));
        return T.type_t;
      }
      case NK::Ifx: return check_ifx(static_cast<Ifx*>(e), hint);
      case NK::ImplicitConv:
      case NK::TupleGet:
        return e->type;
      case NK::Library:
        fail(e->loc, "a library can only be bound to a constant");
      case NK::CodeLit: {
        auto* cl = static_cast<CodeLit*>(e);
        CodeEntry ce;
        ce.expr = cl->code_expr;
        ce.block = cl->code_block;
        ce.loc = cl->loc;
        ce.scope = scope_;
        ce.macro_id = macros_.empty() ? 0 : macros_.back().id;
        codes_.push_back(ce);
        e->cv = ConstValue::code((i128)codes_.size());
        return T.code_t;
      }
      case NK::Expansion:
        return e->type;
      case NK::Directive: {
        auto* d = static_cast<DirectiveExpr*>(e);
        if (d->name == "run") return check_run(d, hint, /*statement=*/false);
        if (d->name == "insert") return check_insert_expr(e, hint);
        if (d->name == "location") return check_location(d);
        if (d->name == "caller_location") {
          if (!in_param_default_)
            fail(e->loc, "#caller_location is only allowed as a parameter's default value (loc := #caller_location)");
          // Never used: every call that leaves the argument out passes its own
          // location instead (caller_location_at).
          e->type = source_loc_t_;
          e->cv = location_value(e->loc);
          return e->type;
        }
        if (d->name == "caller_code") {
          if (!in_param_default_)
            fail(e->loc, "#caller_code is only allowed as a parameter's default value (code := #caller_code)");
          // Never used: every call that leaves the argument out passes itself instead (caller_code_of).
          e->type = T.code_t;
          e->cv = ConstValue::code(0);
          return e->type;
        }
        if (d->name == "module_argument") {  // an #import's module parameter: checked where the import is
          {
            ContextGuard guard(*this);
            scope_ = prog_.modules.at((size_t)d->arg_unit).scope;
            proc_ = nullptr;
            loops_.clear();
            macros_.clear();
            check(d->operand, hint);
          }
          if (!d->operand->is_const())
            fail(d->operand->loc, "a module parameter's value must be a compile-time constant");
          e->cv = d->operand->cv;
          return d->operand->type;
        }
        if (d->name == "compile_time") {  // true in code run at compile time; not a constant
          if (!proc_) fail(e->loc, "#compile_time is only allowed inside a procedure");
          return T.bool_t;
        }
        if (d->name == "this") return check_this(e);
        if (d->name == "Context") {
          ensure_context_support();
          complete_type(context_type_, d->loc);
          e->cv = ConstValue::of_type(context_type_);
          return T.type_t;
        }
        if (d->name == "procedure_name") {
          if (!proc_) fail(e->loc, "#procedure_name is only allowed inside a procedure");
          e->cv = ConstValue::of_string(proc_->name);
          return T.string_t;
        }
        if (d->name == "procedure_of_call") return check_procedure_of_call(d);
        if (d->name == "exists") {
          e->cv = ConstValue::of_bool(name_exists(d->operand));
          return T.bool_t;
        }
        if (d->name == "distinct" || d->name == "isa")
          fail(e->loc, "a distinct type must be declared as a named constant: Name :: #type,", d->name, " T;");
        if (d->name == "bake_arguments" || d->name == "bake_constants")
          fail(e->loc, "#", d->name, " must be the value of a constant: name :: #", d->name, " f(...);");
        if (d->name.rfind("import:", 0) == 0) fail(e->loc, "named #import is only supported as `Name :: #import \"...\";`");
        fail(e->loc, "#", d->name, " is not supported here");
      }
      default:
        fail(e->loc, "unexpected node in expression");
    }
  }

  // `#procedure_of_call(f(args))`: the procedure the call would call, as a
  // constant procedure value, without calling it. The call is checked as
  // usual (overloads, polymorphic instances, defaults), so its arguments are
  // typechecked but never evaluated. Its type is the procedure's own (a
  // polymorphic instance's without its compile-time parameters).
  Type* check_procedure_of_call(DirectiveExpr* d) {
    auto* c = static_cast<Call*>(d->operand);
    check_call(c, nullptr);
    if (c->expansion) fail(d->loc, "#procedure_of_call of an #expand macro: a macro is expanded, not called");
    if (c->builtin != Builtin::None)
      fail(d->loc, "#procedure_of_call of a built-in procedure, which has no procedure value");
    ProcLit* p = nullptr;
    if (c->callee->kind == NK::Ident && static_cast<Ident*>(c->callee)->sym &&
        static_cast<Ident*>(c->callee)->sym->kind == SymKind::Proc)
      p = static_cast<Ident*>(c->callee)->sym->proc;
    if (!p) fail(d->loc, "#procedure_of_call needs a call of a named procedure, not of a procedure value");
    want_proc(p);
    d->cv = ConstValue::procedure(p);
    d->type = c->proc_type;
    return d->type;
  }

  // The procedure initializer_of(t) returns: `(p: *t) { p.* = <t's default>; }`,
  // made once per type, in a scope of its own where `__T` is t.
  ProcLit* initializer_proc(Type* t) {
    auto it = initializers_.find(t);
    if (it != initializers_.end()) {
      want_proc(it->second);
      return it->second;
    }
    uint32_t file = sm_.add("<initializer_of(" + type_name(t) + ")>",
                            "(p: *__T) #no_context { value: __T; p.* = value; }");
    auto* p = static_cast<ProcLit*>(parse_source_expr(ast_, sm_, file));
    p->name = "initializer_of(" + type_name(t) + ")";
    initializers_[t] = p;
    ContextGuard guard(*this);
    Scope* sc = new_scope(core_, nullptr);
    Symbol* s = declare(sc, "__T", SymKind::Type, SourceLoc{});
    s->type = T.type_t;
    s->cv = ConstValue::of_type(t);
    s->state = Symbol::State::Resolved;
    scope_ = sc;
    proc_ = nullptr;
    loops_.clear();
    macros_.clear();
    in_run_operand_ = false;
    Expr* e = p;
    check(e, nullptr);
    want_proc(p);
    return p;
  }

  // `name :: #bake_arguments f(a = v, ...)` / `#bake_constants f(N = v, T = type)`:
  // a copy of procedure f whose named parameters (or, for $T type variables,
  // types) are the given constants. The copy lives in a scope of its own that
  // declares them; it is polymorphic if f still has unbound variables.
  void bake_proc(Symbol* s, DirectiveExpr* de) {
    auto* c = static_cast<Call*>(de->operand);
    const std::string& what = de->name;
    bool constants_only = what == "bake_constants";
    Symbol* fs = nullptr;
    if (c->callee->kind == NK::Ident) {
      fs = find(static_cast<Ident*>(c->callee)->name, c->callee->loc).sym;
    } else if (c->callee->kind == NK::Member && static_cast<Member*>(c->callee)->base) {
      if (Scope* ms = module_of(static_cast<Member*>(c->callee)->base))
        fs = module_member(ms, static_cast<Member*>(c->callee));
    }
    if (!fs) fail(c->callee->loc, "#", what, " needs the name of a procedure");
    resolve(fs);
    if (fs->kind != SymKind::Proc && fs->kind != SymKind::PolyProc)
      fail(c->callee->loc, "#", what, ": '", fs->name, "' is not a procedure");
    if (fs->overloads.size() > 1) fail(c->callee->loc, "#", what, ": '", fs->name, "' is overloaded");
    ProcLit* src = fs->proc;
    if (src->is_foreign) fail(c->callee->loc, "#", what, ": cannot bake the arguments of a #foreign procedure");
    if (src->is_macro) fail(c->callee->loc, "#", what, ": cannot bake the arguments of an #expand macro");
    auto* p = static_cast<ProcLit*>(clone_expr(ast_, src));
    p->name = s->name;
    // The values, in the scope of the declaration.
    for (auto& a : c->args) {
      if (a.name.empty())
        fail(a.value->loc, "#", what, " takes named arguments: #", what, " ", fs->name, "(name = value)");
      if (a.spread) fail(a.value->loc, "#", what, ": '..' is not allowed here");
      check_rv(a.value, nullptr);  // untyped constants take the parameter's type
      if (!a.value->is_const())
        fail(a.value->loc, "#", what, ": the value of '", a.name, "' must be a compile-time constant");
    }
    Scope* sc = new_scope(fs->scope, fs->scope->proc);
    ContextGuard guard(*this);
    scope_ = sc;
    auto bind = [&](const std::string& name, SourceLoc loc, Type* t, const ConstValue& v) {
      if (sc->syms.count(name)) fail(loc, "#", what, ": '", name, "' is given twice");
      bool is_type = v.kind == ConstValue::TypeV;
      Symbol* k = declare(sc, name, is_type ? SymKind::Type : SymKind::Const, loc);
      k->type = is_type ? T.type_t : t;
      k->cv = v;
      k->state = Symbol::State::Resolved;
    };
    auto unpoly = [&](const std::string& name) {  // `$name` in the remaining parameters is now plain `name`
      auto f = [&](Ident* id) { if (id->name == name) id->poly = false; };
      for (Decl* d : p->params) for_each_poly(d->type_expr, f);
    };
    for (auto& a : c->args) {
      auto pi = std::find_if(p->params.begin(), p->params.end(),
                             [&](Decl* d) { return d->names[0].name == a.name; });
      if (pi == p->params.end()) {
        bool type_var = false;
        auto f = [&](Ident* id) { type_var |= id->name == a.name; };
        for (Decl* d : p->params) for_each_poly(d->type_expr, f);
        if (!type_var)
          fail(a.name_loc, "#", what, ": '", fs->name, "' has no parameter or type variable named '", a.name, "'");
        if (a.value->cv.kind != ConstValue::TypeV)
          fail(a.value->loc, "#", what, ": type variable '", a.name, "' needs a type");
        bind(a.name, a.name_loc, T.type_t, a.value->cv);
        unpoly(a.name);
        continue;
      }
      Decl* d = *pi;
      if (constants_only && !d->is_baked && !d->auto_bake)
        fail(a.name_loc, "#bake_constants: '", a.name, "' is not a compile-time parameter ($", a.name,
             "); use #bake_arguments");
      if (d->is_vararg) fail(a.name_loc, "#", what, ": cannot bake variadic parameter '", a.name, "'");
      if (d->is_using) fail(a.name_loc, "#", what, ": cannot bake 'using' parameter '", a.name, "'");
      Expr* v = a.value;
      if (!d->type_expr) {  // `x := 3`: the default's type
        Expr* def = d->values[0];
        Type* t = check_value(def, nullptr);
        if (t->is_untyped()) { default_untyped(def); t = def->type; }
        coerce(v, t);
      } else if (Ident* tv = find_poly(d->type_expr)) {
        if (d->type_expr != tv)
          fail(a.name_loc, "#", what, ": cannot bake parameter '", a.name, "' of polymorphic type ",
               pattern_str(d->type_expr), " (only of type $T)");
        default_untyped(v);
        if (sc->syms.count(tv->name) == 0) bind(tv->name, tv->loc, T.type_t, ConstValue::of_type(v->type));
        unpoly(tv->name);
      } else {
        Type* t = resolve_type(d->type_expr);
        coerce(v, t);
      }
      if (!v->is_const())
        fail(v->loc, "#", what, ": the value of '", a.name, "' must be a compile-time constant");
      bind(a.name, a.name_loc, v->type, v->cv);
      p->params.erase(pi);
    }
    p->is_poly = false;
    for (Decl* d : p->params) p->is_poly |= d->is_baked || d->auto_bake || find_poly(d->type_expr);
    p->poly_returns = false;
    for (auto& r : p->returns) p->poly_returns |= find_poly(r.type_expr) != nullptr;
    s->scope = sc;
    s->proc = p;
    s->decl->values[s->decl_index] = p;  // from now on an ordinary procedure declaration
    if (p->is_poly || p->poly_returns) {
      validate_poly_proc(p);
      s->kind = SymKind::PolyProc;
      return;
    }
    s->kind = SymKind::Proc;
    define_proc(p);
    s->type = p->type;
  }

  // The procedures a #run result refers to get code.
  void want_const_procs(const ConstValue& v) {
    std::unordered_set<const void*> seen;  // (baked objects can form cycles)
    want_const_procs(v, seen);
  }
  void want_const_procs(const ConstValue& v, std::unordered_set<const void*>& seen) {
    if (v.kind == ConstValue::Proc) want_proc(v.proc);
    if (v.kind == ConstValue::Pointer && v.elems && !seen.insert(v.elems.get()).second) return;
    if ((v.kind == ConstValue::Aggregate || v.kind == ConstValue::Pointer) && v.elems)
      for (const ConstValue& e : *v.elems) want_const_procs(e, seen);
  }

  // `#asm { ... }`: instructions separated by ';' or newlines (`//` comments
  // allowed). In an instruction, the mnemonic (the first word) and words
  // after a '.' are kept; any other identifier that names a variable becomes
  // an operand, a named integer constant its value, and other names
  // (registers, CSRs, labels) stay as written. A line in quotes is passed on
  // unchanged.
  void check_asm(AsmStmt* a) {
    if (in_run_operand_ || !proc_) fail(a->loc, "#asm is only allowed in a procedure body");
    // Labels defined in the block (`name:` at the start of an instruction) are
    // made unique to each copy of it (inlining, macros): `name${:uid}`.
    std::unordered_set<std::string> labels;
    {
      bool start = true;
      for (size_t k = 0; k < a->text.size(); ++k) {
        char c = a->text[k];
        if (c == '\n' || c == ';') { start = true; continue; }
        if (c == ' ' || c == '\t' || c == '\r') continue;
        if (start && (std::isalpha((unsigned char)c) || c == '_')) {
          size_t e = k;
          while (e < a->text.size() && (std::isalnum((unsigned char)a->text[e]) || a->text[e] == '_')) ++e;
          if (e < a->text.size() && a->text[e] == ':' && a->text.compare(e, 3, "===") != 0) {
            // (not `name: gpr` / `name: vec`, a register declaration)
            size_t w = a->text.find_first_not_of(" \t", e + 1);
            bool decl = w != std::string::npos && (a->text.compare(w, 3, "gpr") == 0 || a->text.compare(w, 3, "vec") == 0) &&
                        (w + 3 >= a->text.size() || !(std::isalnum((unsigned char)a->text[w + 3]) || a->text[w + 3] == '_'));
            if (!decl) labels.insert(a->text.substr(k, e - k));
          }
          k = e - 1;
        }
        start = false;
      }
    }
    std::vector<std::string> out;
    std::unordered_map<Symbol*, size_t> index;
    std::unordered_map<std::string, size_t> declared;  // registers declared in the block
    std::unordered_set<std::string> literal;
    // The operand for variable s (added on first use).
    auto var_operand = [&](Symbol* s) {
      auto it = index.find(s);
      if (it == index.end()) {
        it = index.emplace(s, a->operands.size()).first;
        AsmStmt::Operand op;
        op.var = s;
        op.name = s->name;
        a->operands.push_back(op);
      }
      return it->second;
    };
    // A variable usable as an operand.
    auto check_operand_var = [&](Symbol* s, const std::string& word, SourceLoc wl) {
      resolve(s);
      Type* vt = const_cast<Type*>(s->type->underlying());
      bool ok = vt->kind == TypeKind::Int || vt->kind == TypeKind::Enum || vt->is_pointer() ||
                vt->kind == TypeKind::Float;
      if (!ok)
        fail(wl, "#asm: variable '", word, "' has type ", type_name(s->type),
             "; only integers, enums, floats and pointers can be operands (use a pointer to the value)");
      if (s->is_context) fail(wl, "#asm: 'context' cannot be an operand");
    };
    // `name: gpr;`, `name: vec;` (`=== reg` pins it) and `variable === reg;`:
    // declarations, not instructions. Returns whether `line` is one.
    auto declaration = [&](std::string line, SourceLoc dl) {
      size_t cmt = line.find("//");
      if (cmt != std::string::npos) line.resize(cmt);
      std::vector<std::string> w;  // words and the tokens ':' and '==='
      for (size_t k = 0; k < line.size();) {
        char ch = line[k];
        if (ch == ' ' || ch == '\t' || ch == '\r') { ++k; continue; }
        if (std::isalnum((unsigned char)ch) || ch == '_') {
          size_t e = k;
          while (e < line.size() && (std::isalnum((unsigned char)line[e]) || line[e] == '_')) ++e;
          w.push_back(line.substr(k, e - k));
          k = e;
        } else if (line.compare(k, 3, "===") == 0) {
          w.push_back("===");
          k += 3;
        } else if (ch == ':') {
          w.push_back(":");
          ++k;
        } else {
          return false;
        }
      }
      auto is_word = [](const std::string& x) { return !x.empty() && (std::isalpha((unsigned char)x[0]) || x[0] == '_'); };
      if (w.size() >= 3 && is_word(w[0]) && w[1] == ":" && (w[2] == "gpr" || w[2] == "vec") &&
          (w.size() == 3 || (w.size() == 5 && w[3] == "===" && is_word(w[4])))) {
        if (declared.count(w[0])) fail(dl, "#asm: register '", w[0], "' is declared twice");
        AsmStmt::Operand op;
        op.name = w[0];
        op.vec = w[2] == "vec";
        if (w.size() == 5) op.pin = w[4];
        declared[w[0]] = a->operands.size();
        a->operands.push_back(op);
        return true;
      }
      if (w.size() == 3 && is_word(w[0]) && w[1] == "===" && is_word(w[2])) {
        auto d = declared.find(w[0]);
        if (d != declared.end()) {
          a->operands[d->second].pin = w[2];
          return true;
        }
        Found f = find(w[0], dl);
        if (!f.sym || f.sym->kind != SymKind::Var || f.via || f.enum_type)
          fail(dl, "#asm: '", w[0], "' is not a variable or a register declared in the block, so it cannot be pinned");
        check_operand_var(f.sym, w[0], dl);
        size_t k = var_operand(f.sym);
        if (!a->operands[k].pin.empty() && a->operands[k].pin != w[2])
          fail(dl, "#asm: '", w[0], "' is pinned to two registers");
        a->operands[k].pin = w[2];
        return true;
      }
      return false;
    };
    const std::string& t = a->text;
    SourceLoc loc = a->text_loc;
    size_t i = 0;
    std::string cur;
    bool at_mnemonic = true;
    bool in_bytes = false;  // a `#bytes` line: constants only
    auto finish = [&] {
      size_t b = cur.find_first_not_of(" \t\r"), e = cur.find_last_not_of(" \t\r");
      if (b != std::string::npos) out.push_back(cur.substr(b, e - b + 1));
      cur.clear();
      at_mnemonic = true;
      in_bytes = false;
    };
    auto escape = [](char c) { return c == '$' ? std::string("$$") : std::string(1, c); };
    while (i < t.size()) {
      char c = t[i];
      if (c == '\n' || c == ';') {
        finish();
        if (c == '\n') { ++loc.line; loc.col = 0; }
        ++i;
        continue;
      }
      if (c == '/' && i + 1 < t.size() && t[i + 1] == '/') {
        while (i < t.size() && t[i] != '\n') ++i;
        continue;
      }
      if (c == '/' && i + 1 < t.size() && t[i + 1] == '*') {
        size_t e = t.find("*/", i + 2);
        for (size_t k = i; k < (e == std::string::npos ? t.size() : e); ++k)
          if (t[k] == '\n') { ++loc.line; loc.col = 0; }
        i = e == std::string::npos ? t.size() : e + 2;
        continue;
      }
      if (c == '"' && cur.find_first_not_of(" \t\r") == std::string::npos) {  // a raw line
        size_t e = t.find('"', i + 1);
        if (e == std::string::npos) fail(loc, "#asm: unterminated string");
        cur.clear();
        for (size_t k = i + 1; k < e; ++k) cur += t[k] == '\\' && k + 1 < e && t[k + 1] == 'n' ? (++k, '\n') : t[k];
        finish();
        i = e + 1;
        continue;
      }
      if (at_mnemonic && cur.find_first_not_of(" \t\r") == std::string::npos) {
        size_t e = t.find_first_of(";\n", i);
        if (e == std::string::npos) e = t.size();
        if (declaration(t.substr(i, e - i), loc)) {
          i = e;
          cur.clear();
          continue;
        }
      }
      // `#bytes 0x0f, 0x0b`: the bytes themselves (integers or named integer
      // constants), as an assembler `.byte` directive.
      if (c == '#' && at_mnemonic && cur.find_first_not_of(" \t\r") == std::string::npos &&
          t.compare(i, 6, "#bytes") == 0 &&
          (i + 6 >= t.size() || !(std::isalnum((unsigned char)t[i + 6]) || t[i + 6] == '_'))) {
        size_t e = t.find_first_of(";\n", i);
        std::string rest = t.substr(i + 6, (e == std::string::npos ? t.size() : e) - i - 6);
        if (size_t cmt = rest.find("//"); cmt != std::string::npos) rest.resize(cmt);
        if (rest.find_first_not_of(" \t\r") == std::string::npos) fail(loc, "#bytes needs at least one byte");
        cur = ".byte ";
        at_mnemonic = false;
        in_bytes = true;
        i += 6;
        continue;
      }
      if (std::isalpha((unsigned char)c) || c == '_') {
        size_t e = i;
        while (e < t.size() && (std::isalnum((unsigned char)t[e]) || t[e] == '_')) ++e;
        std::string word = t.substr(i, e - i);
        bool after_dot = i > 0 && t[i - 1] == '.';
        bool label = e < t.size() && t[e] == ':' && at_mnemonic;
        if (labels.count(word) && !after_dot) {  // a label of this block (defined or used)
          cur += word + "${:uid}";
          if (!label) at_mnemonic = false;
          i = e;
          continue;
        }
        if (at_mnemonic || after_dot || label) {
          cur += word;
          if (!after_dot && !label) at_mnemonic = false;
          i = e;
          continue;
        }
        // `mov x:, 5`: a register declared where it is first used (Jai's
        // inline declaration): `x:` is a gpr, `x: vec` a vector one, and
        // `=== reg` may follow. (Not a segment override such as `fs:[...]`,
        // nor `:lower16:` and the like.)
        if (in_bytes && !(i > 0 && std::isalnum((unsigned char)t[i - 1]))) {  // (not the x of 0x0f)
          Found f = find(word, loc);
          if (!f.sym || f.sym->kind != SymKind::Const) fail(loc, "#bytes: '", word, "' is not a named integer constant");
          resolve(f.sym);
          if (f.sym->cv.kind != ConstValue::Int) fail(loc, "#bytes: constant '", word, "' is not an integer");
          cur += i128_str(f.sym->cv.i);
          i = e;
          continue;
        }
        if (in_bytes) {
          cur += word;
          i = e;
          continue;
        }
        if (e < t.size() && t[e] == ':' && t.compare(e, 2, "::") != 0 && !(i > 0 && t[i - 1] == ':')) {
          size_t k = t.find_first_not_of(" \t\r", e + 1);
          auto word_at = [&](size_t p, const char* w) {
            size_t n = std::strlen(w);
            return t.compare(p, n, w) == 0 &&
                   (p + n >= t.size() || !(std::isalnum((unsigned char)t[p + n]) || t[p + n] == '_'));
          };
          if (k == std::string::npos || std::strchr(",;\n/", t[k]) || word_at(k, "gpr") || word_at(k, "vec") ||
              t.compare(k, 3, "===") == 0) {
            AsmStmt::Operand op;
            op.name = word;
            size_t next = e + 1;
            if (k != std::string::npos && (word_at(k, "gpr") || word_at(k, "vec"))) {
              op.vec = t[k] == 'v';
              next = k + 3;
            }
            size_t p = t.find_first_not_of(" \t", next);
            if (p != std::string::npos && t.compare(p, 3, "===") == 0) {
              size_t r = t.find_first_not_of(" \t", p + 3);
              size_t re = r;
              while (re != std::string::npos && re < t.size() && (std::isalnum((unsigned char)t[re]) || t[re] == '_')) ++re;
              if (r == std::string::npos || re == r) fail(loc, "#asm: expected a register after '===' for '", word, "'");
              op.pin = t.substr(r, re - r);
              next = re;
            }
            if (declared.count(word)) fail(loc, "#asm: register '", word, "' is declared twice");
            declared[word] = a->operands.size();
            cur += "${" + std::to_string(a->operands.size()) + "}";
            a->operands.push_back(op);
            i = next;
            continue;
          }
        }
        if (auto d = declared.find(word); d != declared.end()) {  // a register declared in the block
          cur += "${" + std::to_string(d->second) + "}";
          i = e;
          continue;
        }
        Found f = find(word, loc);
        Symbol* s = f.sym;
        if (f.via || f.enum_type)
          fail(loc, "#asm: '", word, "' is a member brought in by 'using'; copy it into a local variable first");
        if (s && s->kind == SymKind::Const) {
          resolve(s);
          if (s->cv.kind != ConstValue::Int) fail(loc, "#asm: constant '", word, "' is not an integer");
          cur += i128_str(s->cv.i);
        } else if (s && s->kind == SymKind::Var) {
          check_operand_var(s, word, loc);
          cur += "${" + std::to_string(var_operand(s)) + "}";
        } else {
          cur += word;  // a register, CSR, label, ...
          literal.insert(word);
        }
        i = e;
        continue;
      }
      if (c != ' ' && c != '\t' && c != '\r' && c != ':') at_mnemonic = false;
      cur += escape(c);
      ++i;
    }
    finish();
    if (out.empty()) fail(a->loc, "#asm block is empty");
    a->literal_words.assign(literal.begin(), literal.end());
    std::sort(a->literal_words.begin(), a->literal_words.end());
    a->asm_text.clear();
    for (size_t k = 0; k < out.size(); ++k) a->asm_text += (k ? "\n\t" : "") + out[k];
  }

  // `#exists(name)` / `#exists(Module.name)`: whether the name is visible here.
  bool name_exists(Expr* e) {
    if (e->kind == NK::Ident) {
      Found f = find(static_cast<Ident*>(e)->name, e->loc);
      return f.sym || f.via || f.enum_type;
    }
    if (e->kind == NK::Member) {
      auto* m = static_cast<Member*>(e);
      if (m->base && name_exists(m->base))
        if (Scope* ms = module_of(m->base)) {
          auto it = ms->syms.find(m->name);
          if (it != ms->syms.end() && exported_sym(it->second)) return true;
          Found u = find_using(ms, m->name, true, m->loc);
          return u.via != nullptr || u.enum_type != nullptr;
        }
      return false;
    }
    fail(e->loc, "#exists takes a name (or Module.name)");
  }

  // `#this`: the struct whose body it is in (in a polymorphic struct, the
  // instance), or else the procedure whose body it is in.
  Type* check_this(Expr*& e) {
    for (Scope* s = scope_; s; s = s->parent) {
      if (s->this_type) {
        e->cv = ConstValue::of_type(s->this_type);
        return T.type_t;
      }
      if (s->proc && (!s->parent || s->parent->proc != s->proc)) {  // the outermost scope of a procedure body
        if (!macros_.empty()) fail(e->loc, "#this is not supported in an #expand macro");
        ProcLit* p = s->proc;
        if (in_run_operand_) fail(e->loc, "#this cannot be used in a #run expression");
        want_proc(p);
        e = p;
        return p->type;
      }
    }
    fail(e->loc, "#this is only allowed inside a struct body or a procedure");
  }

  // A name: a symbol, or a member brought in by `using` (rewritten).
  Type* check_name(Expr*& e, Type* hint) {
    auto* id = static_cast<Ident*>(e);
    if (!id->sym) {
      Found f = find(id->name, id->loc);
      if (f.via) {  // a member of a `using` variable: rewrite to var.member
        auto* base = ast_.make<Ident>(id->loc, f.via->name);
        base->sym = f.via;
        auto* m = ast_.make<Member>(id->loc, base, id->name);
        e = m;
        return check_member(m, hint);
      }
      if (f.enum_type) {
        auto* m = ast_.make<Member>(id->loc, nullptr, id->name);
        e = m;
        return enum_member(m, f.enum_type);
      }
    }
    return check_ident(id, hint);
  }

  Type* check_ident(Ident* id, Type* hint) {
    if (id->poly && !id->sym && !find(id->name, id->loc).sym)
      fail(id->loc, "'$", id->name, "' can only appear in the parameter types of a procedure");
    Symbol* s = id->sym ? id->sym : lookup(id->name, id->loc);
    if (s->poisoned) throw Poisoned{};
    if (!id->sym && s->overloads.size() > 1) {  // a procedure value: the overload with the expected type
      Symbol* pick = nullptr;
      for (Symbol* o : s->overloads) {
        resolve(o);
        if (hint && o->type == hint) pick = o;
      }
      if (!pick) fail(id->loc, "'", id->name, "' is overloaded; the expected procedure type is needed to pick one");
      s = pick;
    }
    id->sym = s;
    if (s->is_context) return check_context_ident(id);
    resolve(s);
    switch (s->kind) {
      case SymKind::Var:
        if (in_run_operand_ && !s->is_global && proc_ && s->owner == proc_)
          fail(id->loc, "#run cannot use local variable '", id->name, "': it only exists when the program runs ",
               "(use a constant, or pass the value to a procedure called by #run)");
        return s->type;
      case SymKind::Const:
        id->cv = s->cv;
        return s->type;
      case SymKind::Type:
        id->cv = s->cv;
        return T.type_t;
      case SymKind::Proc:
        if (s->proc && s->proc->is_macro)
          fail(id->loc, "'", id->name, "' is an #expand macro; it can only be called, not used as a value");
        return s->type;
      case SymKind::Builtin: fail(id->loc, "'", id->name, "' is a built-in procedure and can only be called");
      case SymKind::Library: return T.void_t;  // only meaningful in #foreign
      case SymKind::Module: fail(id->loc, "module '", id->name, "' cannot be used as a value");
      case SymKind::PolyProc: {  // a value: the instance for the procedure type expected here
        if (!hint || !hint->is_proc())
          fail(id->loc, "'", id->name, "' is a polymorphic procedure; to use it as a value, use it where a procedure "
               "type is expected (f: (int) -> int = ", id->name, ";), which picks its instance");
        Symbol* inst = poly_for_type(s, hint, id->loc);
        id->sym = inst;
        use_instance(inst, id->loc);
        return inst->type;
      }
      case SymKind::PolyStruct:
        fail(id->loc, "'", id->name, "' is a polymorphic struct; give its parameters: ", id->name, "(...)");
    }
    return T.void_t;
  }

  Type* check_arr_type(ArrType* a) {
    Type* elem = resolve_type(a->elem);
    if (elem->kind == TypeKind::Void) fail(a->loc, "array of void");
    int64_t n = 0;
    if (a->akind == ArrayKind::Fixed) {
      check_value(a->count, T.s64);
      if (!a->count->is_const()) fail(a->count->loc, "array size must be a compile-time constant");
      if (a->count->cv.i < 0) fail(a->count->loc, "array size cannot be negative");
      n = (int64_t)a->count->cv.i;
    }
    Type* t = T.array_of(elem, a->akind, n);
    a->cv = ConstValue::of_type(t);
    return T.type_t;
  }

  Type* check_unary(Unary* u, Type* hint) {
    switch (u->op) {
      case UnOp::AddrOf: {
        Type* t = check(u->operand, nullptr);
        if (t->kind == TypeKind::Void && u->operand->kind == NK::Member &&
            static_cast<Member*>(u->operand)->mkind == MemberKind::Field)
          return T.void_ptr;  // the address of a void member (a marker): where it is
        t = check_rv(u->operand, nullptr);
        if (u->operand->is_const() && u->operand->cv.kind == ConstValue::TypeV) {
          u->cv = ConstValue::of_type(T.pointer_to(u->operand->cv.t));
          return T.type_t;
        }
        if (t->is_proc() && u->operand->kind == NK::Ident && static_cast<Ident*>(u->operand)->sym &&
            static_cast<Ident*>(u->operand)->sym->kind == SymKind::Proc)
          return t;  // *proc == proc (only for procedure constants, not variables of proc type)
        if (!is_lvalue(u->operand)) fail(u->loc, "cannot take the address of this expression");
        return T.pointer_to(t);
      }
      case UnOp::Deref: {
        Type* t = check_value(u->operand, nullptr);
        if (!t->is_pointer()) fail(u->loc, "cannot dereference a value of type ", type_name(t));
        if (t->elem->kind == TypeKind::Void) fail(u->loc, "cannot dereference *void");
        complete_type(t->elem, u->loc);
        return t->elem;
      }
      case UnOp::Not: {
        check_cond(u->operand);
        if (u->operand->is_const() && u->operand->cv.kind == ConstValue::Bool)
          u->cv = ConstValue::of_bool(!u->operand->cv.b);
        return T.bool_t;
      }
      case UnOp::Neg:
      case UnOp::Plus: {
        Type* t = check_rv(u->operand, hint);
        if (overloadable(t)) {
          if ((u->overload = operator_call(u->op == UnOp::Neg ? "-" : "+", {u->operand}, u->loc)))
            return u->overload->type;
          if (t->kind == TypeKind::Struct || t->kind == TypeKind::Array)
            fail(u->loc, "no unary 'operator ", u->op == UnOp::Neg ? "-" : "+", "' for ", type_name(t));
        }
        if (!t->is_numeric()) fail(u->loc, "unary '", u->op == UnOp::Neg ? "-" : "+", "' needs a number, not ",
                                   type_name(t));
        if (u->operand->is_const()) {
          u->cv = u->operand->cv;
          if (u->op == UnOp::Neg) {
            if (u->cv.kind == ConstValue::Int) {
              u->cv.i = -u->cv.i;
              if (t->kind == TypeKind::Int) u->cv.i = int_wrap(u->cv.i, t);
            } else {
              u->cv.f = -u->cv.f;
            }
          }
        }
        return t;
      }
      case UnOp::BitNot: {
        Type* t = check_rv(u->operand, hint);
        if (!t->is_integer() && !(t->is_enum() && t->is_flags))
          fail(u->loc, "'~' needs an integer, not ", type_name(t));
        if (t->kind == TypeKind::UntypedInt) {
          // Bitwise-not of an untyped constant needs a width; use the hint or s64.
          Type* to = (hint && hint->kind == TypeKind::Int) ? hint : T.s64;
          coerce(u->operand, to);
          t = to;
        }
        if (u->operand->is_const()) u->cv = ConstValue::of_int(int_wrap(~u->operand->cv.i, t));
        return t;
      }
    }
    return T.void_t;
  }

  void check_binop_types(BinOp op, Type* t, SourceLoc loc) {
    switch (op) {
      case BinOp::Add: case BinOp::Sub: case BinOp::Mul: case BinOp::Div:
        if (!t->is_numeric()) fail(loc, "operator '", binop_str(op), "' is not defined for ", type_name(t));
        return;
      case BinOp::Mod:
        if (!t->is_integer()) fail(loc, "operator '%' needs integers, not ", type_name(t));
        return;
      case BinOp::BitAnd: case BinOp::BitOr: case BinOp::BitXor:
        if (!t->is_integer() && !t->is_enum() && t->kind != TypeKind::Bool)
          fail(loc, "operator '", binop_str(op), "' is not defined for ", type_name(t));
        return;
      case BinOp::Shl: case BinOp::Shr: case BinOp::Rotl: case BinOp::Rotr:
        if (!t->is_integer()) fail(loc, "shift needs an integer, not ", type_name(t));
        return;
      case BinOp::Eq: case BinOp::Ne:
        switch (t->kind) {
          case TypeKind::Int: case TypeKind::Float: case TypeKind::Bool: case TypeKind::Pointer:
          case TypeKind::Enum: case TypeKind::String: case TypeKind::Proc: case TypeKind::TypeT:
          case TypeKind::UntypedInt: case TypeKind::UntypedFloat: case TypeKind::Null:
            return;
          default:
            fail(loc, "cannot compare values of type ", type_name(t), " with '", binop_str(op), "'");
        }
      case BinOp::Lt: case BinOp::Le: case BinOp::Gt: case BinOp::Ge:
        if (!t->is_numeric() && !t->is_enum() && !t->is_pointer())
          fail(loc, "cannot order values of type ", type_name(t));
        return;
      default:
        return;
    }
  }

  ConstValue fold(BinOp op, const ConstValue& a, const ConstValue& b, Type* t, SourceLoc loc) {
    auto as_f = [](const ConstValue& c) { return c.kind == ConstValue::Float ? c.f : (double)c.i; };
    bool cmp = op == BinOp::Eq || op == BinOp::Ne || op == BinOp::Lt || op == BinOp::Le || op == BinOp::Gt ||
               op == BinOp::Ge;
    if (a.kind == ConstValue::Bool && b.kind == ConstValue::Bool) {
      switch (op) {
        case BinOp::Eq: return ConstValue::of_bool(a.b == b.b);
        case BinOp::Ne: return ConstValue::of_bool(a.b != b.b);
        case BinOp::LogAnd: case BinOp::BitAnd: return ConstValue::of_bool(a.b && b.b);
        case BinOp::LogOr: case BinOp::BitOr: return ConstValue::of_bool(a.b || b.b);
        case BinOp::BitXor: return ConstValue::of_bool(a.b != b.b);
        default: break;
      }
    }
    if (a.kind == ConstValue::String && b.kind == ConstValue::String) {
      if (op == BinOp::Eq) return ConstValue::of_bool(a.s == b.s);
      if (op == BinOp::Ne) return ConstValue::of_bool(a.s != b.s);
    }
    if (a.kind == ConstValue::TypeV && b.kind == ConstValue::TypeV) {
      if (op == BinOp::Eq) return ConstValue::of_bool(a.t == b.t);
      if (op == BinOp::Ne) return ConstValue::of_bool(a.t != b.t);
    }
    if (a.kind == ConstValue::Null && b.kind == ConstValue::Null) {
      if (op == BinOp::Eq) return ConstValue::of_bool(true);
      if (op == BinOp::Ne) return ConstValue::of_bool(false);
    }
    if (a.kind == ConstValue::Float || b.kind == ConstValue::Float) {
      double x = as_f(a), y = as_f(b);
      switch (op) {
        case BinOp::Add: return ConstValue::of_float(x + y);
        case BinOp::Sub: return ConstValue::of_float(x - y);
        case BinOp::Mul: return ConstValue::of_float(x * y);
        case BinOp::Div: return ConstValue::of_float(x / y);
        case BinOp::Eq: return ConstValue::of_bool(x == y);
        case BinOp::Ne: return ConstValue::of_bool(x != y);
        case BinOp::Lt: return ConstValue::of_bool(x < y);
        case BinOp::Le: return ConstValue::of_bool(x <= y);
        case BinOp::Gt: return ConstValue::of_bool(x > y);
        case BinOp::Ge: return ConstValue::of_bool(x >= y);
        default: return ConstValue{};
      }
    }
    if (a.kind != ConstValue::Int || b.kind != ConstValue::Int) return ConstValue{};
    i128 x = a.i, y = b.i, r = 0;
    if (cmp) {
      switch (op) {
        case BinOp::Eq: return ConstValue::of_bool(x == y);
        case BinOp::Ne: return ConstValue::of_bool(x != y);
        case BinOp::Lt: return ConstValue::of_bool(x < y);
        case BinOp::Le: return ConstValue::of_bool(x <= y);
        case BinOp::Gt: return ConstValue::of_bool(x > y);
        default: return ConstValue::of_bool(x >= y);
      }
    }
    switch (op) {
      case BinOp::Add: r = x + y; break;
      case BinOp::Sub: r = x - y; break;
      case BinOp::Mul: r = x * y; break;
      case BinOp::Div:
        if (y == 0) fail(loc, "division by zero in constant expression");
        r = x / y;
        break;
      case BinOp::Mod:
        if (y == 0) fail(loc, "division by zero in constant expression");
        r = x % y;
        break;
      case BinOp::BitAnd: r = x & y; break;
      case BinOp::BitOr: r = x | y; break;
      case BinOp::BitXor: r = x ^ y; break;
      case BinOp::Shl:
        if (y < 0 || y >= 64) fail(loc, "shift amount out of range in constant expression");
        r = x << (int)y;
        break;
      case BinOp::Shr:
        if (y < 0 || y >= 64) fail(loc, "shift amount out of range in constant expression");
        r = x >> (int)y;
        break;
      case BinOp::Rotl: case BinOp::Rotr: {
        // Rotates need the operand's width; check_binary gives them a typed left operand.
        if (!t || t->kind != TypeKind::Int) return ConstValue{};
        int w = t->bits;
        u128 mask = w == 128 ? ~(u128)0 : (((u128)1 << w) - 1);
        u128 ux = (u128)x & mask;
        int n = (int)(((y % w) + w) % w);
        if (op == BinOp::Rotr) n = (w - n) % w;
        r = n == 0 ? (i128)ux : (i128)(((ux << n) | (ux >> (w - n))) & mask);
        break;
      }
      default: return ConstValue{};
    }
    if (t && (t->kind == TypeKind::Int || t->kind == TypeKind::Enum)) r = int_wrap(r, t);
    return ConstValue::of_int(r);
  }

  Type* check_binary(Binary* b, Type* hint) {
    if (b->op == BinOp::LogAnd || b->op == BinOp::LogOr) {
      check_cond(b->lhs);
      check_cond(b->rhs);
      if (b->lhs->is_const() && b->rhs->is_const() && b->lhs->cv.kind == ConstValue::Bool &&
          b->rhs->cv.kind == ConstValue::Bool)
        b->cv = fold(b->op, b->lhs->cv, b->rhs->cv, T.bool_t, b->loc);
      return T.bool_t;
    }
    bool arith = b->op == BinOp::Add || b->op == BinOp::Sub || b->op == BinOp::Mul || b->op == BinOp::Div ||
                 b->op == BinOp::Mod || b->op == BinOp::BitAnd || b->op == BinOp::BitOr ||
                 b->op == BinOp::BitXor;
    Type* operand_hint = arith ? hint : nullptr;
    Type *lt, *rt;
    if (is_inferred_member(b->lhs) && !is_inferred_member(b->rhs)) {
      rt = check_rv(b->rhs, operand_hint);
      lt = check_rv(b->lhs, rt->is_untyped() ? operand_hint : rt);
    } else {
      lt = check_rv(b->lhs, operand_hint);
      rt = check_rv(b->rhs, lt->is_untyped() ? operand_hint : lt);
    }

    if (overloadable(lt) || overloadable(rt)) {
      if ((b->overload = operator_call(binop_str(b->op), {b->lhs, b->rhs}, b->loc))) return b->overload->type;
      if (b->op == BinOp::Ne) {  // a != b as !(a == b)
        if (Expr* eq = operator_call("==", {b->lhs, b->rhs}, b->loc)) {
          auto* u = ast_.make<Unary>(b->loc, UnOp::Not, eq);
          Expr* e = u;
          check(e, nullptr);
          b->overload = e;
          return e->type;
        }
      }
      if (lt->kind == TypeKind::Struct || rt->kind == TypeKind::Struct)
        fail(b->loc, "no 'operator ", binop_str(b->op), "' for ", type_name(lt), " and ", type_name(rt));
    }

    // Pointer arithmetic.
    if ((b->op == BinOp::Add || b->op == BinOp::Sub) && lt->is_pointer() && rt->is_integer()) {
      if (lt->elem->kind == TypeKind::Void) fail(b->loc, "arithmetic on *void");
      if (rt->is_untyped()) coerce(b->rhs, T.s64);
      return lt;
    }
    if (b->op == BinOp::Add && rt->is_pointer() && lt->is_integer()) {
      if (lt->is_untyped()) coerce(b->lhs, T.s64);
      std::swap(b->lhs, b->rhs);
      return rt;
    }
    if (b->op == BinOp::Sub && lt->is_pointer() && rt->is_pointer()) {
      if (lt != rt) fail(b->loc, "cannot subtract pointers of different types");
      return T.s64;
    }

    // Shifts: the result has the type of the left operand.
    if (is_shift(b->op)) {
      bool rotate = b->op == BinOp::Rotl || b->op == BinOp::Rotr;
      if (!lt->is_integer() || !rt->is_integer())
        fail(b->loc, rotate ? "rotate needs integer operands" : "shift needs integer operands");
      if (lt->is_untyped() && rt->is_untyped() && !rotate) {
        b->cv = fold(b->op, b->lhs->cv, b->rhs->cv, nullptr, b->loc);
        return T.untyped_int;
      }
      if (lt->is_untyped()) {
        coerce(b->lhs, (hint && hint->kind == TypeKind::Int) ? hint : T.s64);
        lt = b->lhs->type;
      }
      if (rt->is_untyped()) {
        if (!rotate && (b->rhs->cv.i < 0 || b->rhs->cv.i >= lt->bits)) fail(b->rhs->loc, "shift amount out of range");
        coerce(b->rhs, T.s64);
      }
      if (b->lhs->is_const() && b->rhs->is_const()) b->cv = fold(b->op, b->lhs->cv, b->rhs->cv, lt, b->loc);
      return lt;
    }

    Type* t = nullptr;
    if (lt == rt) {
      t = lt;
    } else if (lt->is_untyped() && rt->is_untyped()) {
      if (lt->is_numeric() && rt->is_numeric()) t = T.untyped_float;  // int mixed with float
      else fail(b->loc, "mismatched constant types");
    } else if (lt->is_untyped()) {
      coerce(b->lhs, rt);
      t = rt;
    } else if (rt->is_untyped()) {
      coerce(b->rhs, lt);
      t = lt;
    } else if (implicit_ok(lt, rt) && rt->kind != TypeKind::Any) {
      coerce(b->lhs, rt);
      t = rt;
    } else if (implicit_ok(rt, lt) && lt->kind != TypeKind::Any) {
      coerce(b->rhs, lt);
      t = lt;
    } else {
      fail(b->loc, "type mismatch: ", type_name(lt), " ", binop_str(b->op), " ", type_name(rt));
    }
    check_binop_types(b->op, t, b->loc);
    if (b->op == BinOp::BitAnd || b->op == BinOp::BitOr || b->op == BinOp::BitXor) {
      if (t->is_enum() && !t->is_flags)
        fail(b->loc, "bitwise operators on enums need enum_flags (", type_name(t), " is a plain enum)");
    }
    bool cmp = b->op == BinOp::Eq || b->op == BinOp::Ne || b->op == BinOp::Lt || b->op == BinOp::Le ||
               b->op == BinOp::Gt || b->op == BinOp::Ge;
    if (b->lhs->is_const() && b->rhs->is_const()) {
      if ((b->op == BinOp::Div || b->op == BinOp::Mod) && b->rhs->cv.kind == ConstValue::Int && b->rhs->cv.i == 0)
        fail(b->loc, "division by zero");
      b->cv = fold(b->op, b->lhs->cv, b->rhs->cv, t, b->loc);
      if (b->cv.kind == ConstValue::Float && t->is_f32()) b->cv.f = (float)b->cv.f;
    } else if ((b->op == BinOp::Div || b->op == BinOp::Mod) && b->rhs->is_const() &&
               b->rhs->cv.kind == ConstValue::Int && b->rhs->cv.i == 0) {
      fail(b->loc, "division by zero");
    }
    if (cmp) return T.bool_t;
    // Integer constant mixed with float constant: fold to float.
    return t;
  }

  Type* check_index(Index* ix) {
    Type* bt = check_value(ix->base, nullptr);
    if (overloadable(bt) && bt->kind == TypeKind::Struct) {
      // `operator *[]` returns a pointer, so v[i] stays assignable; else `operator []`.
      if (Expr* p = operator_call("*[]", {ix->base, ix->index}, ix->loc)) {
        if (!p->type->is_pointer()) fail(ix->loc, "'operator *[]' must return a pointer");
        Expr* d = ast_.make<Unary>(ix->loc, UnOp::Deref, p);
        check(d, nullptr);
        ix->overload = d;
        return d->type;
      }
      if ((ix->overload = operator_call("[]", {ix->base, ix->index}, ix->loc))) return ix->overload->type;
      fail(ix->loc, "cannot index a value of type ", type_name(bt), " (no 'operator []' fits)");
    }
    Type* it = check_value(ix->index, nullptr);
    if (!it->is_integer()) fail(ix->index->loc, "array index must be an integer, not ", type_name(it));
    Type* result = nullptr;
    switch (bt->kind) {
      case TypeKind::Array:
        result = bt->elem;
        if (bt->is_fixed_array() && ix->index->is_const()) {
          i128 v = ix->index->cv.i;
          if (v < 0 || v >= bt->count)
            fail(ix->loc, "array index ", i128_str(v), " is out of bounds (count is ", bt->count, ")");
          // An element of a constant array (e.g. a table made by #run) is a constant.
          if (ix->base->is_const() && ix->base->cv.kind == ConstValue::Aggregate && !ix->base->cv.elems->empty())
            ix->cv = (*ix->base->cv.elems)[(size_t)v];
        }
        break;
      case TypeKind::String: result = T.u8; break;
      case TypeKind::Pointer:
        if (bt->elem->kind == TypeKind::Void) fail(ix->loc, "cannot index *void");
        result = bt->elem;
        break;
      default: fail(ix->loc, "cannot index a value of type ", type_name(bt));
    }
    complete_type(result, ix->loc);
    return result;
  }

  // Names reachable as members of struct t, including those of anonymous members.
  // The struct whose members field f brings in (anonymous or `using` members,
  // also `using p: *T`), or null.
  static Type* used_struct(const StructField& f) {
    if (!f.anonymous && !f.is_using) return nullptr;
    Type* t = f.is_using && f.type->is_pointer() ? f.type->elem : f.type;
    return t->kind == TypeKind::Struct ? t : nullptr;
  }

  std::vector<std::string> member_names(Type* t) {
    std::vector<std::string> out;
    for (auto& f : t->fields) {
      if (!f.anonymous) out.push_back(f.name);
      if (Type* u = used_struct(f))
        for (auto& n : member_names(u)) out.push_back(n);
    }
    return out;
  }

  void build_field_index(Type* root, Type* cur, std::vector<int>& path) {
    for (size_t i = 0; i < cur->fields.size(); ++i) {
      auto& f = cur->fields[i];
      path.push_back((int)i);
      if (!f.anonymous) root->field_index.emplace(f.name, path);
      if (Type* u = used_struct(f)) build_field_index(root, u, path);
      path.pop_back();
    }
  }

  // Finds member `name` of struct t, looking inside anonymous members; appends
  // the field indices that lead to it to `path`.
  Type* find_field(Type* t, const std::string& name, std::vector<int>& path) {
    if (t->layout_state == Type::LayoutState::Done && t->fields.size() >= 16) {
      if (!t->field_index_built) {
        std::vector<int> p;
        build_field_index(t, t, p);
        t->field_index_built = true;
      }
      auto it = t->field_index.find(name);
      if (it == t->field_index.end()) return nullptr;
      Type* cur = t;
      for (int idx : it->second) {
        path.push_back(idx);
        const StructField& f = cur->fields[(size_t)idx];
        cur = f.type;
        if (f.is_using && cur->is_pointer() && cur->elem->kind == TypeKind::Struct) cur = cur->elem;
      }
      // Return the leaf field's actual type (not dereferenced if the leaf itself is a pointer).
      Type* leaf_owner = t;
      for (size_t k = 0; k + 1 < it->second.size(); ++k) {
        const StructField& f = leaf_owner->fields[(size_t)it->second[k]];
        leaf_owner = f.is_using && f.type->is_pointer() ? f.type->elem : f.type;
      }
      return leaf_owner->fields[(size_t)it->second.back()].type;
    }
    for (size_t i = 0; i < t->fields.size(); ++i) {
      auto& f = t->fields[i];
      path.push_back((int)i);
      if (!f.anonymous && f.name == name) return f.type;
      if (Type* u = used_struct(f))  // (a `using` pointer: the path continues in the struct it points to)
        if (Type* ft = find_field(u, name, path)) return ft;
      path.pop_back();
    }
    return nullptr;
  }

  Type* check_member(Member* m, Type* hint) {
    if (!m->base) {
      if (!hint || !hint->is_enum()) fail(m->loc, "cannot infer the enum type of '.", m->name, "'");
      return enum_member(m, hint);
    }
    Type* bt = check_rv(m->base, nullptr);
    if (m->base->is_const() && m->base->cv.kind == ConstValue::TypeV) {
      Type* t = m->base->cv.t;
      if (t->is_enum()) return enum_member(m, t);
      fail(m->loc, "type ", type_name(t), " has no constant member '", m->name, "'");
    }
    if (bt->is_untyped()) {
      default_untyped(m->base);
      bt = m->base->type;
    }
    if (bt->kind == TypeKind::TypeT) {  // a Type value: the members of its Type_Info (`a.type.runtime_size`)
      coerce(m->base, T.pointer_to(prog_.type_info.info));
      bt = m->base->type;
    }
    if (bt->is_pointer() && bt->elem->kind != TypeKind::Void) {
      m->through_pointer = true;
      bt = bt->elem;
    }
    switch (bt->kind) {
      case TypeKind::Struct: {
        complete_type(bt, m->loc);
        if (Type* ft = find_field(bt, m->name, m->field_path)) {
          m->mkind = MemberKind::Field;
          split_pointer_hops(m, bt);
          if (!m->through_pointer && m->base->is_const() && m->base->cv.kind == ConstValue::Aggregate)
            m->cv = const_field(m->base->cv, bt, m->field_path);
          return ft;
        }
        if (Type* pt = struct_param_member(m, bt)) return pt;
        fail(m->loc, "struct ", type_name(bt), " has no member '", m->name, "'");
      }
      case TypeKind::Array:
        if (m->name == "count") {
          m->mkind = MemberKind::ArrayCount;
          if (bt->is_fixed_array()) m->cv = ConstValue::of_int(bt->count);
          return T.s64;
        }
        if (m->name == "data") {
          m->mkind = MemberKind::ArrayData;
          return T.pointer_to(bt->elem);
        }
        if (m->name == "allocated" && bt->is_dynamic()) {
          m->mkind = MemberKind::ArrayAllocated;
          return T.s64;
        }
        if (m->name == "allocator" && bt->is_dynamic()) {
          m->mkind = MemberKind::ArrayAllocator;
          return allocator_type();
        }
        fail(m->loc, "array type ", type_name(bt), " has no member '", m->name, "'");
      case TypeKind::String:
        if (m->name == "count") {
          m->mkind = MemberKind::StringCount;
          if (m->base->is_const() && m->base->cv.kind == ConstValue::String && !m->through_pointer)
            m->cv = ConstValue::of_int((i128)m->base->cv.s.size());
          return T.s64;
        }
        if (m->name == "data") {
          m->mkind = MemberKind::StringData;
          return T.pointer_to(T.u8);
        }
        fail(m->loc, "string has no member '", m->name, "' (members are count and data)");
      case TypeKind::Any:
        if (m->name == "type") {
          m->mkind = MemberKind::AnyType;
          return T.type_t;
        }
        if (m->name == "value_pointer") {
          m->mkind = MemberKind::AnyValue;
          return T.void_ptr;
        }
        fail(m->loc, "Any has no member '", m->name, "'");
      default:
        fail(m->loc, "type ", type_name(bt), " has no members");
    }
  }

  // `x.N` / `x.T` for an instance of a polymorphic struct: its parameter (a
  // constant), and `x.C` for a constant C of the struct.
  Type* struct_param_member(Member* m, Type* st) {
    auto it = poly_struct_types_.find(st);
    if (it != poly_struct_types_.end())
      for (const PolyBinding& x : it->second.args)
        if (x.name == m->name) {
          m->cv = x.is_value ? x.value : ConstValue::of_type(x.type);
          return x.is_value ? x.type : T.type_t;
        }
    if (Symbol* k = struct_constant(st, m->name, m->loc)) {
      resolve(k);
      if (k->kind == SymKind::Const || k->kind == SymKind::Type) {
        m->cv = k->cv;
        return k->kind == SymKind::Type ? T.type_t : k->type;
      }
    }
    return nullptr;
  }

  // A member path through `using p: *T` members: `e.x` becomes `e.p.x`, so
  // each Member's path stays inside one struct.
  void split_pointer_hops(Member* m, Type* bt) {
    for (;;) {
      Type* t = bt;
      size_t hop = m->field_path.size();
      for (size_t i = 0; i + 1 < m->field_path.size(); ++i) {
        const StructField& f = t->fields[m->field_path[i]];
        if (f.type->is_pointer()) {
          hop = i;
          break;
        }
        t = f.type;
      }
      if (hop == m->field_path.size()) return;
      const StructField& pf = t->fields[m->field_path[hop]];
      auto* inner = ast_.make<Member>(m->loc, m->base, pf.name);
      inner->mkind = MemberKind::Field;
      inner->through_pointer = m->through_pointer;
      inner->field_path.assign(m->field_path.begin(), m->field_path.begin() + (long)hop + 1);
      inner->type = pf.type;
      m->base = inner;
      m->through_pointer = true;
      m->field_path.erase(m->field_path.begin(), m->field_path.begin() + (long)hop + 1);
      bt = pf.type->elem;
    }
  }

  // A field of a constant struct (through anonymous members), or none for a
  // union member.
  static ConstValue const_field(const ConstValue& v, Type* t, const std::vector<int>& path) {
    ConstValue cur = v;
    for (int i : path) {
      if (t->is_union || cur.kind != ConstValue::Aggregate) return ConstValue{};
      if (cur.elems->empty()) return ConstValue{};  // zero value: left to codegen
      ConstValue next = (*cur.elems)[(size_t)i];  // a copy: assigning it releases cur.elems
      cur = next;
      t = t->fields[(size_t)i].type;
    }
    return cur;
  }

  Type* enum_member(Member* m, Type* et) {
    for (auto& mem : et->members) {
      if (mem.name == m->name) {
        m->mkind = MemberKind::EnumValue;
        m->cv = ConstValue::of_int(mem.value);
        return et;
      }
    }
    fail(m->loc, "enum ", type_name(et), " has no member '", m->name, "'");
  }

  Type* check_cast(Cast* c) {
    Type* to = resolve_type(c->type_expr);
    return do_cast(c, to);
  }

  Type* do_cast(Cast* c, Type* to) {
    c->type = to;
    Type* from = check_rv(c->operand, to->is_numeric() ? nullptr : to);
    complete_type(to, c->loc);
    // Constants convert at compile time.
    if (c->operand->is_const() && from->is_untyped()) {
      const ConstValue& v = c->operand->cv;
      if (to->kind == TypeKind::Int || to->kind == TypeKind::Enum) {
        Type* it = to->kind == TypeKind::Enum ? to->elem : to;
        i128 iv = v.kind == ConstValue::Float ? (i128)v.f : v.i;
        if (v.kind == ConstValue::Null) fail(c->loc, "cannot cast null to ", type_name(to));
        if (!int_fits(iv, it)) {
          if (!c->truncate) fail(c->loc, "constant ", i128_str(iv), " does not fit in ", type_name(to),
                                 " (use cast,trunc to truncate)");
          iv = int_wrap(iv, it);
        }
        c->cv = ConstValue::of_int(iv);
        return to;
      }
      if (to->kind == TypeKind::Float) {
        double f = v.kind == ConstValue::Float ? v.f : (double)v.i;
        c->cv = ConstValue::of_float(to->is_f32() ? (double)(float)f : f);
        return to;
      }
      if (to->kind == TypeKind::Bool && v.kind == ConstValue::Int) {
        c->cv = ConstValue::of_bool(v.i != 0);
        return to;
      }
      if (to->is_pointer() || to->is_proc()) {
        if (v.kind == ConstValue::Null) {
          c->cv = ConstValue::null();
          return to;
        }
        if (v.kind == ConstValue::Int) {  // a fixed address, e.g. a memory-mapped register block
          if (v.i < 0 || v.i > (i128)UINT64_MAX) fail(c->loc, "address ", i128_str(v.i), " is out of range");
          c->cv = ConstValue::address(v.i);
          return to;
        }
      }
      default_untyped(c->operand);
      from = c->operand->type;
    }
    if (from == to) return to;
    bool ok = false;
    auto intlike = [](Type* t) { return t->kind == TypeKind::Int || t->kind == TypeKind::Enum; };
    if ((intlike(from) || from->kind == TypeKind::Float) && (intlike(to) || to->kind == TypeKind::Float)) ok = true;
    else if (from->kind == TypeKind::Bool && intlike(to)) ok = true;
    else if (intlike(from) && to->kind == TypeKind::Bool) ok = true;
    else if ((from->is_pointer() || from->is_proc()) && (to->is_pointer() || to->is_proc())) ok = true;
    else if (from->kind == TypeKind::TypeT && is_type_info_ptr(to)) ok = true;  // cast(*Type_Info_Struct) T
    else if (from->is_pointer() && to->kind == TypeKind::TypeT) ok = true;     // cast(Type) info
    else if ((from->is_pointer() || from->is_proc()) && to->kind == TypeKind::Int && to->bits == 64) ok = true;
    else if (from->kind == TypeKind::Int && (to->is_pointer() || to->is_proc())) ok = true;
    else if (implicit_ok(from, to)) ok = true;
    else if (from->underlying() == to->underlying()) ok = true;  // to or from a distinct type: the same layout
    if (!ok) fail(c->loc, "cannot cast ", type_name(from), " to ", type_name(to));
    // Fold typed numeric constants.
    if (c->operand->is_const()) {
      const ConstValue& v = c->operand->cv;
      if (intlike(to) && (v.kind == ConstValue::Int || v.kind == ConstValue::Float)) {
        Type* it = to->kind == TypeKind::Enum ? to->elem : to;
        i128 iv = v.kind == ConstValue::Float ? (i128)v.f : v.i;
        c->cv = ConstValue::of_int(int_wrap(iv, it));
      } else if (to->kind == TypeKind::Float && (v.kind == ConstValue::Int || v.kind == ConstValue::Float)) {
        double f = v.kind == ConstValue::Float ? v.f : (double)v.i;
        c->cv = ConstValue::of_float(to->is_f32() ? (double)(float)f : f);
      } else if ((to->is_pointer() || to->is_proc()) && (v.kind == ConstValue::Null || v.kind == ConstValue::Address)) {
        c->cv = v;
      } else if ((to->is_pointer() || to->is_proc()) && v.kind == ConstValue::Int && from->kind == TypeKind::Int) {
        c->cv = ConstValue::address(v.i < 0 ? int_wrap(v.i, T.u64) : v.i);
      } else if (to->kind == TypeKind::Int && v.kind == ConstValue::Address) {
        c->cv = ConstValue::of_int(int_wrap(v.i, to));
      }
    }
    return to;
  }

  Type* check_struct_lit(StructLit* s, Type* hint) {
    Type* t = nullptr;
    if (s->type_expr) {
      t = resolve_type(s->type_expr);
    } else {
      if (!hint || hint->kind == TypeKind::Any) fail(s->loc, "cannot infer the type of '.{...}' here");
      t = hint;
    }
    if (t->kind != TypeKind::Struct) fail(s->loc, "struct literal of non-struct type ", type_name(t));
    complete_type(t, s->loc);
    s->field_values.assign(t->fields.size(), nullptr);
    size_t pos = 0;
    bool named_seen = false;
    for (auto& a : s->args) {
      size_t idx;
      if (!a.name.empty()) {
        named_seen = true;
        idx = t->fields.size();
        for (size_t i = 0; i < t->fields.size(); ++i)
          if (t->fields[i].name == a.name) idx = i;
        if (idx == t->fields.size()) fail(a.name_loc, "struct ", type_name(t), " has no member '", a.name, "'");
      } else {
        if (named_seen) fail(a.value->loc, "positional values must come before named ones");
        while (pos < t->fields.size() && t->fields[pos].type->kind == TypeKind::Void) ++pos;  // markers
        idx = pos++;
        if (idx >= t->fields.size()) fail(a.value->loc, "too many values for struct ", type_name(t));
      }
      if (t->fields[idx].type->kind == TypeKind::Void)
        fail(a.name_loc, "member '", a.name, "' of ", type_name(t), " has type void and cannot be set");
      if (s->field_values[idx]) fail(a.value->loc, "member '", t->fields[idx].name, "' is set twice");
      if (t->has_place)
        for (size_t j = 0; j < t->fields.size(); ++j)
          if (j != idx && s->field_values[j] && fields_overlap(t, idx, j))
            fail(a.value->loc, "members '", t->fields[j].name, "' and '", t->fields[idx].name, "' of ", type_name(t),
                 " overlap (#place); a struct literal can only set one of them");
      check_value(a.value, t->fields[idx].type);
      s->field_values[idx] = a.value;
    }
    // All values constant: the literal is a constant (`K :: S.{name = "x"};`).
    if (!t->is_union && !t->has_place) {
      std::vector<ConstValue> es;
      bool all = true;
      for (size_t i = 0; i < t->fields.size() && all; ++i) {
        const StructField& f = t->fields[i];
        if (f.type->kind == TypeKind::Void) { es.push_back(ConstValue{}); continue; }
        Expr* v = s->field_values[i] ? s->field_values[i] : f.default_value;
        if (v) {
          all = v->is_const();
          if (all) es.push_back(v->cv);
        } else {
          ConstValue z;
          all = default_const(f.type, z);
          es.push_back(z);
        }
      }
      if (all) s->cv = ConstValue::aggregate(std::move(es));
    }
    return t;
  }

  // The default value of type t as a constant (false if it has none).
  bool default_const(Type* t, ConstValue& out) {
    Type* u = const_cast<Type*>(t->underlying());
    if (!type_has_default(u)) {
      switch (u->kind) {
        case TypeKind::Int: case TypeKind::Enum: out = ConstValue::of_int(0); return true;
        case TypeKind::Float: out = ConstValue::of_float(0); return true;
        case TypeKind::Bool: out = ConstValue::of_bool(false); return true;
        case TypeKind::String: out = ConstValue::of_string(""); return true;
        case TypeKind::Pointer: case TypeKind::Proc: case TypeKind::TypeT: out = ConstValue::null(); return true;
        case TypeKind::Struct: case TypeKind::Array: case TypeKind::Any: out = ConstValue::aggregate({}); return true;
        default: return false;
      }
    }
    if (u->is_fixed_array()) {
      ConstValue e;
      if (!default_const(u->elem, e)) return false;
      out = ConstValue::aggregate(std::vector<ConstValue>((size_t)u->count, e));
      return true;
    }
    if (u->kind != TypeKind::Struct || u->is_union || u->has_place) return false;
    std::vector<ConstValue> es;
    for (auto& f : u->fields) {
      if (f.type->kind == TypeKind::Void) { es.push_back(ConstValue{}); continue; }
      if (f.default_value) {
        if (!f.default_value->is_const()) return false;
        es.push_back(f.default_value->cv);
        continue;
      }
      ConstValue z;
      if (!default_const(f.type, z)) return false;
      es.push_back(z);
    }
    out = ConstValue::aggregate(std::move(es));
    return true;
  }

  Type* check_array_lit(ArrayLit* a, Type* hint) {
    Type* elem = nullptr;
    if (a->elem_type_expr) {
      elem = resolve_type(a->elem_type_expr);
    } else if (hint && hint->kind == TypeKind::Array) {
      elem = hint->elem;
    }
    if (!elem) {
      if (a->elems.empty()) fail(a->loc, "cannot infer the element type of an empty array literal");
      elem = check_value(a->elems[0], nullptr);
    }
    complete_type(elem, a->loc);
    for (Expr*& x : a->elems) check_value(x, elem);
    Type* t = T.array_of(elem, ArrayKind::Fixed, (int64_t)a->elems.size());
    complete_type(t, a->loc);
    // All elements constant: the literal is a constant (`TABLE :: int.[1, 2, 3];`).
    bool all = !a->elems.empty();
    for (Expr* x : a->elems) all = all && x->is_const();
    if (all) {
      std::vector<ConstValue> es;
      for (Expr* x : a->elems) es.push_back(x->cv);
      a->cv = ConstValue::aggregate(std::move(es));
    }
    return t;
  }

  Type* check_ifx(Ifx* x, Type* hint) {
    check_cond(x->cond);
    Type* a = check_rv(x->then_e, hint);
    Type* b = check_rv(x->else_e, hint);
    Type* t;
    if (a == b) t = a;
    else if (a->is_untyped() && b->is_untyped()) t = (a->is_float() || b->is_float()) ? T.untyped_float : a;
    else if (a->is_untyped()) t = b;
    else if (b->is_untyped()) t = a;
    else if (implicit_ok(a, b)) t = b;
    else if (implicit_ok(b, a)) t = a;
    else fail(x->loc, "ifx branches have different types: ", type_name(a), " and ", type_name(b));
    if (t->is_untyped()) {
      if (!x->cond->is_const()) {
        // Give the result a concrete type.
        if (hint && !hint->is_untyped() && hint->kind != TypeKind::Any &&
            ((t->kind == TypeKind::UntypedInt && hint->is_numeric()) ||
             (t->kind == TypeKind::UntypedFloat && hint->is_float()) ||
             (t->kind == TypeKind::Null && hint->is_pointer())))
          t = hint;
        else
          t = t->kind == TypeKind::UntypedInt ? T.s64 : t->kind == TypeKind::UntypedFloat ? T.f32 : T.void_ptr;
      }
    }
    if (!t->is_untyped()) {
      coerce(x->then_e, t);
      coerce(x->else_e, t);
    }
    if (x->cond->is_const() && x->cond->cv.kind == ConstValue::Bool) {
      Expr* chosen = x->cond->cv.b ? x->then_e : x->else_e;
      if (chosen->is_const()) x->cv = chosen->cv;
    }
    return t;
  }

  // ------------------------------------------------------------------ polymorphism
  //
  // A polymorphic procedure or struct is a template and is never checked
  // itself. A call infers the bindings of a procedure's type variables (`$T`)
  // and compile-time parameters (`$N: int`, `$T: Type`) from its arguments; a
  // struct instance `Vector(float, 3)` evaluates its parameters. A clone of the
  // template is then checked in a scope that declares the bindings as Type and
  // Const symbols. That scope's parent is the template's declaring scope, so
  // names (module privacy, imports, `using`) resolve as in the template.
  // Instances are cached by template and bindings; a procedure instance is
  // registered for body checking and code generation only once a call uses it.

  struct PolyBinding {
    std::string name;
    SourceLoc loc;
    bool bound = false;
    bool is_value = false;  // a compile-time value ($N: int); otherwise a type
    bool runtime = false;   // a `$$x` parameter given a value known only at run time (no binding)
    Type* type = nullptr;   // the bound type, or the type of the value
    ConstValue value;
  };
  using Bindings = std::vector<PolyBinding>;

  struct PolyInstance {
    Symbol* tmpl = nullptr;  // the template's symbol
    std::string desc;        // "T = int, N = 3", for diagnostics
    SourceLoc use;           // the first call that used it
    bool used = false;       // used by a call (in runtime code or only by #run)
    std::vector<bool> baked; // per template parameter: baked into the instance (no argument at run time)
  };
  std::map<std::pair<const Node*, std::string>, Symbol*> poly_procs_;  // (template, bindings) -> instance
  std::unordered_map<ProcLit*, PolyInstance> poly_instances_;
  std::map<std::pair<const Node*, std::string>, Type*> poly_structs_;  // (template, bindings) -> instance
  struct PolyStructInstance {
    Symbol* tmpl = nullptr;
    Bindings args;
  };
  std::unordered_map<Type*, PolyStructInstance> poly_struct_types_;

  // How a call's arguments map onto a template's parameters.
  struct ArgMap {
    std::vector<Expr*> params;  // per parameter; null when not given
    std::vector<Expr*> extra;   // arguments of the variadic parameter
    Expr* spread = nullptr;     // `..array` given for the variadic parameter instead
    std::vector<int> param_of;  // per call argument: its parameter
  };

  // The index of p's `..T` parameter, or -1. Parameters before it take the
  // positional arguments, the variadic one the rest; those after it are
  // passed by name.
  static int vararg_index(const ProcLit* p) {
    for (size_t i = 0; i < p->params.size(); ++i)
      if (p->params[i]->is_vararg) return (int)i;
    return -1;
  }

  static bool is_poly_proc_decl(const Symbol* s) {
    if (!is_proc_decl(s->decl, s->decl_index)) return false;
    auto* p = static_cast<ProcLit*>(s->decl->values[s->decl_index]);
    return p->is_poly || p->poly_returns;
  }
  static bool is_poly_struct_decl(const Symbol* s) {
    const Decl* d = s->decl;
    if (!d || !d->is_const || d->values.size() != d->names.size()) return false;
    const Expr* v = d->values[s->decl_index];
    return v->kind == NK::StructDef && !static_cast<const StructDef*>(v)->params.empty();
  }
  static StructDef* poly_struct_def(const Symbol* s) { return static_cast<StructDef*>(s->decl->values[s->decl_index]); }

  static int binding_index(const Bindings& b, const std::string& name) {
    for (size_t i = 0; i < b.size(); ++i)
      if (b[i].name == name) return (int)i;
    return -1;
  }

  // Calls f on each `$X` in a type expression (each name, `$X` or `X`, if `all`).
  template <typename F>
  static void for_each_poly(Expr* e, F& f, bool all = false) {
    if (!e) return;
    switch (e->kind) {
      case NK::Ident:
        if (all || static_cast<Ident*>(e)->poly) f(static_cast<Ident*>(e));
        return;
      case NK::PtrType: for_each_poly(static_cast<PtrType*>(e)->elem, f, all); return;
      case NK::ArrType:
        for_each_poly(static_cast<ArrType*>(e)->count, f, all);
        for_each_poly(static_cast<ArrType*>(e)->elem, f, all);
        return;
      case NK::Call:
        for (auto& a : static_cast<Call*>(e)->args) for_each_poly(a.value, f, all);
        return;
      case NK::ProcType:
        for (Expr* x : static_cast<ProcTypeExpr*>(e)->params) for_each_poly(x, f, all);
        for (Expr* x : static_cast<ProcTypeExpr*>(e)->returns) for_each_poly(x, f, all);
        return;
      default:
        return;
    }
  }
  // Whether type expression e names `name` (as `$name` or `name`).
  static bool mentions(Expr* e, const std::string& name) {
    bool found = false;
    auto f = [&](Ident* id) { found |= id->name == name; };
    for_each_poly(e, f, true);
    return found;
  }
  // Whether value expression e (a constant's value, unchecked) names `name`.
  static bool value_mentions(Expr* e, const std::string& name) {
    if (!e) return false;
    switch (e->kind) {
      case NK::Ident: return static_cast<Ident*>(e)->name == name;
      case NK::Unary: return value_mentions(static_cast<Unary*>(e)->operand, name);
      case NK::Binary:
        return value_mentions(static_cast<Binary*>(e)->lhs, name) || value_mentions(static_cast<Binary*>(e)->rhs, name);
      case NK::Call: {
        auto* c = static_cast<Call*>(e);
        if (value_mentions(c->callee, name)) return true;
        for (auto& a : c->args)
          if (value_mentions(a.value, name)) return true;
        return false;
      }
      case NK::Index:
        return value_mentions(static_cast<Index*>(e)->base, name) || value_mentions(static_cast<Index*>(e)->index, name);
      case NK::Member: return value_mentions(static_cast<Member*>(e)->base, name);
      case NK::Cast:
        return value_mentions(static_cast<Cast*>(e)->type_expr, name) || value_mentions(static_cast<Cast*>(e)->operand, name);
      case NK::Ifx: {
        auto* x = static_cast<Ifx*>(e);
        return value_mentions(x->cond, name) || value_mentions(x->then_e, name) || value_mentions(x->else_e, name);
      }
      default: return mentions(e, name);
    }
  }
  static Ident* find_poly(Expr* e) {
    Ident* found = nullptr;
    auto f = [&](Ident* id) { if (!found) found = id; };
    for_each_poly(e, f);
    return found;
  }

  // A parameter type as written, for diagnostics: `[]$T`, `Vec(T)`.
  static std::string pattern_str(const Expr* e) {
    if (!e) return "";
    switch (e->kind) {
      case NK::Ident: {
        auto* id = static_cast<const Ident*>(e);
        return (id->poly ? "$" : "") + id->name;
      }
      case NK::IntLit: return i128_str((i128) static_cast<const IntLit*>(e)->value);
      case NK::Member: {
        auto* m = static_cast<const Member*>(e);
        return (m->base ? pattern_str(m->base) : "") + "." + m->name;
      }
      case NK::PtrType: return "*" + pattern_str(static_cast<const PtrType*>(e)->elem);
      case NK::ArrType: {
        auto* a = static_cast<const ArrType*>(e);
        std::string pre = a->akind == ArrayKind::View      ? "[]"
                          : a->akind == ArrayKind::Dynamic ? "[..]"
                                                           : "[" + pattern_str(a->count) + "]";
        return pre + pattern_str(a->elem);
      }
      case NK::Call: {
        auto* c = static_cast<const Call*>(e);
        std::string s = pattern_str(c->callee) + "(";
        for (size_t i = 0; i < c->args.size(); ++i) s += (i ? ", " : "") + pattern_str(c->args[i].value);
        return s + ")";
      }
      case NK::ProcType: {
        auto* p = static_cast<const ProcTypeExpr*>(e);
        std::string s = "(";
        for (size_t i = 0; i < p->params.size(); ++i) s += (i ? ", " : "") + pattern_str(p->params[i]);
        s += ")";
        for (size_t i = 0; i < p->returns.size(); ++i) s += (i ? ", " : " -> ") + pattern_str(p->returns[i]);
        return s;
      }
      default:
        return "...";
    }
  }
  static std::string proc_pattern_str(const ProcLit* p) {
    std::string s = "(";
    for (size_t i = 0; i < p->params.size(); ++i) {
      const Decl* d = p->params[i];
      s += (i ? ", " : "") + std::string(d->auto_bake ? "$$" : d->is_baked ? "$" : "") + d->names[0].name;
      if (d->type_expr) s += ": " + std::string(d->is_vararg ? ".." : "") + pattern_str(d->type_expr);
    }
    s += ")";
    for (size_t i = 0; i < p->returns.size(); ++i) s += (i ? ", " : " -> ") + pattern_str(p->returns[i].type_expr);
    return s;
  }

  static std::string const_key(const ConstValue& v) {
    switch (v.kind) {
      case ConstValue::Int: case ConstValue::Address: return i128_str(v.i);
      case ConstValue::Float: {
        char buf[48];
        snprintf(buf, sizeof buf, "%a", v.f);
        return buf;
      }
      case ConstValue::Bool: return v.b ? "true" : "false";
      case ConstValue::String: return std::to_string(v.s.size()) + ":" + v.s;
      case ConstValue::TypeV: return "type " + std::to_string((uintptr_t)v.t);
      case ConstValue::Null: return "null";
      case ConstValue::Code: return "code " + i128_str(v.i);
      case ConstValue::Proc: return "proc " + std::to_string((uintptr_t)v.proc);
      case ConstValue::Aggregate: {
        std::string k = "{";
        for (const ConstValue& e : *v.elems) k += const_key(e) + ",";
        return k + "}";
      }
      default: return "?";
    }
  }
  static std::string binding_key(const Bindings& b) {
    std::string k;
    for (auto& x : b)
      k += x.runtime ? std::string("rt;")
                     : std::to_string((uintptr_t)x.type) + (x.is_value ? "=" + const_key(x.value) : "") + ";";
    return k;
  }
  static std::string value_str(const PolyBinding& x) {
    if (x.runtime) return "(not constant)";
    if (!x.is_value) return type_name(x.type);
    const ConstValue& v = x.value;
    switch (v.kind) {
      case ConstValue::Int: return i128_str(v.i);
      case ConstValue::Float: {
        std::ostringstream os;
        os << v.f;
        return os.str();
      }
      case ConstValue::Bool: return v.b ? "true" : "false";
      case ConstValue::String: return "\"" + v.s + "\"";
      case ConstValue::Aggregate: return "{...}";
      case ConstValue::Code: return "(Code)";
      case ConstValue::Proc: return v.proc->name.empty() ? std::string("(procedure)") : v.proc->name;
      default: return const_key(v);
    }
  }
  static std::string bindings_desc(const Bindings& b) {
    std::string s;
    for (auto& x : b) s += (s.empty() ? "" : ", ") + x.name + " = " + value_str(x);
    return s;
  }

  // A scope declaring the bound variables of `b`, inside `parent`.
  Scope* bind_scope(Scope* parent, const Bindings& b) {
    Scope* sc = new_scope(parent, parent->proc);
    for (auto& x : b) {
      if (!x.bound || x.runtime) continue;
      Symbol* s = declare(sc, x.name, x.is_value ? SymKind::Const : SymKind::Type, x.loc);
      s->type = x.is_value ? x.type : T.type_t;
      s->cv = x.is_value ? x.value : ConstValue::of_type(x.type);
      s->state = Symbol::State::Resolved;
    }
    return sc;
  }

  // Runs f with the template scope `tscope` plus the bindings `b` as the
  // current scope. (On an error the context is left as it is; callers that
  // catch errors restore their own saved context.)
  template <typename F>
  auto with_bindings(Scope* tscope, const Bindings& b, F f) {
    Context c = save();
    scope_ = bind_scope(tscope, b);
    proc_ = tscope->proc;
    loops_.clear();
    defer_depth_ = 0;
    macros_.clear();
    auto r = f();
    restore(c);
    return r;
  }

  // A parameter type of a template, with the bindings made so far. The type
  // expression is cloned: checking caches results in the tree.
  Type* param_type_in(Symbol* tmpl, const Bindings& b, Expr* type_expr) {
    return with_bindings(tmpl->scope, b, [&] {
      Expr* e = clone_expr(ast_, type_expr);
      return resolve_type(e);
    });
  }

  // The type of compile-time parameter `d`: declared (`$N: int`) or that of
  // its default value (`$N := 10`).
  Type* baked_param_type(Symbol* tmpl, const Bindings& b, Decl* d) {
    if (d->type_expr) return param_type_in(tmpl, b, d->type_expr);
    return with_bindings(tmpl->scope, b, [&] {
      Expr* v = clone_expr(ast_, d->values[0]);
      return check_value(v, nullptr);
    });
  }

  // In parameter type patterns, `Table($K, $V)` for a polymorphic struct with
  // more parameters: the missing ones get hidden variables (`$__Table_3`), so
  // the pattern matches any instance, whatever its other parameters are. A
  // bare `Table` is `Table` with all of them hidden.
  // Returns whether the pattern is (now) polymorphic.
  bool complete_struct_patterns(Expr*& e) {
    if (!e) return false;
    switch (e->kind) {
      case NK::Ident: {
        auto* id = static_cast<Ident*>(e);
        if (id->poly) return true;
        Symbol* s = find(id->name, id->loc).sym;
        if (!s || !is_poly_struct_decl(s)) return false;
        e = ast_.make<Call>(id->loc, id);
        complete_struct_patterns(e);
        return true;
      }
      case NK::PtrType: return complete_struct_patterns(static_cast<PtrType*>(e)->elem);
      case NK::ArrType: return complete_struct_patterns(static_cast<ArrType*>(e)->elem);
      case NK::Call: {
        auto* c = static_cast<Call*>(e);
        bool poly = c->args.empty();
        for (auto& a : c->args) poly |= complete_struct_patterns(a.value);
        for (auto& a : c->args) poly |= find_poly(a.value) != nullptr;
        Symbol* ps = poly ? poly_struct_named(c->callee) : nullptr;
        if (!ps) return false;
        StructDef* sd = poly_struct_def(ps);
        std::vector<bool> given(sd->params.size(), false);
        size_t pos = 0;
        for (auto& a : c->args) {
          if (a.name.empty()) {
            if (pos < given.size()) given[pos++] = true;
          } else {
            for (size_t k = 0; k < sd->params.size(); ++k)
              if (sd->params[k]->names[0].name == a.name) given[k] = true;
          }
        }
        for (size_t k = 0; k < given.size(); ++k) {
          if (given[k]) continue;
          auto* id = ast_.make<Ident>(c->loc, cat("__", ps->name, "_", k));
          id->poly = true;
          c->args.push_back(Arg{sd->params[k]->names[0].name, c->loc, id});
        }
        return true;
      }
      default:
        return find_poly(e) != nullptr;
    }
  }

  void validate_poly_proc(ProcLit* p) {
    for (size_t i = 1; i < p->returns.size(); ++i)
      if (Ident* id = find_poly(p->returns[i].type_expr))
        fail(id->loc, "'$", id->name, "' can only be introduced in the first return type (its type comes from where "
             "the call's result is used)");
    if (p->is_foreign) fail(p->loc, "a #foreign procedure cannot be polymorphic");
    if (p->elsewhere) fail(p->loc, "an #elsewhere procedure cannot be polymorphic");
    for (Decl* d : p->params) {
      if (!d->is_baked && !d->auto_bake) continue;
      const std::string& n = d->names[0].name;
      if (d->is_vararg) fail(d->loc, "compile-time parameter '$", n, "' cannot be variadic");
      if (d->is_using) fail(d->loc, "'using' is not allowed on compile-time parameter '$", n, "'");
    }
    poly_vars(p);  // reports a variable introduced twice
  }

  void validate_poly_struct(StructDef* sd, const std::string& name) {
    std::unordered_set<std::string> seen;
    for (Decl* d : sd->params) {
      if (!seen.insert(d->names[0].name).second)
        fail(d->loc, "duplicate parameter '", d->names[0].name, "' in polymorphic struct '", name, "'");
      if (Ident* id = find_poly(d->type_expr))
        fail(id->loc, "'$", id->name, "' is not allowed in the type of a struct parameter");
    }
  }

  // The type variables and compile-time parameters of a polymorphic
  // procedure, unbound, in order of appearance.
  Bindings poly_vars(ProcLit* p) {
    Bindings b;
    auto add = [&](const std::string& n, SourceLoc loc) {
      if (binding_index(b, n) >= 0)
        fail(loc, "'$", n, "' is introduced twice in '", p->name, "'; write later uses as plain '", n, "'");
      PolyBinding x;
      x.name = n;
      x.loc = loc;
      b.push_back(x);
    };
    auto visit = [&](Ident* id) { add(id->name, id->loc); };
    for (Decl* d : p->params) {
      if (d->is_baked || d->auto_bake) add(d->names[0].name, d->loc);
      for_each_poly(d->type_expr, visit);
    }
    for (auto& r : p->returns) for_each_poly(r.type_expr, visit);  // `-> $R`: from the call's expected type
    return b;
  }

  // `type_of(f)` where f names several procedures (an overload set) or a
  // polymorphic one; null for anything else. A polymorphic procedure's type
  // has its type variables as Polymorphic_Variable types: `(x: $T) -> T` is
  // `($T) -> $T`; a pattern that is not built from them with pointers,
  // arrays and procedure types (`Table($K, $V)`, `[$N] T`) is one variable
  // named after the pattern.
  Type* described_proc_type(Expr* e) {
    if (e->kind != NK::Ident || static_cast<Ident*>(e)->backtick) return nullptr;
    auto* id = static_cast<Ident*>(e);
    Found f = find(id->name, id->loc);
    if (!f.sym || f.via || f.enum_type || !is_proc_decl(f.sym->decl, f.sym->decl_index)) return nullptr;
    std::vector<Symbol*> cands;
    Builtin fallback = Builtin::None;
    gather_procs(id->name, cands, fallback);
    proc_distance_.clear();
    if (cands.empty()) return nullptr;
    for (Symbol* s : cands) resolve(s);
    if (cands.size() == 1) return cands[0]->kind == SymKind::PolyProc ? poly_proc_type(cands[0]) : nullptr;
    std::vector<Type*> types;
    for (Symbol* s : cands) {
      if (s->kind == SymKind::PolyProc) types.push_back(poly_proc_type(s));
      else if (s->kind == SymKind::Proc) types.push_back(s->type);
    }
    return T.overload_set(types);
  }

  Type* poly_proc_type(Symbol* tmpl) {
    ProcLit* p = tmpl->proc;
    Bindings b = poly_vars(p);
    std::unordered_set<std::string> values;  // compile-time values ($N: int)
    for (Decl* d : p->params)
      if (d->is_baked || d->auto_bake) values.insert(d->names[0].name);
    for (PolyBinding& x : b) {
      if (values.count(x.name)) continue;
      x.bound = true;
      x.type = T.poly_var(x.name);
    }
    // Whether pattern e can be resolved with the variables as types.
    std::function<bool(Expr*)> plain = [&](Expr* e) -> bool {
      if (!e) return true;
      switch (e->kind) {
        case NK::Ident: return !values.count(static_cast<Ident*>(e)->name);
        case NK::PtrType: return plain(static_cast<PtrType*>(e)->elem);
        case NK::ArrType: {
          auto* a = static_cast<ArrType*>(e);
          return plain(a->elem) && (!a->count || (!find_poly(a->count) && std::none_of(values.begin(), values.end(),
                                                    [&](const std::string& v) { return mentions(a->count, v); })));
        }
        case NK::ProcType: {
          auto* pt = static_cast<ProcTypeExpr*>(e);
          for (Expr* x : pt->params) if (!plain(x)) return false;
          for (Expr* x : pt->returns) if (!plain(x)) return false;
          return true;
        }
        default: {
          bool any = false;
          for (const PolyBinding& x : b) any |= mentions(e, x.name);
          return !any;  // (a struct pattern: Table($K, $V))
        }
      }
    };
    auto described = [&](Expr* e) -> Type* {
      if (!plain(e)) return T.poly_var(pattern_str(e));
      return param_type_in(tmpl, b, e);
    };
    std::vector<Type*> params, returns;
    int vararg = -1;
    for (Decl* d : p->params) {
      // (A parameter without a type, `$N := 10`, is its name.)
      Type* t = d->type_expr ? described(d->type_expr) : T.poly_var(d->names[0].name);
      if (d->is_vararg) {
        vararg = (int)params.size();
        t = T.array_of(t, ArrayKind::View);
      }
      params.push_back(t);
    }
    for (auto& r : p->returns) returns.push_back(described(r.type_expr));
    return T.proc(params, returns, p->c_call, vararg);
  }

  // Binds compile-time parameter `x` (declared with type `pt`) to argument `a`.
  void bind_param(PolyBinding& x, Expr*& a, Type* pt, const std::string& owner) {
    check_rv(a, pt == T.type_t ? nullptr : pt);
    if (pt == T.type_t) {
      if (!a->is_const() || a->cv.kind != ConstValue::TypeV)
        fail(a->loc, "parameter '", x.name, "' of '", owner, "' needs a type, not a value of type ", type_name(a->type));
      x.type = a->cv.t;
    } else {
      if (a->is_const() && a->cv.kind == ConstValue::TypeV)
        fail(a->loc, "parameter '", x.name, "' of '", owner, "' needs a value of type ", type_name(pt), ", not a type");
      if (pt->is_proc() && !a->is_const()) {  // a procedure (by name, or a literal) is a constant here
        ProcLit* p = nullptr;
        if (a->kind == NK::Ident && static_cast<Ident*>(a)->sym && static_cast<Ident*>(a)->sym->kind == SymKind::Proc)
          p = static_cast<Ident*>(a)->sym->proc;
        else if (a->kind == NK::ProcLit)
          p = static_cast<ProcLit*>(a);
        if (p) {
          if (arg_cost(a, pt) < 0)
            fail(a->loc, "parameter '", x.name, "' of '", owner, "' needs a ", type_name(pt), ", not ", type_name(a->type));
          if (p->is_macro) fail(a->loc, "an #expand macro cannot be a compile-time parameter");
          want_proc(p);
          a->cv = ConstValue::procedure(p);
        }
      }
      if (!a->is_const())
        fail(a->loc, "parameter '", x.name, "' of '", owner, "' is a compile-time parameter; its argument must be a constant");
      if (arg_cost(a, pt) < 0)
        fail(a->loc, "parameter '", x.name, "' of '", owner, "' needs a ", type_name(pt), ", not ", type_name(a->type));
      x.is_value = true;
      x.type = pt;
      x.value = a->cv;
      if (pt->kind == TypeKind::Float && x.value.kind == ConstValue::Int) x.value = ConstValue::of_float((double)x.value.i);
      if (pt->is_f32() && x.value.kind == ConstValue::Float) x.value.f = (float)x.value.f;
    }
    x.bound = true;
  }

  ArgMap map_args(const std::vector<Arg>& args, ProcLit* p, SourceLoc loc) {
    size_t n = p->params.size();
    int va = vararg_index(p);
    size_t fixed = va >= 0 ? (size_t)va : n;
    ArgMap m;
    m.params.assign(n, nullptr);
    size_t pos = 0;
    bool named_seen = false;
    for (auto& a : args) {
      if (!a.name.empty()) {
        named_seen = true;
        size_t idx = n;
        for (size_t i = 0; i < n; ++i)
          if (p->params[i]->names[0].name == a.name) idx = i;
        if (idx == n) fail(a.name_loc, "procedure '", p->name, "' has no parameter named '", a.name, "'");
        if (m.params[idx]) fail(a.name_loc, "parameter '", a.name, "' is given twice");
        if ((int)idx == va) fail(a.name_loc, "cannot pass a variadic parameter by name");
        m.params[idx] = a.value;
        m.param_of.push_back((int)idx);
        continue;
      }
      if (named_seen) fail(a.value->loc, "positional arguments must come before named ones");
      if (a.spread) {
        check_spread(a, pos, fixed, va >= 0, m.extra.size());
        m.spread = a.value;
        m.param_of.push_back(va);
        continue;
      }
      if (pos < fixed) {
        m.param_of.push_back((int)pos);
        m.params[pos++] = a.value;
      } else if (va >= 0) {
        if (m.spread) fail_after_spread(a.value);
        m.extra.push_back(a.value);
        m.param_of.push_back(va);
      } else {
        fail(a.value->loc, "too many arguments for '", p->name, "': expected ", n);
      }
    }
    return m;
  }

  // A call's arguments without those of compile-time parameters (they are
  // baked into the instance).
  std::vector<Arg> runtime_args(const std::vector<Arg>& args, ProcLit* tmpl, const std::vector<bool>& baked,
                                SourceLoc loc) {
    ArgMap m = map_args(args, tmpl, loc);
    std::vector<Arg> out;
    for (size_t i = 0; i < args.size(); ++i)
      if (!baked[m.param_of[i]]) out.push_back(args[i]);
    return out;
  }
  // Which parameters of template `p` bindings `b` bake into the instance.
  static std::vector<bool> baked_params(ProcLit* p, const Bindings& b) {
    std::vector<bool> out;
    for (Decl* d : p->params) {
      bool k = d->is_baked;
      if (d->auto_bake) k = !b[binding_index(b, d->names[0].name)].runtime;
      out.push_back(k);
    }
    return out;
  }

  // The polymorphic struct a type pattern's callee names (`Vec` in `Vec($T)`), if any.
  Symbol* poly_struct_named(Expr* callee) {
    Symbol* s = nullptr;
    if (callee->kind == NK::Ident) {
      s = find(static_cast<Ident*>(callee)->name, callee->loc).sym;
    } else if (callee->kind == NK::Member && static_cast<Member*>(callee)->base) {
      auto* m = static_cast<Member*>(callee);
      if (Scope* ms = module_of(m->base)) {
        auto it = ms->syms.find(m->name);
        if (it != ms->syms.end()) s = exported_sym(it->second);
      }
    }
    return s && is_poly_struct_decl(s) ? s : nullptr;
  }

  // Matches parameter type pattern `pat` against the type `t` (part of the type
  // of argument `arg`), binding each `$X` in it.
  void match_type(Symbol* tmpl, Expr* pat, Type* t, Expr* arg, const std::string& pname, Bindings& b) {
    auto mismatch = [&] {
      if (find_poly(pat))
        fail(arg->loc, "argument for '", pname, "' has type ", type_name(arg->type), ", which does not match ",
             pattern_str(pat), " in '", tmpl->name, "'");
    };
    auto bind_value = [&](Expr* e, const PolyBinding& v) {  // `$N` in a value position
      if (e->kind != NK::Ident || !static_cast<Ident*>(e)->poly) return;
      PolyBinding& x = b[binding_index(b, static_cast<Ident*>(e)->name)];
      x.bound = true;
      x.is_value = true;
      x.type = v.type;
      x.value = v.value;
    };
    switch (pat->kind) {
      case NK::Ident: {
        auto* id = static_cast<Ident*>(pat);
        if (!id->poly) return;  // a plain name: checked against the instance's parameter type
        PolyBinding& x = b[binding_index(b, id->name)];
        x.bound = true;
        x.type = t;
        return;
      }
      case NK::PtrType:
        if (!t->is_pointer()) return mismatch();
        return match_type(tmpl, static_cast<PtrType*>(pat)->elem, t->elem, arg, pname, b);
      case NK::ArrType: {
        auto* a = static_cast<ArrType*>(pat);
        // []$T also matches fixed and dynamic arrays, which convert to views.
        if (!t->is_array() || (a->akind == ArrayKind::Fixed && !t->is_fixed_array()) ||
            (a->akind == ArrayKind::Dynamic && !t->is_dynamic()))
          return mismatch();
        if (a->akind == ArrayKind::Fixed) {
          PolyBinding count;
          count.type = T.s64;
          count.value = ConstValue::of_int(t->count);
          bind_value(a->count, count);
        }
        return match_type(tmpl, a->elem, t->elem, arg, pname, b);
      }
      case NK::Call: {  // Vec($T): an instance of a polymorphic struct
        auto* c = static_cast<Call*>(pat);
        Scope* saved = scope_;
        scope_ = tmpl->scope;
        Symbol* ps = poly_struct_named(c->callee);
        scope_ = saved;
        if (!ps) return;
        auto it = poly_struct_types_.find(t);
        if (it == poly_struct_types_.end() || it->second.tmpl != ps) return mismatch();
        StructDef* sd = poly_struct_def(ps);
        size_t pos = 0;
        for (auto& a : c->args) {
          size_t idx = pos++;
          if (!a.name.empty())
            for (idx = 0; idx < sd->params.size() && sd->params[idx]->names[0].name != a.name; ++idx) {}
          if (idx >= sd->params.size()) return;
          const PolyBinding& v = it->second.args[idx];
          if (v.is_value) bind_value(a.value, v);
          else match_type(tmpl, a.value, v.type, arg, pname, b);
        }
        return;
      }
      case NK::ProcType: {
        auto* p = static_cast<ProcTypeExpr*>(pat);
        if (!t->is_proc() || p->params.size() != t->params.size() || p->returns.size() != t->returns.size())
          return mismatch();
        for (size_t i = 0; i < p->params.size(); ++i) match_type(tmpl, p->params[i], t->params[i], arg, pname, b);
        for (size_t i = 0; i < p->returns.size(); ++i) match_type(tmpl, p->returns[i], t->returns[i], arg, pname, b);
        return;
      }
      default:
        return;
    }
  }

  // Infers the bindings of polymorphic procedure `tmpl` from arguments that
  // are checked (except hint-dependent ones such as `.{...}`).
  Bindings infer_poly(Symbol* tmpl, ArgMap& m, SourceLoc loc) {
    ProcLit* p = tmpl->proc;
    Bindings b = poly_vars(p);
    std::vector<std::pair<int, Type*>> untyped;  // `$T` given an untyped constant
    struct Lambda {
      ProcTypeExpr* pat;
      Expr* arg;
      std::string pname;
    };
    std::vector<Lambda> lambdas;  // short lambdas with untyped parameters, for procedure type patterns
    auto match_arg = [&](Expr* pat, Expr* a, const std::string& pname) {
      if (!a->type && a->kind == NK::ProcLit && pat->kind == NK::ProcType && needs_hint(a)) {
        lambdas.push_back({static_cast<ProcTypeExpr*>(pat), a, pname});
        return;
      }
      if (!a->type) return;  // .{...}, .[...], .NAME, xx: typed by the instance's parameter
      if (a->type->is_untyped()) {  // `$T` or a later plain `T`
        int k = pat->kind == NK::Ident ? binding_index(b, static_cast<Ident*>(pat)->name) : -1;
        if (k >= 0) untyped.push_back({k, a->type});
        return;
      }
      // `min(3, x)` for `(a: $T, b: T)`: when `$T` was only given an untyped
      // constant, a typed argument for a later plain `T` binds it (the
      // constant then takes that type).
      if (pat->kind == NK::Ident && !static_cast<Ident*>(pat)->poly) {
        int k = binding_index(b, static_cast<Ident*>(pat)->name);
        if (k >= 0 && !b[k].bound && !b[k].is_value &&
            std::any_of(untyped.begin(), untyped.end(), [&](auto& u) { return u.first == k; })) {
          b[k].bound = true;
          b[k].type = a->type;
          return;
        }
      }
      match_type(tmpl, pat, a->type, a, pname, b);
    };
    for (size_t i = 0; i < p->params.size(); ++i) {
      Decl* d = p->params[i];
      const std::string& pname = d->names[0].name;
      if (d->auto_bake) {  // `$$x`: baked if the argument is a constant, else an ordinary parameter
        int k = binding_index(b, pname);
        Expr* a = m.params[i];
        if (!a) {  // the default value, baked
          if (d->values.empty()) fail(loc, "missing argument for parameter '$$", pname, "' of '", p->name, "'");
          Type* pt = d->type_expr ? param_type_in(tmpl, b, d->type_expr) : nullptr;
          with_bindings(tmpl->scope, b, [&] {
            Expr* v = clone_expr(ast_, d->values[0]);
            if (!pt) pt = check_value(v, nullptr);
            bind_param(b[k], v, pt, p->name);
            return 0;
          });
          continue;
        }
        if (!a->type) {  // .{...}, xx, ...: typed by the instance's parameter, so not baked
          b[k].bound = b[k].runtime = true;
          continue;
        }
        if (a->type->is_untyped() && d->type_expr && find_poly(d->type_expr)) {
          default_untyped(m.params[i]);
          a = m.params[i];
        }
        if (d->type_expr) match_arg(d->type_expr, a, pname);
        if (a->is_const() && a->cv.kind != ConstValue::TypeV && a->cv.kind != ConstValue::Code) {
          Type* pt = d->type_expr ? param_type_in(tmpl, b, d->type_expr) : nullptr;
          if (!pt) {
            default_untyped(m.params[i]);
            a = m.params[i];
            pt = a->type;
          }
          bind_param(b[k], m.params[i], pt, p->name);
        } else {
          b[k].bound = b[k].runtime = true;
        }
        continue;
      }
      if (d->is_baked) {
        PolyBinding& x = b[binding_index(b, pname)];
        Type* pt = baked_param_type(tmpl, b, d);
        if (m.params[i]) {
          bind_param(x, m.params[i], pt, p->name);
        } else if (!d->values.empty()) {
          with_bindings(tmpl->scope, b, [&] {
            Expr* v = clone_expr(ast_, d->values[0]);
            bind_param(x, v, pt, p->name);
            return 0;
          });
        } else {
          fail(loc, "missing argument for compile-time parameter '$", pname, "' of '", p->name, "'");
        }
        continue;
      }
      if (!d->type_expr) continue;
      if (d->is_vararg) {
        for (Expr* a : m.extra) match_arg(d->type_expr, a, pname);
        if (m.spread && m.spread->type) {
          Type* st = m.spread->type;
          if (st->kind != TypeKind::Array)
            fail(m.spread->loc, "'..' needs an array, not ", type_name(st));
          match_type(tmpl, d->type_expr, st->elem, m.spread, pname, b);
        }
      } else if (m.params[i]) {
        match_arg(d->type_expr, m.params[i], pname);
      }
    }
    // A variable only given untyped constants gets their default type, as in
    // `x := 1;` (float if any of them is a float).
    for (auto& [k, t] : untyped) {
      if (b[k].bound || t->kind == TypeKind::Null) continue;
      bool any_float = false;
      for (auto& [k2, t2] : untyped) any_float |= k2 == k && t2->kind == TypeKind::UntypedFloat;
      b[k].bound = true;
      b[k].type = any_float ? T.f32 : T.s64;
    }
    // `map(xs, (x) => x * 2)` for `f: (T) -> $R`: the lambda's parameters get
    // the types the pattern has with the bindings so far, then its results
    // (the type of its expression) bind what the pattern's results introduce.
    for (Lambda& l : lambdas) {
      std::vector<Type*> ps;
      for (Expr* x : l.pat->params) {
        for (auto& v : b)
          if (!v.bound && mentions(x, v.name))
            fail(l.arg->loc, "cannot infer the parameter types of this lambda for '", l.pname, "' of '", p->name,
                 "' ('$", v.name, "' is not known from the other arguments); give its parameters types");
        ps.push_back(param_type_in(tmpl, b, x));
      }
      lambda_hint_ = T.proc(ps, {}, false, -1);
      lambda_hint_results_ = false;
      Expr* a = l.arg;
      check(a, lambda_hint_);
      match_type(tmpl, l.pat, a->type, a, l.pname, b);
    }
    // `-> $R`: the type the call's result is expected to have binds it.
    if (!p->returns.empty() && find_poly(p->returns[0].type_expr)) {
      Type* want = result_hint_;
      if (want && !want->is_untyped() && want->kind != TypeKind::Any && want->kind != TypeKind::Void &&
          want->kind != TypeKind::Tuple) {
        IntLit at(loc, 0);
        at.type = want;
        match_type(tmpl, p->returns[0].type_expr, want, &at, "the result", b);
      }
    }
    for (auto& x : b)
      if (!x.bound) {
        bool in_params = false;
        for (Decl* d : p->params) in_params |= (d->is_baked && d->names[0].name == x.name) || mentions(d->type_expr, x.name);
        if (!in_params)
          fail(loc, "cannot infer '$", x.name, "' of '", p->name, "': it is introduced in the return type, and the "
               "call's result is not used where a type is expected (e.g. `x: float = ", p->name, "(...)`)");
        fail(loc, "cannot infer '$", x.name, "' of '", p->name, "' from the arguments (", p->name, " :: ",
             proc_pattern_str(p), ")");
      }
    check_constraints(tmpl, b, loc);
    run_modify(tmpl, b, loc);
    return b;
  }

  // `$T/X` and `$T/interface X` in the parameter types of `tmpl`: the types
  // bound to their variables must satisfy them.
  void check_constraints(Symbol* tmpl, const Bindings& b, SourceLoc loc) {
    std::vector<Ident*> constrained;
    auto f = [&](Ident* id) { if (id->constraint) constrained.push_back(id); };
    for (Decl* d : tmpl->proc->params) for_each_poly(d->type_expr, f);
    for (Ident* id : constrained) {
      int k = binding_index(b, id->name);
      if (k < 0 || !b[k].bound || b[k].is_value || b[k].runtime) continue;
      Type* t = b[k].type;
      std::string why = with_bindings(tmpl->scope, b, [&] { return constraint_failure(id, t); });
      if (!why.empty())
        fail(loc, "'", tmpl->name, "' needs '$", id->name, "/", id->constraint_interface ? "interface " : "",
             pattern_str(id->constraint), "', but ", id->name, " = ", type_name(t), ": ", why);
    }
  }

  // Why type `t` does not satisfy constraint `id->constraint` (empty if it does):
  // * `$T/X`, X a polymorphic struct: t must be an instance of X;
  // * `$T/X`, X a type: t must be X, or a struct with a `using` member that is (or `using`s) X;
  // * `$T/interface X`, X a struct: t must be a struct with every member of X (same name and type).
  std::string constraint_failure(Ident* id, Type* t) {
    Expr* c = id->constraint;
    if (!id->constraint_interface) {
      if (Symbol* ps = poly_struct_named(c)) {
        auto it = poly_struct_types_.find(t);
        if (it != poly_struct_types_.end() && it->second.tmpl == ps) return "";
        return "it is not an instance of " + ps->name;
      }
      Expr* ce = clone_expr(ast_, c);
      Type* x = resolve_type(ce);
      if (uses_type(t, x)) return "";
      return "it is not " + type_name(x) + " and has no 'using' member of that type";
    }
    Expr* ce = clone_expr(ast_, c);
    Type* x = resolve_type(ce);
    if (x->kind != TypeKind::Struct) fail(c->loc, "an interface must be a struct, not ", type_name(x));
    complete_type(x, c->loc);
    if (t->kind != TypeKind::Struct) return "it is not a struct";
    complete_type(t, c->loc);
    for (const std::string& name : member_names(x)) {
      std::vector<int> p1, p2;
      Type* want = find_field(x, name, p1);
      Type* have = find_field(t, name, p2);
      if (!have) return "it has no member '" + name + "'";
      if (have != want) return "its member '" + name + "' is " + type_name(have) + ", not " + type_name(want);
    }
    return "";
  }

  // Whether t is x, or a struct with a `using` member whose type is (or uses) x.
  bool uses_type(Type* t, Type* x) {
    if (t == x) return true;
    if (t->kind != TypeKind::Struct) return false;
    complete_type(t, SourceLoc{});
    for (auto& f : t->fields)
      if ((f.is_using || f.anonymous) && uses_type(f.type, x)) return true;
    return false;
  }

  // The instance of polymorphic procedure `tmpl` whose type is procedure type
  // `want`: its parameter (and result) patterns are matched against want's.
  Symbol* poly_for_type(Symbol* tmpl, Type* want, SourceLoc loc) {
    ProcLit* p = tmpl->proc;
    for (Decl* d : p->params)
      if (d->is_baked || d->auto_bake)
        fail(loc, "polymorphic procedure '", tmpl->name, "' has compile-time parameter '$", d->names[0].name,
             "', so it cannot be used as a value; bake it first (#bake_constants)");
    bool results_inferred = p->short_expr && p->returns.empty();  // `(x: $T) => x - 1`: from the expression
    if (p->params.size() != want->params.size() ||
        (p->returns.size() != want->returns.size() && !results_inferred) ||
        p->variadic != (want->vararg >= 0) || p->c_call != want->c_call)
      fail(loc, "polymorphic procedure '", tmpl->name, "' (", proc_pattern_str(p), ") does not fit ", type_name(want));
    Bindings b = poly_vars(p);
    IntLit at(loc, 0);
    for (size_t i = 0; i < p->params.size(); ++i) {
      Type* t = want->params[i];
      Expr* pat = p->params[i]->type_expr;
      if (p->params[i]->is_vararg) {
        if (t->kind != TypeKind::Array) continue;
        t = t->elem;
      }
      at.type = t;
      if (pat) match_type(tmpl, pat, t, &at, p->params[i]->names[0].name, b);
    }
    for (size_t i = 0; i < p->returns.size(); ++i) {
      at.type = want->returns[i];
      match_type(tmpl, p->returns[i].type_expr, want->returns[i], &at, "the result", b);
    }
    for (auto& x : b)
      if (!x.bound) fail(loc, "cannot infer '$", x.name, "' of '", tmpl->name, "' from ", type_name(want));
    check_constraints(tmpl, b, loc);
    run_modify(tmpl, b, loc);
    Symbol* inst = instantiate_proc(tmpl, b, loc);
    if (inst->type != want)
      fail(loc, "'", tmpl->name, "' with ", bindings_desc(b), " has type ", type_name(inst->type), ", not ",
           type_name(want));
    return inst;
  }

  // The instance of polymorphic procedure `tmpl` for bindings `b`, with its
  // signature checked. It is not registered until use_instance.
  Symbol* instantiate_proc(Symbol* tmpl, const Bindings& b, SourceLoc use) {
    auto key = std::make_pair((const Node*)tmpl->proc, binding_key(b));
    auto it = poly_procs_.find(key);
    if (it != poly_procs_.end()) return it->second;
    auto* p = static_cast<ProcLit*>(clone_expr(ast_, tmpl->proc));
    p->is_poly = false;
    std::vector<bool> baked = baked_params(tmpl->proc, b);
    std::vector<Decl*> params;
    for (size_t i = 0; i < p->params.size(); ++i)
      if (!baked[i]) params.push_back(p->params[i]);
    p->params = params;
    Symbol* s = new_symbol(tmpl->name, SymKind::Proc, tmpl->loc);
    s->scope = tmpl->scope;
    s->is_global = tmpl->is_global;
    s->proc = p;
    s->state = Symbol::State::Resolved;
    poly_instances_[p] = PolyInstance{tmpl, bindings_desc(b), use, false, baked};
    poly_procs_[key] = s;  // before the signature: it may mention the procedure itself
    try {
      NoRecover no_recover(*this);  // (errors here are this try's, not a recovery point's)
      with_bindings(tmpl->scope, b, [&] {
        define_proc(p, /*for_codegen=*/false);
        return 0;
      });
    } catch (const CompileError& e) {
      poly_procs_.erase(key);
      throw CompileError(e.loc, cat(e.what(), "\n    in the signature of polymorphic procedure '", tmpl->name,
                                    "' with ", bindings_desc(b)));
    }
    s->type = p->type;
    return s;
  }

  void use_instance(Symbol* s, SourceLoc use) {
    PolyInstance& in = poly_instances_.at(s->proc);
    if (!in.used) {
      in.used = true;
      in.use = use;
    }
    want_proc(s->proc);
  }

  // Instantiates polymorphic procedure `tmpl` for call `c`; `cost` is how well
  // the arguments fit the instance (as call_cost). Throws if they do not fit.
  Symbol* poly_for_call(Call* c, Symbol* tmpl, int& cost) {
    ProcLit* p = tmpl->proc;
    ArgMap m = map_args(c->args, p, c->loc);
    Bindings b = infer_poly(tmpl, m, c->loc);
    Symbol* inst = instantiate_proc(tmpl, b, c->loc);
    const std::vector<bool>& baked = poly_instances_.at(inst->proc).baked;
    size_t j = 0;
    for (size_t i = 0; i < p->params.size(); ++i) {
      Decl* d = p->params[i];
      if (baked[i]) continue;
      Type* pt = inst->type->params[j++];
      auto fits = [&](Expr* a, Type* want) {
        if (arg_cost(a, want) < 0)
          fail(a->loc, "argument for '", d->names[0].name, "' has type ", a->type ? type_name(a->type) : "?", ", but '",
               p->name, "' with ", bindings_desc(b), " expects ", type_name(want));
      };
      if (d->is_vararg) {
        for (Expr* a : m.extra) fits(a, pt->elem);
        if (m.spread) fits(m.spread, pt);
      } else if (m.params[i]) {
        fits(m.params[i], pt);
      }
    }
    Call runtime(c->loc, c->callee);
    runtime.args = runtime_args(c->args, p, baked, c->loc);
    cost = call_cost(&runtime, inst->type, inst->proc);
    if (cost < 0) fail(c->loc, "the arguments do not fit '", p->name, "' with ", bindings_desc(b));
    return inst;
  }

  // The instance of polymorphic struct `tmpl` for the parameters `args`
  // (checked in the current scope).
  Type* instantiate_struct(Symbol* tmpl, std::vector<Arg>& args, SourceLoc loc) {
    StructDef* sd = poly_struct_def(tmpl);
    size_t n = sd->params.size();
    std::string list;
    for (Decl* d : sd->params) list += (list.empty() ? "" : ", ") + d->names[0].name;
    auto count_error = [&](SourceLoc l) {
      fail(l, "polymorphic struct '", tmpl->name, "' takes ", n, " parameter", n == 1 ? "" : "s", " (", list, "), but ",
           args.size(), args.size() == 1 ? " was" : " were", " given");
    };
    std::vector<Expr**> given(n, nullptr);
    size_t pos = 0;
    for (auto& a : args) {
      if (a.spread) fail(a.value->loc, "'..' is not allowed in the parameters of polymorphic struct '", tmpl->name, "'");
      size_t idx = pos;
      if (!a.name.empty()) {
        for (idx = 0; idx < n && sd->params[idx]->names[0].name != a.name; ++idx) {}
        if (idx == n) fail(a.name_loc, "polymorphic struct '", tmpl->name, "' has no parameter named '", a.name, "'");
      } else if (pos++ >= n) {
        count_error(a.value->loc);
      }
      if (given[idx]) fail(a.value->loc, "parameter '", sd->params[idx]->names[0].name, "' is given twice");
      given[idx] = &a.value;
    }
    Bindings b;
    for (size_t j = 0; j < n; ++j) {
      Decl* d = sd->params[j];
      PolyBinding x;
      x.name = d->names[0].name;
      x.loc = d->loc;
      Type* pt = baked_param_type(tmpl, b, d);
      if (given[j]) {
        bind_param(x, *given[j], pt, tmpl->name);
      } else if (!d->values.empty()) {
        with_bindings(tmpl->scope, b, [&] {
          Expr* v = clone_expr(ast_, d->values[0]);
          bind_param(x, v, pt, tmpl->name);
          return 0;
        });
      } else {
        count_error(loc);
      }
      b.push_back(x);
    }
    if (sd->modify) run_modify_block(sd, tmpl->name, sd->modify, tmpl->scope, b, loc);
    auto key = std::make_pair((const Node*)sd, binding_key(b));
    auto it = poly_structs_.find(key);
    if (it != poly_structs_.end()) return it->second;
    std::string name = tmpl->name + "(";
    for (size_t j = 0; j < n; ++j) name += (j ? ", " : "") + value_str(b[j]);
    name += ")";
    auto* inst = static_cast<StructDef*>(clone_expr(ast_, sd));
    inst->params.clear();
    Type* t = with_bindings(tmpl->scope, b, [&] { return define_struct(inst, name); });
    poly_structs_[key] = t;
    poly_struct_types_[t] = PolyStructInstance{tmpl, b};
    t->poly_source = poly_source_type(tmpl);
    for (const PolyBinding& x : b) {
      if (x.runtime) continue;
      if (x.is_value) t->poly_params.push_back({x.name, x.type, std::make_shared<const ConstValue>(x.value)});
      else t->poly_params.push_back({x.name, T.type_t, std::make_shared<const ConstValue>(ConstValue::of_type(x.type))});
    }
    return t;
  }

  // The struct type that stands for polymorphic struct `tmpl` itself in type
  // information (an instance's polymorph_source_struct): its name and its
  // members, made from the first instance `inst` (bindings `b`). A member
  // type that uses the parameters is described as in the type of a
  // polymorphic procedure: a type parameter is a Type_Info_Polymorphic_Variable
  // named after it, pointers, arrays and procedure types are built around
  // that, and other patterns (`[N] T` with a value parameter N, `Table(K, V)`)
  // are one variable named as written. A member declared without a type
  // (`x := v;`) has the instance's type. The offsets depend on the
  // parameters, so they are -1.
  std::unordered_map<Symbol*, Type*> poly_source_types_;
  Type* poly_source_type(Symbol* tmpl) {
    Type*& t = poly_source_types_[tmpl];
    if (!t) {
      t = T.new_struct(tmpl->name);
      t->layout_state = Type::LayoutState::Done;
      t->is_poly_source = true;
    }
    return t;
  }
  void describe_poly_source(Symbol* tmpl, Type* inst, const Bindings& b) {
    Type* t = inst->poly_source;
    t->poly_source_described = true;
    t->is_union = inst->is_union;
    t->no_padding = inst->no_padding;
    t->struct_notes = inst->struct_notes;
    StructDef* sd = poly_struct_def(tmpl);
    std::vector<std::string> names;
    std::unordered_set<std::string> types, values;
    for (const PolyBinding& x : b) {
      names.push_back(x.name);
      (x.is_value || x.runtime ? values : types).insert(x.name);
    }
    auto uses_params = [&](Expr* e) {
      for (const std::string& n : names)
        if (mentions(e, n)) return true;
      return false;
    };
    auto value_uses_params = [&](Expr* e) {
      for (const std::string& n : names)
        if (value_mentions(e, n)) return true;
      return false;
    };
    // The struct's constants that depend on the parameters (`SIZE :: N * 2;`,
    // also through each other) count as uses of them.
    for (bool grew = true; grew;) {
      grew = false;
      for (Decl* d : sd->members) {
        if (!d->is_const || d->names.size() != 1 || d->values.size() != 1 || d->values[0]->kind == NK::ProcLit)
          continue;
        const std::string& n = d->names[0].name;
        if (std::find(names.begin(), names.end(), n) != names.end()) continue;
        if (value_uses_params(d->values[0]) || (d->type_expr && uses_params(d->type_expr))) {
          names.push_back(n);
          grew = true;
        }
      }
    }
    std::function<Type*(Expr*, Type*)> describe = [&](Expr* e, Type* it) -> Type* {
      if (!uses_params(e)) return it;
      switch (e->kind) {
        case NK::Ident:
          if (types.count(static_cast<Ident*>(e)->name)) return T.poly_var(static_cast<Ident*>(e)->name);
          break;
        case NK::PtrType:
          if (it->is_pointer()) return T.pointer_to(describe(static_cast<PtrType*>(e)->elem, it->elem));
          break;
        case NK::ArrType: {
          auto* a = static_cast<ArrType*>(e);
          if (it->is_array() && (!a->count || !uses_params(a->count)))
            return T.array_of(describe(a->elem, it->elem), it->array_kind, it->count);
          break;
        }
        case NK::ProcType: {
          auto* pt = static_cast<ProcTypeExpr*>(e);
          if (!it->is_proc() || pt->params.size() != it->params.size() || pt->returns.size() != it->returns.size())
            break;
          std::vector<Type*> ps, rs;
          for (size_t i = 0; i < pt->params.size(); ++i) {
            Type* want = it->params[i];
            if ((int)i == pt->vararg && want->is_view()) ps.push_back(T.array_of(describe(pt->params[i], want->elem),
                                                                                 ArrayKind::View));
            else ps.push_back(describe(pt->params[i], want));
          }
          for (size_t i = 0; i < pt->returns.size(); ++i) rs.push_back(describe(pt->returns[i], it->returns[i]));
          return T.proc(ps, rs, it->c_call, pt->vararg);
        }
        default: break;
      }
      return T.poly_var(pattern_str(e));
    };
    for (const StructField& f : inst->fields) {
      StructField g;
      g.name = f.name;
      g.offset = -1;
      g.is_using = f.is_using;
      g.anonymous = f.anonymous;
      g.notes = f.notes;
      g.type = f.type;
      for (Decl* d : sd->members) {
        bool named = false;
        for (auto& n : d->names) named |= n.name == f.name;
        if (!named || f.name.empty()) continue;
        if (d->type_expr) g.type = describe(d->type_expr, f.type);  // (`x := v;`: the instance's type)
        break;
      }
      t->fields.push_back(g);
    }
    // The constants, at the same places among the members. A typed constant
    // (`N : T : 0;`) and a procedure are described like member types (a
    // procedure from its parameter and return types); an untyped one has the
    // instance's type, a type constant is a Type.
    for (const StructConstant& k : inst->constants) {
      StructConstant c = k;
      for (Decl* d : sd->members) {
        if (!d->is_const || d->names.size() != 1 || d->names[0].name != k.name) continue;
        if (k.type == T.type_t) break;
        if (d->type_expr) {
          c.type = describe(d->type_expr, k.type);
        } else if (k.type->is_proc() && d->values.size() == 1 && d->values[0]->kind == NK::ProcLit) {
          auto* pl = static_cast<ProcLit*>(d->values[0]);
          if (pl->params.size() != k.type->params.size() || pl->returns.size() != k.type->returns.size()) break;
          std::vector<Type*> ps, rs;
          for (size_t i = 0; i < pl->params.size(); ++i) {
            Type* want = k.type->params[i];
            Expr* te = pl->params[i]->type_expr;
            if (!te) ps.push_back(want);
            else if (pl->params[i]->is_vararg && want->is_view())
              ps.push_back(T.array_of(describe(te, want->elem), ArrayKind::View));
            else ps.push_back(describe(te, want));
          }
          for (size_t i = 0; i < pl->returns.size(); ++i)
            rs.push_back(pl->returns[i].type_expr ? describe(pl->returns[i].type_expr, k.type->returns[i])
                                                  : k.type->returns[i]);
          c.type = T.proc(ps, rs, k.type->c_call, k.type->vararg);
        }
        break;
      }
      t->constants.push_back(c);
    }
  }

  // ------------------------------------------------------------------ metaprogramming
  //
  // `#code` makes a Code constant: an id into codes_, which keeps the syntax
  // unchecked. `#insert` checks a fresh copy of it (or parses a string) where
  // it is used, rewriting the tree in place, so code generation and the #run
  // interpreter only ever see ordinary checked nodes.
  //
  // A call of an #expand macro becomes a MacroExpansion: the parameters as
  // locals of the caller, then a copy of the macro body, checked in a scope
  // whose parent is the macro's own scope (names in the body mean what they
  // mean where the macro is declared). Backtick names reach the caller's
  // scope (MacroCtx::caller_scope).

  // Registers inserted text as a source file, so errors in it point into it.
  uint32_t insert_source(const std::string& text, SourceLoc at) {
    return sm_.add(cat("<inserted at ", sm_.get(at.file).path, ":", at.line, ">"), text, at);
  }

  // The constant an #insert operand evaluates to: Code or a string.
  ConstValue insert_operand(Expr*& op) {
    Type* t = check_value(op, nullptr);
    if (t->kind != TypeKind::Code && t->kind != TypeKind::String)
      fail(op->loc, "#insert needs a Code or string constant, not a value of type ", type_name(t));
    if (!op->is_const())
      fail(op->loc, "#insert needs a compile-time constant (a #code value, or a string made with #run)");
    return op->cv;
  }

  const CodeEntry& code_entry(const ConstValue& v) {
    if (v.kind != ConstValue::Code || v.i < 1 || (size_t)v.i > codes_.size())
      fail(SourceLoc{}, "internal error: invalid Code value");
    return codes_[(size_t)v.i - 1];
  }

  // Runs f in the context where Code `c` is checked. That is the insertion
  // point, except for code inserted by a macro that its caller wrote (a Code
  // argument): that code means what it means at the call, so it is checked
  // in a new scope inside the one it was written in, with the caller's macro
  // context (its `return` and backtick names are the caller's).
  template <typename F>
  void in_code_context(const CodeEntry& c, F f) {
    bool on_chain = false;
    for (Scope* s = scope_; s && !on_chain; s = s->parent) on_chain = s == c.scope;
    int current = macros_.empty() ? 0 : macros_.back().id;
    if (!(on_chain && c.macro_id == current) && c.scope && !c.scope->is_module && c.scope != universe_ &&
        c.scope->proc == proc_) {
      size_t keep = 0;
      bool found = c.macro_id == 0;
      for (size_t k = 0; k < macros_.size() && !found; ++k)
        if (macros_[k].id == c.macro_id) {
          keep = k + 1;
          found = true;
        }
      if (found && keep < macros_.size()) {
        // Backtick declarations the macros being left made in the blocks
        // around this point (innermost first) are visible to the code.
        std::vector<Symbol*> visible;
        for (auto it = nested_backticks_.rbegin(); it != nested_backticks_.rend(); ++it) {
          bool left = false;
          for (size_t k = keep; k < macros_.size(); ++k) left |= macros_[k].id == it->first;
          if (!left) continue;
          for (Scope* sc = scope_; sc; sc = sc->parent)
            if (sc == it->second->scope) {
              visible.push_back(it->second);
              break;
            }
        }
        ContextGuard guard(*this);
        in_run_operand_ = macros_[keep].caller_in_run_operand;
        macros_.resize(keep);
        scope_ = new_scope(c.scope, proc_);
        for (Symbol* v : visible) scope_->syms.emplace(v->name, v);  // keeps an inner one of the same name
        f();
        return;
      }
    }
    f();
  }

  // `#insert,scope(target)`: target must be a Code constant. (Source text, a
  // string, is always checked at the #insert, so there it changes nothing.)
  void check_insert_scope_target(Expr* target) {
    if (!target) return;
    Type* t = check_value(target, nullptr);
    if (t->kind != TypeKind::Code || !target->is_const())
      fail(target->loc, "#insert,scope(...) needs a Code constant (code whose scope to use), or nothing");
  }

  // Runs f where inserted Code `c` is checked: where it was written
  // (in_code_context), or for `#insert,scope()` right at the #insert, or for
  // `#insert,scope(target)` where Code `target` was written.
  template <typename F>
  void in_insert_scope(const CodeEntry& c, bool scope_given, Expr* target, F f) {
    if (!scope_given) return in_code_context(c, f);
    check_insert_scope_target(target);
    if (!target) {  // here, with the names where the code was written behind the ones here
      ContextGuard guard(*this);
      scope_ = new_scope(scope_, proc_);
      if (c.scope && c.scope->proc == proc_ && c.scope != scope_) scope_->also = c.scope;
      f();
      return;
    }
    CodeEntry where = code_entry(target->cv);
    where.expr = c.expr;
    where.block = c.block;
    in_code_context(where, f);
  }

  // `#insert x;` as a statement: the inserted statements are checked in the
  // current scope (an inserted declaration is visible after the #insert).
  void check_insert(Insert* ins) {
    ConstValue v = insert_operand(ins->operand);
    if (ins->insert_scope) check_insert_scope_target(ins->scope_target);
    auto* blk = ast_.make<Block>(ins->loc);
    blk->scope = scope_;
    ins->result = blk;
    with_note(insert_note(ins->loc), [&] {
      if (v.kind == ConstValue::String) {
        if (ins->remove_code || ins->break_code || ins->continue_code)
          fail(ins->loc, "#insert (remove / break / continue = ...) needs a Code value, not a string");
        blk->stmts = parse_source_stmts(ast_, sm_, insert_source(v.s, ins->loc), false);
        for (Stmt* x : blk->stmts) check_stmt(x);
        return 0;
      }
      const CodeEntry& c = code_entry(v);
      ins->from_code = true;
      if (c.block) blk->stmts = static_cast<Block*>(clone_stmt(ast_, c.block))->stmts;
      else blk->stmts.push_back(ast_.make<ExprStmt>(c.expr->loc, clone_expr(ast_, c.expr)));
      if (ins->remove_code) insert_removes_.push_back({ins->remove_code, save(), in_run_operand_});
      auto fb = c.block ? for_bodies_.find(c.block) : for_bodies_.end();
      bool jumps = ins->break_code || ins->continue_code;
      if (jumps)
        insert_jumps_.push_back({ins->break_code, ins->continue_code, save(), in_run_operand_, loops_.size(),
                                 fb != for_bodies_.end() ? fb->second : nullptr});
      if (fb != for_bodies_.end()) body_insert_loops_.push_back({fb->second, loops_.empty() ? nullptr : loops_.back()});
      in_insert_scope(c, ins->insert_scope, ins->scope_target, [&] {
        for (Stmt* x : blk->stmts) check_stmt(x);
      });
      if (fb != for_bodies_.end()) body_insert_loops_.pop_back();
      if (jumps) insert_jumps_.pop_back();
      if (ins->remove_code) insert_removes_.pop_back();
      return 0;
    });
  }

  // `#insert x` as an expression: the expression is replaced by the inserted one.
  Type* check_insert_expr(Expr*& e, Type* hint) {
    auto* d = static_cast<DirectiveExpr*>(e);
    ConstValue v = insert_operand(d->operand);
    if (d->insert_scope) check_insert_scope_target(d->scope_target);
    SourceLoc at = d->loc;
    return with_note(insert_note(at), [&] {
      Expr* x;
      if (v.kind == ConstValue::String) {
        x = parse_source_expr(ast_, sm_, insert_source(v.s, at));
        e = x;
        return check(e, hint);
      }
      const CodeEntry& c = code_entry(v);
      if (!c.expr) fail(at, "a #code block cannot be inserted as an expression (insert it as a statement)");
      x = clone_expr(ast_, c.expr);
      e = x;
      Type* t = nullptr;
      d->inserted = x;
      in_insert_scope(c, d->insert_scope, d->scope_target, [&] { t = check(e, hint); });
      d->inserted = e;  // (what checking it made of it)
      return t;
    });
  }

  // The members a struct body's `#insert x;` makes.
  std::vector<Decl*> inserted_members(Decl* d) {
    ConstValue v = insert_operand(d->insert);
    if (v.kind == ConstValue::String) return parse_source_members(ast_, sm_, insert_source(v.s, d->loc));
    const CodeEntry& c = code_entry(v);
    if (!c.block) fail(c.loc, "only a #code block of member declarations can be inserted into a struct");
    std::vector<Decl*> out;
    for (Stmt* x : static_cast<Block*>(clone_stmt(ast_, c.block))->stmts) {
      if (x->kind != NK::Decl) fail(x->loc, "only member declarations can be inserted into a struct");
      out.push_back(static_cast<Decl*>(x));
    }
    return out;
  }

  // The innermost macro expansion, for a construct (`what`) that must be at
  // the top level of a macro body.
  const MacroCtx& top_level_macro(SourceLoc loc, const char* what) {
    if (macros_.empty()) fail(loc, what, " is only allowed in the body of an #expand macro");
    if (scope_ != macros_.back().body_scope) fail(loc, what, " must be at the top level of the macro body");
    return macros_.back();
  }

  // `name: a name of the scope the macro was called from.
  Type* check_backtick_name(Expr*& e, Type* hint) {
    auto* id = static_cast<Ident*>(e);
    if (macros_.empty())
      fail(id->loc, "backtick names (`", id->name, ") are only allowed in the body of an #expand macro");
    MacroCtx m = macros_.back();
    // In a for_expansion for `for x, i: ...`, `it and `it_index are x and i.
    if (id->name == "it" && !m.rename_it.empty()) id->name = m.rename_it;
    else if (id->name == "it_index" && !m.rename_index.empty()) id->name = m.rename_index;
    // A backtick declaration of this macro in an enclosing block (`it := ...; ... `it).
    for (auto it = nested_backticks_.rbegin(); it != nested_backticks_.rend(); ++it) {
      if (it->first != m.id || it->second->name != id->name) continue;
      for (Scope* sc = scope_; sc; sc = sc->parent)
        if (sc == it->second->scope) {
          id->sym = it->second;
          return check_name(e, hint);
        }
    }
    ContextGuard guard(*this);
    macros_.pop_back();
    scope_ = m.caller_scope;
    in_run_operand_ = m.caller_in_run_operand;
    Found f = find(id->name, id->loc);
    if (!f.sym && !f.via && !f.enum_type)
      fail(id->loc, "'`", id->name, "': '", id->name, "' is not declared where macro '", m.exp->macro->name,
           "' is called (", sm_.describe(m.exp->loc), ")");
    return check_name(e, hint);
  }

  // Expands a call of #expand macro `ms`.
  Expr* expand_macro(Call* c, Symbol* ms, Type* hint) {
    ProcLit* m = ms->proc;
    if (macros_.size() >= kMaxMacroDepth) {
      throw FinalError(c->loc, cat("#expand macro '", m->name, "' is expanded more than ", kMaxMacroDepth,
                                   " levels deep; does it expand itself without end?\n    the outermost expansion is '",
                                   macros_[0].exp->macro->name, "' at ", sm_.describe(macros_[0].exp->loc)));
    }
    c->proc_type = m->type;
    expanded_macros_.insert(m);
    bind_args(c, m->type, m);  // in the caller's context
    auto* body = ast_.make<Block>(c->loc);
    auto* x = ast_.make<MacroExpansion>(c->loc, m, body);
    const auto& mrets = m->type->returns;
    x->type = mrets.empty() ? T.void_t : mrets.size() == 1 ? mrets[0] : T.tuple(mrets);
    ContextGuard guard(*this);
    MacroCtx ctx;
    ctx.id = ++next_macro_id_;
    ctx.exp = x;
    ctx.caller_scope = scope_;
    ctx.caller_in_run_operand = in_run_operand_;
    ctx.caller_defer_depth = defer_depth_;
    ctx.body_scope = new_scope(m->scope, proc_);
    body->scope = ctx.body_scope;
    if (pending_for_ && m->name == "for_expansion") {
      for_expansions_[pending_for_] = x;
      if (pending_for_->it_name != "it") ctx.rename_it = pending_for_->it_name;
      if (pending_for_->index_name != "it_index") ctx.rename_index = pending_for_->index_name;
      pending_for_ = nullptr;  // not for macros it expands in turn
    }
    // A bare break in the body may leave a loop of the caller, unless that
    // would cross a defer or the #run boundary.
    if (defer_depth_ > 0 || in_run_operand_) loops_.clear();
    ctx.caller_loop = loops_.empty() ? nullptr : loops_.back();
    macros_.push_back(ctx);
    scope_ = ctx.body_scope;
    in_run_operand_ = false;
    defer_depth_ = 0;
    std::string name = m->name.empty() ? "<anonymous>" : m->name;
    with_note("in the expansion of macro '" + name + "' at " + sm_.describe(c->loc), [&] {
      for (size_t i = 0; i < m->params.size(); ++i) {
        Decl* pd = m->params[i];
        Expr* a = c->resolved_args[i];
        const DeclName& pn = pd->names[0];
        // A for_expansion's For_Flags is a constant too (`#if flags & .REVERSE`).
        if (m->type->params[i] == for_flags_t_ && a->is_const()) {
          Symbol* s = declare(scope_, pn.name, SymKind::Const, pn.loc);
          s->type = for_flags_t_;
          s->cv = a->cv;
          s->state = Symbol::State::Resolved;
          continue;
        }
        if (m->type->params[i]->kind == TypeKind::Code) {  // a constant: #insert can use it
          if (!a->is_const())
            fail(a->loc, "the argument for Code parameter '", pn.name, "' of macro '", name,
                 "' must be a constant (#code ... or a Code constant)");
          Symbol* s = declare(scope_, pn.name, SymKind::Const, pn.loc);
          s->type = T.code_t;
          s->cv = a->cv;
          s->state = Symbol::State::Resolved;
          continue;
        }
        auto* d = ast_.make<Decl>(a->loc);  // other parameters are locals, evaluated once, in order
        d->names.push_back(pn);
        d->values.push_back(a);
        d->is_using = pd->is_using;
        body->stmts.push_back(d);
        bool constant_arg = a->is_const();
        check_local_decl(d);
        if (constant_arg && !d->syms.empty()) constant_macro_params_.insert(d->syms[0]);  // is_constant(x)
      }
      auto* copy = static_cast<Block*>(clone_stmt(ast_, m->body));
      for (Stmt* st : copy->stmts) {
        body->stmts.push_back(st);
        check_stmt(st);
      }
      if (!m->type->returns.empty() && !always_returns(body, x))
        fail(m->loc, "macro '", name, "' does not return a value on all paths");
      return 0;
    });
    (void)hint;
    return x;
  }

  // ---- #modify

  struct ModifyResult {
    bool ok = true;
    std::string message;
    std::vector<Type*> types;  // the type variables afterwards, in binding order
  };
  std::map<std::pair<const Node*, std::string>, ModifyResult> modify_results_;

  template <typename F>
  static void for_each_return(Stmt* s, F& f) {
    if (!s) return;
    switch (s->kind) {
      case NK::Return: f(static_cast<Return*>(s)); return;
      case NK::Block:
        for (Stmt* x : static_cast<Block*>(s)->stmts) for_each_return(x, f);
        return;
      case NK::If:
        for_each_return(static_cast<If*>(s)->then_s, f);
        for_each_return(static_cast<If*>(s)->else_s, f);
        return;
      case NK::While: for_each_return(static_cast<While*>(s)->body, f); return;
      case NK::For: for_each_return(static_cast<For*>(s)->body, f); return;
      case NK::Defer: for_each_return(static_cast<Defer*>(s)->body, f); return;
      case NK::PushContext: for_each_return(static_cast<PushContext*>(s)->body, f); return;
      case NK::Switch:
        for (auto& c : static_cast<Switch*>(s)->cases)
          for (Stmt* x : c.body) for_each_return(x, f);
        return;
      case NK::StaticIf:
        for (Stmt* x : static_cast<StaticIf*>(s)->then_s) for_each_return(x, f);
        for (Stmt* x : static_cast<StaticIf*>(s)->else_s) for_each_return(x, f);
        return;
      default:
        return;
    }
  }

  // A checked-looking expression standing for type `t` (a constant).
  Expr* type_const(Type* t, SourceLoc loc) {
    auto* e = ast_.make<Ident>(loc, type_name(t));
    e->type = T.type_t;
    e->cv = ConstValue::of_type(t);
    return e;
  }

  // Runs the #modify block of polymorphic procedure `tmpl` for bindings `b`
  // (cached). The block becomes a procedure executed by the interpreter: the
  // type variables are its `Type` parameters, and each `return ok[, message];`
  // returns them along with the verdict. Compile-time values ($N) stay constants.
  // Runs #modify block `modify` of `owner` (a polymorphic procedure or
  // struct, declared in `tscope`) for bindings `b`.
  ModifyResult eval_modify(const std::string& owner, Block* modify, Scope* tscope, const Bindings& b, SourceLoc loc) {
    SourceLoc ml = modify->loc;
    Type* rt = T.new_struct("#modify result");
    rt->fields.push_back(StructField{"ok", T.bool_t});
    rt->fields.push_back(StructField{"message", T.string_t});
    auto* mp = ast_.make<ProcLit>(ml);
    mp->name = "#modify of '" + owner + "'";
    Bindings values;
    std::vector<Expr*> args;
    std::vector<std::string> vars;
    for (auto& x : b) {
      if (x.is_value || x.runtime) {
        if (!x.runtime) values.push_back(x);
        continue;
      }
      rt->fields.push_back(StructField{x.name, T.type_t});
      auto* d = ast_.make<Decl>(x.loc);
      d->names.push_back({x.name, x.loc});
      d->type_expr = type_const(T.type_t, x.loc);
      mp->params.push_back(d);
      args.push_back(type_const(x.type, loc));
      vars.push_back(x.name);
    }
    T.layout_struct(rt);
    mp->returns.push_back(ReturnSpec{"", type_const(rt, ml), ml});
    mp->body = static_cast<Block*>(clone_stmt(ast_, modify));
    auto rewrite = [&](Return* r) {
      if (r->backtick || r->values.empty() || r->values.size() > 2)
        fail(r->loc, "#modify must return a bool, and optionally a message: return false, \"why\";");
      auto* lit = ast_.make<StructLit>(r->loc, type_const(rt, r->loc));
      lit->args.push_back(Arg{"", r->loc, r->values[0]});
      lit->args.push_back(Arg{"", r->loc, r->values.size() == 2 ? r->values[1] : ast_.make<StringLit>(r->loc, "")});
      for (auto& v : vars) lit->args.push_back(Arg{"", r->loc, ast_.make<Ident>(r->loc, v)});
      r->values = {lit};
    };
    for_each_return(mp->body, rewrite);
    Symbol* ms = new_symbol(mp->name, SymKind::Proc, ml);
    ms->proc = mp;
    ms->state = Symbol::State::Resolved;
    ComptimeMode mode(*this, true, mp, false);
    with_bindings(tscope, values, [&] {
      define_proc(mp, /*for_codegen=*/false);
      return 0;
    });
    ms->type = mp->type;
    auto* id = ast_.make<Ident>(loc, mp->name);
    id->sym = ms;
    auto* call = ast_.make<Call>(loc, id);
    for (Expr* a : args) call->args.push_back(Arg{"", loc, a});
    Expr* e = call;
    check(e, nullptr);
    ConstValue v = interp_run(e, loc, true);
    ModifyResult r;
    const auto& es = *v.elems;
    r.ok = es.at(0).b;
    r.message = es.at(1).s;
    for (size_t i = 0; i < vars.size(); ++i) {
      const ConstValue& t = es.at(2 + i);
      if (t.kind != ConstValue::TypeV) fail(ml, "#modify of '", owner, "' set '", vars[i], "' to null; it must be a type");
      r.types.push_back(t.t);
    }
    return r;
  }

  // Applies the #modify block of `tmpl` (if any) to the inferred bindings:
  // fails if it rejects them, and updates the type variables it changed.
  void run_modify(Symbol* tmpl, Bindings& b, SourceLoc loc) {
    if (!tmpl->proc->modify) return;
    run_modify_block(tmpl->proc, tmpl->proc->name, tmpl->proc->modify, tmpl->scope, b, loc);
  }

  void run_modify_block(const Node* owner, const std::string& name, Block* modify, Scope* tscope, Bindings& b,
                        SourceLoc loc) {
    auto key = std::make_pair(owner, binding_key(b));
    auto it = modify_results_.find(key);
    if (it == modify_results_.end()) {
      ModifyResult r = with_note("in #modify of '" + name + "' with " + bindings_desc(b), [&] {
        return eval_modify(name, modify, tscope, b, loc);
      });
      it = modify_results_.emplace(key, std::move(r)).first;
    }
    const ModifyResult& r = it->second;
    if (!r.ok)
      fail(loc, "#modify of '", name, "' rejected ", bindings_desc(b), r.message.empty() ? "" : ": ", r.message);
    size_t k = 0;
    for (auto& x : b)
      if (!x.is_value && !x.runtime) x.type = r.types[k++];
  }

  // ------------------------------------------------------------------ calls

  // A `Code` parameter takes the expression written as code, as in Jai:
  // `check(x > 0)` passes `#code x > 0` when check's parameter is a Code.
  // (For a callee that is one procedure or macro, not an overload set; an
  // argument that is already Code (#code, #run, a Code name) is left alone.)
  void wrap_code_arguments(Call* c) {
    if (c->callee->kind != NK::Ident || c->args.empty()) return;
    auto* id = static_cast<Ident*>(c->callee);
    if (id->backtick) return;
    Found f = find(id->name, id->loc);
    Symbol* s = f.sym;
    if (!s || f.via || s->overloads.size() > 1 || !s->decl || !is_proc_decl(s->decl, s->decl_index)) return;
    auto* p = static_cast<ProcLit*>(s->decl->values[s->decl_index]);
    auto is_code_param = [&](Decl* pd) {
      return pd->type_expr && pd->type_expr->kind == NK::Ident && static_cast<Ident*>(pd->type_expr)->name == "Code";
    };
    auto already_code = [&](Expr* a) {
      if (a->kind == NK::CodeLit || a->kind == NK::Directive) return true;
      if (a->kind == NK::Ident) {
        Found g = find(static_cast<Ident*>(a)->name, a->loc);
        if (g.sym && (g.sym->kind == SymKind::Const || g.sym->kind == SymKind::Var)) {
          if (g.sym->state != Symbol::State::Resolved) return false;
          return g.sym->type == T.code_t;
        }
      }
      return false;
    };
    size_t pos = 0;
    for (Arg& a : c->args) {
      Decl* pd = nullptr;
      if (!a.name.empty()) {
        for (Decl* d : p->params)
          if (!d->names.empty() && d->names[0].name == a.name) pd = d;
      } else if (pos < p->params.size() && !p->params[pos]->is_vararg) {
        pd = p->params[pos++];
      }
      if (!pd || !is_code_param(pd) || already_code(a.value)) continue;
      auto* cl = ast_.make<CodeLit>(a.value->loc);
      cl->code_expr = a.value;
      a.value = cl;
    }
  }

  Type* check_call(Call* c, Type* hint) {
    wrap_code_arguments(c);
    Symbol* qualified = nullptr;  // Module.proc(...)
    bool from_module = false;     // qualified by a module: only its exported overloads
    Symbol* qualified_set = nullptr;
    if (c->callee->kind == NK::Member && static_cast<Member*>(c->callee)->base) {
      auto* m = static_cast<Member*>(c->callee);
      if (Scope* ms = module_of(m->base)) {
        auto it = ms->syms.find(m->name);
        Symbol* es = it == ms->syms.end() ? nullptr : exported_sym(it->second);
        if (es) {
          qualified = es;
          from_module = true;
          qualified_set = it->second;  // the head of its overload set
          c->callee = ast_.make<Ident>(m->loc, m->name);
        } else if (Found u = find_using(ms, m->name, /*exported_only=*/true, m->loc); u.via) {
          auto* base = ast_.make<Ident>(m->loc, u.via->name);
          base->sym = u.via;
          m->base = base;
        } else {
          qualified = module_member(ms, m);  // reports the error
        }
      } else if (Symbol* cs = member_constant(m)) {  // S.make(...): a procedure (or struct) constant of S
        qualified = cs;
        c->callee = ast_.make<Ident>(m->loc, m->name);
      }
    }
    // (A backtick callee is looked up in the macro caller's scope, below.)
    if (c->callee->kind == NK::Ident && !static_cast<Ident*>(c->callee)->sym &&
        !static_cast<Ident*>(c->callee)->backtick) {
      auto* id = static_cast<Ident*>(c->callee);
      Symbol* s = qualified ? qualified : find(id->name, id->loc).sym;
      if (s && is_bake_decl(s)) resolve(s);
      if (s && is_poly_struct_decl(s)) {  // Vector(float, 3): an instance of a polymorphic struct
        resolve(s);
        c->cv = ConstValue::of_type(instantiate_struct(s, c->args, c->loc));
        return T.type_t;
      }
      if (s && s->kind == SymKind::Builtin) {
        id->sym = s;
        c->builtin = s->builtin;
        return check_builtin(c, hint);
      }
      if (s && is_proc_decl(s->decl, s->decl_index)) {
        std::vector<Symbol*> cands;
        Builtin fallback = Builtin::None;
        proc_distance_.clear();
        if (qualified) {
          Symbol* set = from_module ? qualified_set : s;
          cands = set->overloads.empty() ? std::vector<Symbol*>{set} : set->overloads;
          if (from_module) std::erase_if(cands, [](Symbol* o) { return !exported(o); });
        } else {
          gather_procs(id->name, cands, fallback);
        }
        bool any_poly = false;
        for (Symbol* o : cands) any_poly |= is_poly_proc_decl(o);
        if (cands.size() > 1 || fallback != Builtin::None || any_poly) {
          Type* saved_hint = result_hint_;
          result_hint_ = hint;  // for `-> $R`
          Symbol* pick = nullptr;
          try {
            NoRecover no_recover(*this);  // (errors here are this try's, not a recovery point's)
            pick = pick_overload(c, cands, id->name, fallback != Builtin::None);
          } catch (...) {
            result_hint_ = saved_hint;
            throw;
          }
          result_hint_ = saved_hint;
          if (!pick) {
            c->builtin = fallback;
            return check_builtin(c, hint);
          }
          id->sym = pick;
          id->type = pick->type;
          // A polymorphic instance: its compile-time arguments are baked in.
          auto inst = poly_instances_.find(pick->proc);
          if (inst != poly_instances_.end())
            c->args = runtime_args(c->args, inst->second.tmpl->proc, inst->second.baked, c->loc);
        } else if (qualified) {
          id->sym = s;
        }
      } else if (qualified) {
        id->sym = s;
      }
    }
    if (c->callee->kind == NK::Ident) {  // a call of an #expand macro is expanded in place
      auto* id = static_cast<Ident*>(c->callee);
      Symbol* s = id->sym;
      if (!s && !id->backtick) s = find(id->name, id->loc).sym;
      if (s && (s->kind == SymKind::Proc || is_proc_decl(s->decl, s->decl_index))) {
        resolve(s);
        if (s->kind == SymKind::Proc && s->proc && s->proc->is_macro) {
          id->sym = s;
          id->type = s->type;
          note_call(c, s->proc);
          c->expansion = expand_macro(c, s, hint);
          return c->expansion->type;
        }
      }
    }
    Type* ct = check_value(c->callee, nullptr);
    if (c->callee->is_const() && c->callee->cv.kind == ConstValue::TypeV)
      fail(c->loc, "cannot call a type; use cast(", type_name(c->callee->cv.t), ") to convert");
    if (!ct->is_proc()) fail(c->loc, "cannot call a value of type ", type_name(ct));
    ProcLit* lit = nullptr;
    if (c->callee->kind == NK::Ident && static_cast<Ident*>(c->callee)->sym->kind == SymKind::Proc)
      lit = static_cast<Ident*>(c->callee)->sym->proc;
    c->proc_type = ct;
    if (lit) note_call(c, lit);
    if (!ct->c_call && !(lit && lit->no_context))
      require_context(c->loc, lit ? "calling " + proc_desc(lit) : std::string("calling a procedure value"));
    bind_args(c, ct, lit);
    if (ct->returns.empty()) return T.void_t;
    if (ct->returns.size() == 1) return ct->returns[0];
    return T.tuple(ct->returns);
  }

  void warn(SourceLoc loc, std::string message) {
    for (auto& w : prog_.warnings)
      if (w.loc.file == loc.file && w.loc.line == loc.line && w.loc.col == loc.col && w.message == message) return;
    prog_.warnings.push_back({loc, std::move(message)});
  }

  // Checks a call of procedure `p` (once its overload is picked): #deprecated.
  void note_call(Call* c, ProcLit* p) {
    if (p->deprecated)
      warn(c->loc, cat("'", p->name, "' is deprecated", p->deprecated_note.empty() ? "" : ": ", p->deprecated_note));
  }

  // An expression statement: the result of a #must procedure cannot be dropped.
  void check_must_use(Expr* e) {
    if (e->kind != NK::Call) return;
    auto* c = static_cast<Call*>(e);
    ProcLit* p = nullptr;
    if (c->expansion) p = static_cast<MacroExpansion*>(c->expansion)->macro;
    else if (c->callee->kind == NK::Ident && static_cast<Ident*>(c->callee)->sym &&
             static_cast<Ident*>(c->callee)->sym->kind == SymKind::Proc)
      p = static_cast<Ident*>(c->callee)->sym->proc;
    if (p && p->must)
      fail(c->loc, "the result of '", p->name, "' must be used (it is marked #must)");
  }

  // ---- overload resolution

  // Arguments whose type comes from the parameter they are passed to.
  bool needs_hint(const Expr* e) {
    switch (e->kind) {
      case NK::Ident: {  // a polymorphic procedure passed as a value
        auto* id = static_cast<const Ident*>(e);
        if (id->sym || id->backtick || id->poly) return id->sym && id->sym->kind == SymKind::PolyProc;
        Symbol* s = find(id->name, id->loc).sym;
        if (s && is_bake_decl(s)) resolve(s);
        return s && is_poly_proc_decl(s) && s->overloads.size() <= 1;
      }
      case NK::ProcLit:  // a short lambda with untyped parameters
        for (const Decl* d : static_cast<const ProcLit*>(e)->params)
          if (!d->type_expr && d->values.empty()) return true;
        return false;
      case NK::StructLit: return static_cast<const StructLit*>(e)->type_expr == nullptr;
      case NK::ArrayLit: return static_cast<const ArrayLit*>(e)->elem_type_expr == nullptr;
      case NK::Member: return static_cast<const Member*>(e)->base == nullptr;
      case NK::AutoCast: return true;
      default: return false;
    }
  }

  // The cost of passing `e` as a parameter of type `p`, or -1 if it cannot be.
  int arg_cost(Expr* e, Type* p) {
    if (!e->type) {  // not checked yet: depends on the parameter type
      switch (e->kind) {
        case NK::StructLit: return p->kind == TypeKind::Struct ? 1 : -1;
        case NK::ArrayLit: return p->kind == TypeKind::Array ? 1 : -1;
        case NK::ProcLit:
          return p->is_proc() && p->params.size() == static_cast<ProcLit*>(e)->params.size() ? 1 : -1;
        case NK::Ident: {  // a polymorphic procedure: one with as many parameters
          Symbol* s = find(static_cast<Ident*>(e)->name, e->loc).sym;
          return p->is_proc() && s && s->proc && s->proc->params.size() == p->params.size() ? 1 : -1;
        }
        case NK::Member:
          if (!p->is_enum()) return -1;
          for (auto& m : p->members)
            if (m.name == static_cast<Member*>(e)->name) return 1;
          return -1;
        default: return 3;  // xx
      }
    }
    Type* a = e->type;
    if (a == p) return 0;
    switch (a->kind) {
      case TypeKind::UntypedInt:
        if (p->kind == TypeKind::Int) return int_fits(e->cv.i, p) ? 1 : -1;
        if (p->kind == TypeKind::Float) return 2;
        if (p->is_enum() && p->is_flags) return 2;
        return p->kind == TypeKind::Any ? 4 : -1;
      case TypeKind::UntypedFloat:
        if (p->kind == TypeKind::Float) return 1;
        return p->kind == TypeKind::Any ? 4 : -1;
      case TypeKind::Null:
        return p->is_pointer() || p->is_proc() ? 1 : -1;
      default:
        if (a->isa && a->distinct_of == p) return 1;  // an isa type to its own base: the nearest conversion
        if (implicit_ok(a, p)) return p->kind == TypeKind::Any ? 4 : 2;
        return -1;
    }
  }

  // Total cost of calling procedure `lit` (type pt) with c's arguments, or -1.
  int call_cost(Call* c, Type* pt, ProcLit* lit) {
    size_t n = pt->params.size();
    int va = pt->vararg;
    size_t fixed = va >= 0 ? (size_t)va : n;
    std::vector<Expr*> out(n, nullptr);
    int cost = 0;
    bool spread = false;
    size_t pos = 0;
    for (auto& a : c->args) {
      if (!a.name.empty()) {
        size_t idx = n;
        for (size_t i = 0; i < n; ++i)
          if (lit->params[i]->names[0].name == a.name) idx = i;
        if (idx == n || out[idx] || (int)idx == va) return -1;
        out[idx] = a.value;
      } else if (a.spread) {
        if (va < 0 || pos < fixed || spread) return -1;
        spread = true;
        int k = arg_cost(a.value, pt->params[va]);
        if (k < 0) return -1;
        cost += k + 1;
      } else if (pos < fixed) {
        out[pos++] = a.value;
      } else if (va >= 0) {
        if (spread) return -1;
        int k = arg_cost(a.value, pt->params[va]->elem);
        if (k < 0) return -1;
        cost += k + 1;  // prefer a fixed-arity overload
      } else {
        return -1;
      }
    }
    for (size_t i = 0; i < n; ++i) {
      if ((int)i == va) continue;
      if (!out[i]) {
        if (lit->params[i]->values.empty()) return -1;
        continue;
      }
      int k = arg_cost(out[i], pt->params[i]);
      if (k < 0) return -1;
      cost += k;
    }
    return cost;
  }

  // Chooses the overload of `name` that fits c's arguments best. Returns null
  // when none fits and `builtin_fallback` is set. A polymorphic candidate is
  // instantiated for the arguments; the instance is returned when it wins.
  Symbol* pick_overload(Call* c, const std::vector<Symbol*>& cands, const std::string& name, bool builtin_fallback) {
    for (auto& a : c->args)
      if (!needs_hint(a.value)) check_rv(a.value, nullptr);
    Symbol* best = nullptr;
    int best_cost = -1;
    std::vector<Symbol*> tied;
    std::unordered_map<Symbol*, Symbol*> instance;  // polymorphic candidate -> its instance for this call
    std::unordered_map<Symbol*, std::string> why;   // polymorphic candidate -> why it does not fit
    for (Symbol* s : cands) {
      resolve(s);
      int k = -1;
      if (s->kind == SymKind::PolyProc) {
        if (cands.size() == 1 && !builtin_fallback) {
          instance[s] = poly_for_call(c, s, k);  // the only candidate: report exactly why it does not fit
        } else {
          Context ctx = save();
          try {
            NoRecover no_recover(*this);  // (errors here are this try's, not a recovery point's)
            instance[s] = poly_for_call(c, s, k);
          } catch (const CompileError& e) {
            restore(ctx);
            why[s] = e.what();
            continue;
          }
        }
      } else if (s->kind == SymKind::Proc) {
        k = call_cost(c, s->type, s->proc);
      } else {
        continue;
      }
      if (k < 0) continue;
      if (!best || k < best_cost) {
        best = s;
        best_cost = k;
        tied = {s};
      } else if (k == best_cost) {
        tied.push_back(s);
      }
    }
    if (tied.size() > 1) {  // an equally good non-polymorphic procedure wins over a polymorphic one
      std::vector<Symbol*> plain;
      for (Symbol* s : tied)
        if (s->kind == SymKind::Proc) plain.push_back(s);
      if (!plain.empty()) {
        tied = plain;
        best = plain[0];
      }
    }
    if (tied.size() > 1 && !proc_distance_.empty()) {
      int nearest = INT32_MAX;
      for (Symbol* s : tied) nearest = std::min(nearest, proc_distance_.count(s) ? proc_distance_[s] : INT32_MAX);
      std::vector<Symbol*> near;
      for (Symbol* s : tied)
        if (proc_distance_.count(s) && proc_distance_[s] == nearest) near.push_back(s);
      if (!near.empty()) {
        tied = near;
        best = near[0];
      }
    }
    if (tied.size() > 1) {
      std::string where;
      for (Symbol* s : tied) where += "\n    " + sm_.describe(s->loc) + ": " + candidate_str(s, instance);
      fail(c->loc, "ambiguous call to overloaded procedure '", name, "'; these fit equally well:", where);
    }
    if (!best && !builtin_fallback) {
      std::string args, where;
      for (auto& a : c->args) {
        if (!args.empty()) args += ", ";
        args += a.value->type ? type_name(a.value->type) : std::string("?");
      }
      for (Symbol* s : cands) {
        where += "\n    " + sm_.describe(s->loc) + ": " + candidate_str(s, instance);
        if (why.count(s)) where += " (" + first_line(why[s]) + ")";
      }
      fail(c->loc, "no overload of '", name, "' accepts (", args, "); candidates:", where);
    }
    if (best && best->kind == SymKind::PolyProc) {
      best = instance.at(best);
      use_instance(best, c->loc);
    }
    return best;
  }

  static std::string first_line(const std::string& s) { return s.substr(0, s.find('\n')); }

  std::string candidate_str(Symbol* s, const std::unordered_map<Symbol*, Symbol*>& instance) {
    if (s->kind != SymKind::PolyProc) return type_name(s->type);
    std::string str = "polymorphic " + proc_pattern_str(s->proc);
    auto it = instance.find(s);
    if (it != instance.end()) str += " as " + type_name(it->second->type);
    return str;
  }

  // ---- operator overloading

  // Types whose operators may be overloaded (distinct types too: `operator +` on Handle).
  static bool overloadable(Type* t) {
    return t->kind == TypeKind::Struct || t->kind == TypeKind::Array || t->distinct_of;
  }

  // A call of `operator<op>` with `args` (checked, except hint-dependent ones),
  // or null if no `operator<op>` is declared or none fits. A first parameter
  // `*T` accepts an lvalue of type T (its address is passed).
  Expr* operator_call(const std::string& op, std::vector<Expr*> args, SourceLoc loc) {
    std::string name = "operator" + op;
    // The operators of every enclosing scope and imported module (e.g. the
    // program's own and Math's vector operators).
    std::vector<Symbol*> cands;
    Builtin no_builtin = Builtin::None;
    gather_procs(name, cands, no_builtin);
    if (cands.empty()) return nullptr;
    for (Expr*& a : args)
      if (!needs_hint(a)) check_rv(a, nullptr);
    struct Choice { Symbol* sym; bool swap; bool addr; int cost; bool poly; };
    std::vector<Choice> best;
    auto consider = [&](const Choice& ch) {
      if (best.empty() || ch.cost < best[0].cost) best = {ch};
      else if (ch.cost == best[0].cost) best.push_back(ch);
    };
    for (Symbol* s : cands) {
      resolve(s);
      if (s->kind == SymKind::PolyProc) {
        ProcLit* p = s->proc;
        bool baked = false;
        for (Decl* d : p->params) baked |= d->is_baked || d->auto_bake;
        if (p->variadic || baked || p->params.size() != args.size()) continue;
        for (int swap = 0; swap < (p->symmetric && args.size() == 2 ? 2 : 1); ++swap) {
          ArgMap m;
          m.params = args;
          if (swap) std::swap(m.params[0], m.params[1]);
          // A first parameter `*Pattern` accepts an lvalue (its address is passed).
          bool addr = false;
          Expr* first = m.params[0];
          if (p->params[0]->type_expr && p->params[0]->type_expr->kind == NK::PtrType && first->type &&
              !first->type->is_pointer() && first->type->kind != TypeKind::Null && is_lvalue(first)) {
            Expr* u = ast_.make<Unary>(first->loc, UnOp::AddrOf, first);
            check(u, nullptr);
            m.params[0] = u;
            addr = true;
          }
          Context ctx = save();
          try {
            NoRecover no_recover(*this);  // (errors here are this try's, not a recovery point's)
            Symbol* inst = instantiate_proc(s, infer_poly(s, m, loc), loc);
            int cost = 0;
            for (size_t i = 0; i < m.params.size() && cost >= 0; ++i) {
              int k = arg_cost(m.params[i], inst->type->params[i]);
              cost = k < 0 ? -1 : cost + k;
            }
            if (cost >= 0) consider({inst, swap != 0, addr, cost, true});
          } catch (const CompileError&) {
            restore(ctx);
          }
        }
        continue;
      }
      if (s->kind != SymKind::Proc || s->type->variadic || s->type->params.size() != args.size()) continue;
      for (int swap = 0; swap < (s->proc->symmetric && args.size() == 2 ? 2 : 1); ++swap) {
        std::vector<Expr*> order = args;
        if (swap) std::swap(order[0], order[1]);
        bool addr = false;
        int cost = 0;
        for (size_t i = 0; i < order.size() && cost >= 0; ++i) {
          Type* p = s->type->params[i];
          int k = arg_cost(order[i], p);
          if (k < 0 && i == 0 && p->is_pointer() && order[0]->type && p->elem == order[0]->type &&
              is_lvalue(order[0])) {
            k = 0;
            addr = true;
          }
          cost = k < 0 ? -1 : cost + k;
        }
        if (cost < 0) continue;
        consider({s, swap != 0, addr, cost, false});
      }
    }
    if (best.empty()) return nullptr;
    if (best.size() > 1) {  // an equally good non-polymorphic operator wins over a polymorphic one
      std::vector<Choice> plain;
      for (auto& ch : best)
        if (!ch.poly) plain.push_back(ch);
      if (!plain.empty()) best = plain;
    }
    if (best.size() > 1) fail(loc, "ambiguous use of overloaded '", name, "'");
    Choice ch = best[0];
    if (ch.poly) use_instance(ch.sym, loc);
    if (ch.swap) std::swap(args[0], args[1]);
    if (ch.addr) {
      auto* u = ast_.make<Unary>(args[0]->loc, UnOp::AddrOf, args[0]);
      args[0] = u;
    }
    auto* id = ast_.make<Ident>(loc, name);
    id->sym = ch.sym;
    auto* c = ast_.make<Call>(loc, id);
    for (Expr* a : args) c->args.push_back(Arg{"", loc, a});
    Expr* e = c;
    check(e, nullptr);
    return e;
  }

  // `..array` as argument `a`: only for the variadic parameter, and as its only argument.
  void check_spread(const Arg& a, size_t pos, size_t fixed, bool variadic, size_t n_extra) {
    if (!variadic) fail(a.value->loc, "'..' passes an array to a variadic parameter, but this procedure has none");
    if (pos < fixed) fail(a.value->loc, "'..' passes an array to the variadic parameter; arguments for the ",
                          fixed - pos, " parameter", fixed - pos == 1 ? "" : "s", " before it are missing");
    if (n_extra > 0) fail_after_spread(a.value);
  }
  // Another argument for the variadic parameter next to a `..array`.
  [[noreturn]] void fail_after_spread(Expr* e) {
    fail(e->loc, "an array passed with '..' must be the only argument of the variadic parameter");
  }

  void check_spread_value(Expr*& e, Type* view) {
    Type* t = check_value(e, nullptr);
    if (t->kind != TypeKind::Array)
      fail(e->loc, "'..' needs an array, not ", type_name(t));
    if (t->elem != view->elem)
      fail(e->loc, "'..' passes ", type_name(t), " to a variadic parameter of type ..", type_name(view->elem));
    coerce(e, view);
  }

  // Built-ins take no `..array` (print and sprint check theirs themselves).
  static void reject_spread(Call* c, const char* name) {
    for (auto& a : c->args)
      if (a.spread) fail(a.value->loc, "'", name, "' has no variadic parameter to pass '..' to");
  }

  // An argument for C varargs, promoted as C does: small integers and bools to
  // int (s32), float32 to float64; an integer literal is an int (s32) if it
  // fits, as in C. Only scalars can be passed.
  void c_vararg(Expr*& v) {
    Type* t = check_rv(v, nullptr);
    if (t->kind == TypeKind::UntypedInt && v->is_const() && v->cv.i >= INT32_MIN && v->cv.i <= INT32_MAX) {
      coerce(v, T.s32);
      t = T.s32;
    } else if (t->kind == TypeKind::UntypedFloat) {
      coerce(v, T.f64);
      t = T.f64;
    } else {
      default_untyped(v);
      t = v->type;
    }
    Type* to = t;
    Type* u = const_cast<Type*>(t->underlying());
    if (u->kind == TypeKind::Enum) u = u->elem ? u->elem : T.s64;
    switch (u->kind) {
      case TypeKind::Bool: to = T.s32; break;
      case TypeKind::Int: if (u->bits < 32) to = T.s32; else to = u; break;
      case TypeKind::Float: to = T.f64; break;
      case TypeKind::Pointer: case TypeKind::Proc: case TypeKind::Null: break;
      default:
        fail(v->loc, "cannot pass ", type_name(t), " as a C variadic argument (only integers, floats, bools, enums and "
             "pointers", t == T.string_t ? "; for a string pass to_c_string(s) or s.data" : "", ")");
    }
    if (u->kind == TypeKind::Null) to = T.void_ptr;
    if (to != t) v = ast_.make<ImplicitConv>(v->loc, v, to);
  }

  void bind_args(Call* c, Type* pt, ProcLit* lit) {
    size_t n = pt->params.size();
    int va = pt->vararg;
    size_t fixed = va >= 0 ? (size_t)va : n;
    std::vector<Expr*> out(n, nullptr);
    std::vector<Expr*> var_args;
    Expr* spread = nullptr;
    size_t pos = 0;
    bool named_seen = false;
    for (auto& a : c->args) {
      if (!a.name.empty()) {
        named_seen = true;
        if (!lit) fail(a.name_loc, "named arguments need a direct call to a named procedure");
        size_t idx = n;
        for (size_t i = 0; i < n; ++i)
          if (lit->params[i]->names[0].name == a.name) idx = i;
        if (idx == n) fail(a.name_loc, "procedure '", lit->name, "' has no parameter named '", a.name, "'");
        if (out[idx]) fail(a.name_loc, "parameter '", a.name, "' is given twice");
        if ((int)idx == va) fail(a.name_loc, "cannot pass a variadic parameter by name");
        out[idx] = a.value;
        continue;
      }
      if (named_seen) fail(a.value->loc, "positional arguments must come before named ones");
      if (a.spread) {
        check_spread(a, pos, fixed, va >= 0, var_args.size());
        spread = a.value;
        continue;
      }
      if (pos < fixed) {
        out[pos++] = a.value;
      } else if (va >= 0) {
        if (spread) fail_after_spread(a.value);
        var_args.push_back(a.value);
      } else {
        fail(a.value->loc, "too many arguments: expected ", n);
      }
    }
    for (size_t i = 0; i < n; ++i) {
      if ((int)i == va) continue;
      if (out[i]) {
        check_value(out[i], pt->params[i]);
        continue;
      }
      if (lit && !lit->params[i]->values.empty()) {
        Expr* dv = lit->params[i]->values[0];  // default value (already checked)
        out[i] = is_caller_location(dv) ? caller_location_at(c->loc) : is_caller_code(dv) ? caller_code_of(c) : dv;
        continue;
      }
      std::string pname = lit ? "'" + lit->params[i]->names[0].name + "'" : std::to_string(i + 1);
      if (!lit && va >= 0 && (int)i > va)
        fail(c->loc, "missing argument for parameter ", pname, ": it follows the variadic parameter, so it can only "
             "be passed by name, which a call through a procedure value cannot do");
      fail(c->loc, "missing argument for parameter ", pname);
    }
    if (va >= 0 && pt->c_call) {  // C varargs: each argument separately, with C's default promotions
      if (spread) fail(spread->loc, "cannot pass '..' an array as C variadic arguments; pass the values one by one");
      for (Expr*& v : var_args) c_vararg(v);
      c->c_varargs = std::move(var_args);
    } else if (spread) {
      check_spread_value(spread, pt->params[va]);
      out[va] = spread;
    } else if (va >= 0) {
      Type* elem = pt->params[va]->elem;
      auto* pack = ast_.make<ArrayLit>(c->loc, nullptr);
      for (Expr* v : var_args) {
        check_value(v, elem);
        pack->elems.push_back(v);
      }
      pack->type = T.array_of(elem, ArrayKind::Fixed, (int64_t)var_args.size());
      complete_type(pack->type, c->loc);
      out[va] = ast_.make<ImplicitConv>(c->loc, pack, pt->params[va]);
    }
    c->resolved_args = std::move(out);
  }

  // Positional-only argument helper for built-ins.
  std::vector<Expr*>& positional(Call* c, size_t min, size_t max, const char* name) {
    reject_spread(c, name);
    for (auto& a : c->args)
      if (!a.name.empty()) fail(a.name_loc, "'", name, "' does not take named arguments");
    if (c->args.size() < min || c->args.size() > max) {
      if (min == max) fail(c->loc, "'", name, "' takes ", min, " argument", min == 1 ? "" : "s");
      fail(c->loc, "'", name, "' takes ", min, " to ", max, " arguments");
    }
    c->resolved_args.clear();
    for (auto& a : c->args) c->resolved_args.push_back(a.value);
    return c->resolved_args;
  }

  // Arguments of a built-in with parameters `names`: positional ones first,
  // then by name. The first `required` must be given; others may be null.
  std::vector<Expr*> builtin_args(Call* c, std::initializer_list<const char*> names, size_t required,
                                  const char* what) {
    reject_spread(c, what);
    std::vector<const char*> ns(names);
    std::vector<Expr*> out(ns.size(), nullptr);
    size_t pos = 0;
    bool named_seen = false;
    for (auto& a : c->args) {
      if (a.name.empty()) {
        if (named_seen) fail(a.value->loc, "positional arguments must come before named ones");
        if (pos >= ns.size()) fail(a.value->loc, "too many arguments for '", what, "'");
        out[pos++] = a.value;
        continue;
      }
      named_seen = true;
      size_t i = 0;
      while (i < ns.size() && a.name != ns[i]) ++i;
      if (i == ns.size()) fail(a.name_loc, "'", what, "' has no parameter named '", a.name, "'");
      if (out[i]) fail(a.name_loc, "parameter '", a.name, "' is given twice");
      out[i] = a.value;
    }
    for (size_t i = 0; i < required; ++i)
      if (!out[i]) fail(c->loc, "'", what, "' is missing its '", ns[i], "' argument");
    return out;
  }

  // `initialized = b` of New / NewArray (a constant).
  void set_initialized_arg(Call* c, Expr* e) {
    if (!e) return;
    check_value(e, T.bool_t);
    if (!e->is_const()) fail(e->loc, "'initialized' must be a compile-time constant");
    c->no_init = !e->cv.b;
  }

  int count_format_specs(const std::string& fmt) {
    int n = 0;
    for (size_t i = 0; i < fmt.size(); ++i) {
      if (fmt[i] != '%') continue;
      if (i + 1 < fmt.size() && fmt[i + 1] == '%') {
        ++i;
        continue;
      }
      ++n;
    }
    return n;
  }

  Type* check_numeric_args(Call* c, std::vector<Expr*>& args, bool float_only, const char* name) {
    std::vector<Type*> ts;
    for (Expr*& a : args) ts.push_back(check_rv(a, nullptr));
    Type* t = nullptr;
    for (Type* x : ts)
      if (!x->is_untyped()) {
        if (!t || implicit_ok(t, x)) t = x;
      }
    if (!t) {
      bool any_float = false;
      for (Type* x : ts) any_float |= x->is_float();
      t = (any_float || float_only) ? T.f32 : T.s64;
    }
    if (float_only && t->kind != TypeKind::Float) fail(c->loc, "'", name, "' needs float arguments, not ", type_name(t));
    if (!t->is_numeric()) fail(c->loc, "'", name, "' needs numeric arguments, not ", type_name(t));
    for (Expr*& a : args) coerce(a, t);
    return t;
  }

  static std::string callee_name(Call* c) {
    return c->callee->kind == NK::Ident ? static_cast<Ident*>(c->callee)->name : std::string("sprint");
  }

  Type* check_builtin(Call* c, Type* hint) {
    switch (c->builtin) {
      case Builtin::SizeOf: {
        auto& a = positional(c, 1, 1, "size_of");
        Type* t = resolve_type(a[0]);
        complete_type(t, c->loc);
        c->type_arg = t;
        c->cv = ConstValue::of_int(t->size);
        return T.untyped_int;
      }
      case Builtin::TypeInfo: {  // type_info(T): T's Type_Info, as the Type_Info_* struct for its kind
        auto& a = positional(c, 1, 1, "type_info");
        Type* t = resolve_type(a[0]);
        if (t->is_untyped()) fail(a[0]->loc, "type_info needs a type, not an untyped constant");
        complete_type(t, c->loc);
        c->type_arg = t;
        return T.pointer_to(type_info_struct_for(t));
      }
      case Builtin::IsConstant: {  // is_constant(x): whether x is a compile-time constant (never evaluated)
        auto& a = positional(c, 1, 1, "is_constant");
        check_value(a[0], nullptr);
        bool k = a[0]->is_const();
        if (!k && a[0]->kind == NK::Ident) k = constant_macro_params_.count(static_cast<Ident*>(a[0])->sym) > 0;
        c->cv = ConstValue::of_bool(k);
        return T.bool_t;
      }
      case Builtin::InitializerOf: {  // a procedure that sets *p to T's default value, or null if that is zero
        auto& a = positional(c, 1, 1, "initializer_of");
        Type* t = resolve_type(a[0]);
        if (t->is_untyped()) fail(a[0]->loc, "initializer_of needs a type, not an untyped constant");
        complete_type(t, c->loc);
        c->type_arg = t;
        Type* pt = T.proc({T.pointer_to(t)}, {}, false, -1);
        c->resolved_args.clear();
        if (!type_has_default(t)) {
          c->cv = ConstValue::null();
          return pt;
        }
        c->resolved_args.push_back(initializer_proc(t));
        return pt;
      }
      case Builtin::TypeOf: {
        auto& a = positional(c, 1, 1, "type_of");
        Type* t = described_proc_type(a[0]);  // an overloaded or polymorphic procedure's name
        if (!t) t = check_value(a[0], nullptr);
        c->type_arg = t;
        c->cv = ConstValue::of_type(t);
        return T.type_t;
      }
      case Builtin::Print:
      case Builtin::Sprint: {
        const char* name = c->builtin == Builtin::Print ? "print" : "sprint";
        Expr* to_stderr = nullptr;
        std::vector<Expr*> args;
        Expr* spread = nullptr;
        for (auto& a : c->args) {
          if (a.spread) {
            if (args.size() != 1 || spread)
              fail(a.value->loc, "'", name, "' takes '..' only right after the format string, as its only argument");
            spread = a.value;
            continue;
          }
          if (spread && a.name.empty())
            fail(a.value->loc, "an array passed with '..' must be the only argument after the format string");
          if (!a.name.empty()) {
            if (a.name == "to_standard_error" && c->builtin == Builtin::Print) {
              to_stderr = a.value;
              continue;
            }
            fail(a.name_loc, "'", name, "' has no parameter named '", a.name, "'");
          }
          args.push_back(a.value);
        }
        if (args.empty()) fail(c->loc, "'", name, "' needs a format string");
        check_value(args[0], T.string_t);
        if (spread) {
          check_spread_value(spread, T.array_of(T.any_t, ArrayKind::View));
          c->spread_args = true;
          args.push_back(spread);
        } else if (args[0]->is_const()) {
          int specs = count_format_specs(args[0]->cv.s);
          if (specs != (int)args.size() - 1)
            fail(c->loc, "format string has ", specs, " '%' placeholder", specs == 1 ? "" : "s", " but ",
                 args.size() - 1, " argument", args.size() == 2 ? " was" : "s were", " given");
        }
        for (size_t i = spread ? args.size() : 1; i < args.size(); ++i) {
          check_rv(args[i], nullptr);
          if (args[i]->type->kind == TypeKind::Proc && args[i]->kind == NK::Ident) {
            // fine: printed as an address
          }
          complete_type(args[i]->type, args[i]->loc);
          coerce(args[i], T.any_t);
        }
        if (to_stderr) check_value(to_stderr, T.bool_t);
        c->resolved_args = args;
        c->resolved_args.push_back(to_stderr);  // may be null
        if (c->builtin == Builtin::Print) return T.s64;
        require_context(c->loc, cat("'", callee_name(c), "'"));
        if (callee_name(c) == "tprint") {  // sprint with temporary_allocator
          auto* ta = ast_.make<Ident>(c->loc, "temporary_allocator");
          ta->sym = preload_sym("temporary_allocator");
          Expr* e = ta;
          set_allocator_arg(c, e);
        }
        return T.string_t;
      }
      case Builtin::WriteString: {
        Expr* to_stderr = nullptr;
        std::vector<Expr*> args;
        for (auto& a : c->args) {
          if (!a.name.empty()) {
            if (a.name != "to_standard_error") fail(a.name_loc, "unknown parameter '", a.name, "'");
            to_stderr = a.value;
          } else {
            args.push_back(a.value);
          }
        }
        if (args.empty() || args.size() > 2) fail(c->loc, "'write_string' takes a string");
        if (args.size() == 2) to_stderr = args[1];
        check_value(args[0], T.string_t);
        if (to_stderr) check_value(to_stderr, T.bool_t);
        c->resolved_args = {args[0], to_stderr};
        return T.void_t;
      }
      case Builtin::Alloc: {
        auto args = builtin_args(c, {"size", "allocator"}, 1, "alloc");
        require_context(c->loc, "'alloc'");
        c->resolved_args = {args[0]};
        check_value(c->resolved_args[0], T.s64);
        set_allocator_arg(c, args[1]);
        return T.void_ptr;
      }
      case Builtin::Free: {
        auto args = builtin_args(c, {"memory", "allocator"}, 1, "free");
        require_context(c->loc, "'free'");
        c->resolved_args = {args[0]};
        set_allocator_arg(c, args[1]);
        auto& a = c->resolved_args;
        Type* t = check_value(a[0], nullptr);
        if (t->is_pointer()) coerce(a[0], T.void_ptr);
        else if (t->is_view() || t->kind == TypeKind::String) {
          // free(array_view) / free(string) frees its data
        } else {
          fail(a[0]->loc, "'free' needs a pointer, string or array view, not ", type_name(t));
        }
        return T.void_t;
      }
      case Builtin::Realloc: {
        auto args = builtin_args(c, {"memory", "size", "old_size", "allocator"}, 3, "realloc");
        require_context(c->loc, "'realloc'");
        c->resolved_args = {args[0], args[1], args[2]};
        auto& a = c->resolved_args;
        check_value(a[0], T.void_ptr);
        check_value(a[1], T.s64);
        check_value(a[2], T.s64);
        set_allocator_arg(c, args[3]);
        return T.void_ptr;
      }
      case Builtin::New: {
        auto args = builtin_args(c, {"T", "initialized", "allocator"}, 1, "New");
        require_context(c->loc, "'New'");
        c->resolved_args = {args[0]};
        Type* t = resolve_type(c->resolved_args[0]);
        complete_type(t, c->loc);
        c->type_arg = t;
        set_initialized_arg(c, args[1]);
        set_allocator_arg(c, args[2]);
        want_aligned_allocation(t);
        return T.pointer_to(t);
      }
      case Builtin::NewArray: {
        auto args = builtin_args(c, {"count", "T", "initialized", "allocator"}, 2, "NewArray");
        require_context(c->loc, "'NewArray'");
        c->resolved_args = {args[0], args[1]};
        auto& a = c->resolved_args;
        check_value(a[0], T.s64);
        Type* t = resolve_type(a[1]);
        complete_type(t, c->loc);
        c->type_arg = t;
        set_initialized_arg(c, args[2]);
        set_allocator_arg(c, args[3]);
        want_aligned_allocation(t);
        return T.array_of(t, ArrayKind::View);
      }
      case Builtin::RawAllocAligned: {
        auto& a = positional(c, 2, 2, "__ojay_raw_alloc_aligned");
        check_value(a[0], T.s64);
        check_value(a[1], T.s64);
        return T.void_ptr;
      }
      case Builtin::HeapCall: {  // (mode: s64, size, old_size, old_memory, heap) -> *void
        auto& a = positional(c, 5, 5, "__ojay_heap_call");
        for (int i = 0; i < 3; ++i) check_value(a[i], T.s64);
        check_value(a[3], T.void_ptr);
        check_value(a[4], T.void_ptr);
        return T.void_ptr;
      }
      case Builtin::RawAlloc: {
        auto& a = positional(c, 1, 1, "__ojay_raw_alloc");
        check_value(a[0], T.s64);
        return T.void_ptr;
      }
      case Builtin::CompilerIntercept: {
        auto& a = positional(c, 2, 2, "__ojay_compiler_intercept");
        if (!comptime_) fail(c->loc, "compiler_begin_intercept only runs at compile time");
        check_value(a[0], T.s64);
        check_value(a[1], T.bool_t);
        return T.void_t;
      }
      case Builtin::CompilerWaitForMessage: {
        positional(c, 0, 0, "__ojay_compiler_wait_for_message");
        if (!comptime_) fail(c->loc, "compiler_wait_for_message only runs at compile time");
        load_code_node_types(c->loc);
        return T.void_ptr;
      }
      case Builtin::WorkspaceCall: {
        auto& a = positional(c, 3, 3, "__ojay_workspace_call");
        if (!comptime_) fail(c->loc, "workspaces are only handled at compile time");
        check_value(a[0], T.s64);
        check_value(a[1], T.s64);
        check_value(a[2], T.string_t);
        return T.s64;
      }
      case Builtin::WorkspaceString: {
        auto& a = positional(c, 2, 2, "__ojay_workspace_string");
        if (!comptime_) fail(c->loc, "workspaces are only handled at compile time");
        check_value(a[0], T.s64);
        check_value(a[1], T.s64);
        return T.string_t;
      }
      case Builtin::AddBuildString: {
        auto& a = positional(c, 3, 3, "__ojay_add_build_string");
        if (!comptime_) fail(c->loc, "add_build_string only runs at compile time");
        check_value(a[0], T.string_t);
        check_value(a[1], T.bool_t);
        check_value(a[2], nullptr);
        return T.void_t;
      }
      case Builtin::CodeToNodes:
      case Builtin::NodesToCode: {
        const char* name = c->builtin == Builtin::CodeToNodes ? "__ojay_code_to_nodes" : "__ojay_nodes_to_code";
        auto& a = positional(c, 1, 1, name);
        if (!comptime_)
          fail(c->loc, "compiler_get_nodes / compiler_get_code only run at compile time (in #run, #insert or #modify "
               "code, or in a #compiler procedure)");
        load_code_node_types(c->loc);
        if (c->builtin == Builtin::CodeToNodes) {
          check_value(a[0], T.code_t);
          if (a[0]->type->kind != TypeKind::Code) fail(a[0]->loc, "compiler_get_nodes needs a Code value");
          return T.void_ptr;
        }
        check_value(a[0], T.void_ptr);
        if (!a[0]->type->is_pointer()) fail(a[0]->loc, "compiler_get_code needs a *Code_Node");
        return T.code_t;
      }
      case Builtin::RawFree: {
        auto& a = positional(c, 1, 1, "__ojay_raw_free");
        check_value(a[0], T.void_ptr);
        return T.void_t;
      }
      case Builtin::RawRealloc: {
        auto& a = positional(c, 3, 3, "__ojay_raw_realloc");
        check_value(a[0], T.void_ptr);
        check_value(a[1], T.s64);
        check_value(a[2], T.s64);
        return T.void_ptr;
      }
      case Builtin::ArrayAdd: {
        require_context(c->loc, "'array_add'");
        auto& a = positional(c, 1, 2, "array_add");
        Type* t = check_value(a[0], nullptr);
        if (!t->is_pointer() || !t->elem->is_dynamic())
          fail(a[0]->loc, "'array_add' needs a pointer to a dynamic array ([..]T), e.g. array_add(*arr, x)");
        Type* elem = t->elem->elem;
        c->type_arg = elem;
        complete_type(elem, c->loc);
        want_aligned_allocation(elem);
        if (a.size() == 1) return T.pointer_to(elem);
        check_value(a[1], elem);
        return T.void_t;
      }
      case Builtin::ArrayReserve: {
        require_context(c->loc, "'array_reserve'");
        auto& a = positional(c, 2, 2, "array_reserve");
        Type* t = check_value(a[0], nullptr);
        if (!t->is_pointer() || !t->elem->is_dynamic())
          fail(a[0]->loc, "'array_reserve' needs a pointer to a dynamic array ([..]T), e.g. array_reserve(*arr, 100)");
        c->type_arg = t->elem->elem;
        complete_type(c->type_arg, c->loc);
        want_aligned_allocation(c->type_arg);
        check_value(a[1], T.s64);
        return T.void_t;
      }
      case Builtin::ArrayFree: {
        require_context(c->loc, "'array_free'");
        auto& a = positional(c, 1, 1, "array_free");
        Type* t = check_value(a[0], nullptr);
        if (t->kind != TypeKind::Array || t->is_fixed_array())
          fail(a[0]->loc, "'array_free' needs a dynamic array or array view");
        return T.void_t;
      }
      case Builtin::ArrayReset: {
        require_context(c->loc, "'array_reset'");
        auto& a = positional(c, 1, 1, "array_reset");
        Type* t = check_value(a[0], nullptr);
        if (!t->is_pointer() || !t->elem->is_dynamic()) fail(a[0]->loc, "'array_reset' needs a pointer to a dynamic array");
        return T.void_t;
      }
      case Builtin::Assert: {
        // Jai's assert :: (arg: bool, message := "", args: ..Any, loc := #caller_location):
        // `loc` follows the format arguments, so it is passed by name.
        std::vector<Arg> format_args, rest;
        for (size_t i = 0; i < c->args.size(); ++i)
          (i >= 2 && c->args[i].name.empty() ? format_args : rest).push_back(c->args[i]);
        c->args = rest;
        auto args = builtin_args(c, {"arg", "message", "loc"}, 1, "assert");
        // resolved: condition, message (or null), and the file and line to report (or null for the call site)
        c->resolved_args = {args[0], args[1], nullptr, nullptr};
        auto& a = c->resolved_args;
        check_cond(a[0]);
        if (!format_args.empty()) {  // the message is tprint(message, args...), made only if the assertion fails
          if (!a[1]) fail(format_args[0].value->loc, "'assert' format arguments need a message");
          auto* fmt = ast_.make<Call>(a[1]->loc, ast_.make<Ident>(a[1]->loc, "tprint"));
          fmt->args.push_back(Arg{"", a[1]->loc, a[1]});
          for (auto& f : format_args) fmt->args.push_back(f);
          fmt->builtin = Builtin::Sprint;
          fmt->type = check_builtin(fmt, nullptr);
          a[1] = fmt;
        } else if (a[1]) {
          check_value(a[1], T.string_t);
        }
        if (args[2]) {
          check_value(args[2], source_loc_t_);
          // Read only when the assertion fails; `loc` is evaluated once for each member.
          a[2] = ast_.make<Member>(args[2]->loc, args[2], "fully_pathed_filename");
          a[3] = ast_.make<Member>(args[2]->loc, args[2], "line_number");
          check_value(a[2], T.string_t);
          check_value(a[3], T.s64);
        }
        return T.void_t;
      }
      case Builtin::CommandLineArguments:
        positional(c, 0, 0, "get_command_line_arguments");
        return T.array_of(T.string_t, ArrayKind::View);
      case Builtin::Exit: {
        auto& a = positional(c, 1, 1, "exit");
        check_value(a[0], T.s32);
        return T.void_t;
      }
      case Builtin::Memcpy: {
        auto& a = positional(c, 3, 3, "memcpy");
        check_value(a[0], T.void_ptr);
        check_value(a[1], T.void_ptr);
        check_value(a[2], T.s64);
        return T.void_t;
      }
      case Builtin::Memset: {
        auto& a = positional(c, 3, 3, "memset");
        check_value(a[0], T.void_ptr);
        check_value(a[1], T.u8);
        check_value(a[2], T.s64);
        return T.void_t;
      }
      case Builtin::ToCString: {
        require_context(c->loc, "'to_c_string'");
        auto& a = positional(c, 1, 1, "to_c_string");
        check_value(a[0], T.string_t);
        return T.pointer_to(T.u8);
      }
      case Builtin::Sqrt: case Builtin::Sin: case Builtin::Cos: case Builtin::Tan: case Builtin::Floor:
      case Builtin::Ceil: case Builtin::Round: case Builtin::Exp: case Builtin::Log: {
        auto& a = positional(c, 1, 1, "math function");
        (void)hint;
        return check_numeric_args(c, a, true, "math function");
      }
      case Builtin::VolatileLoad: {
        auto& a = positional(c, 1, 1, "volatile_load");
        Type* t = check_value(a[0], nullptr);
        if (!t->is_pointer() || t->elem->kind == TypeKind::Void)
          fail(a[0]->loc, "'volatile_load' needs a typed pointer, not ", type_name(t));
        if (!is_c_scalar(t->elem))
          fail(a[0]->loc, "'volatile_load' works on integers, floats, enums, bools and pointers, not ",
               type_name(t->elem));
        return t->elem;
      }
      case Builtin::VolatileStore: {
        auto& a = positional(c, 2, 2, "volatile_store");
        Type* t = check_value(a[0], nullptr);
        if (!t->is_pointer() || t->elem->kind == TypeKind::Void)
          fail(a[0]->loc, "'volatile_store' needs a typed pointer, not ", type_name(t));
        if (!is_c_scalar(t->elem))
          fail(a[0]->loc, "'volatile_store' works on integers, floats, enums, bools and pointers, not ",
               type_name(t->elem));
        check_value(a[1], t->elem);
        return T.void_t;
      }
      case Builtin::Atan2:
      case Builtin::Pow: {
        auto& a = positional(c, 2, 2, c->builtin == Builtin::Pow ? "pow" : "atan2");
        return check_numeric_args(c, a, true, c->builtin == Builtin::Pow ? "pow" : "atan2");
      }
      default:
        fail(c->loc, "unsupported built-in");
    }
  }
};

// The host's check of the program for #run,host: the same sources parsed
// again into an AST of its own, checked with the host's settings and type
// layout. Made when the first #run,host runs (again once the program has
// more files).
struct HostSide {
  AstContext ast;
  Program prog;
  std::unique_ptr<TypeTable> types;
  std::unique_ptr<Checker> checker;  // (destroyed first)
  size_t files = 0;
};

Checker::~Checker() = default;

AstContext& Checker::host_ast(HostSide& h) { return h.ast; }
Checker& Checker::host_checker(HostSide& h) { return *h.checker; }

Type* Checker::host_hint(HostSide& h, Type* hint) {
  if (!hint) return nullptr;
  TypeTable& ht = *h.types;
  switch (hint->kind) {
    case TypeKind::Bool: return hint->distinct_of ? nullptr : ht.bool_t;
    case TypeKind::Int: return hint->distinct_of ? nullptr : ht.int_type(hint->bits, hint->is_signed);
    case TypeKind::Float: return hint->distinct_of ? nullptr : hint->bits == 32 ? ht.f32 : ht.f64;
    case TypeKind::String: return hint->distinct_of ? nullptr : ht.string_t;
    default: return nullptr;
  }
}

// The module ids of the imports in `stmts` (and their #if branches), by location.
using ImportIds = std::map<std::tuple<uint32_t, uint32_t, uint32_t>, int>;
void import_ids(const std::vector<Stmt*>& stmts, ImportIds& ids, bool set) {
  for (Stmt* s : stmts) {
    int* id = nullptr;
    if (s->kind == NK::Import) {
      id = &static_cast<Import*>(s)->module_id;
    } else if (s->kind == NK::Decl) {
      auto* d = static_cast<Decl*>(s);
      if (d->is_const && d->values.size() == 1 && d->values[0]->kind == NK::Directive) {
        auto* de = static_cast<DirectiveExpr*>(d->values[0]);
        if (de->name.rfind("import:", 0) == 0) id = &de->module_id;
      }
    } else if (s->kind == NK::StaticIf) {
      auto* si = static_cast<StaticIf*>(s);
      import_ids(si->then_s, ids, set);
      import_ids(si->else_s, ids, set);
    }
    if (!id) continue;
    auto key = std::make_tuple(s->loc.file, s->loc.line, s->loc.col);
    if (!set) {
      ids[key] = *id;
    } else if (auto it = ids.find(key); it != ids.end()) {
      *id = it->second;
    }
  }
}

HostSide& Checker::host_side() {
  if (host_ && host_->files == prog_.files.size()) return *host_;
  auto h = std::make_unique<HostSide>();
  h->types = std::make_unique<TypeTable>(TargetLayout{(int)sizeof(void*)});
  Program& hp = h->prog;
  for (auto& m : prog_.modules) hp.modules.push_back({m.name, m.kind, {}});
  hp.import_basic = prog_.import_basic;
  hp.import_math = prog_.import_math;
  hp.import_hardware = prog_.import_hardware;
  hp.uses_threads = prog_.uses_threads;
  ImportIds ids;
  for (auto& m : prog_.modules) import_ids(m.top_level, ids, false);
  for (auto& f : prog_.files) {
    hp.files.push_back(f);
    std::vector<Stmt*> stmts = parse_file(h->ast, sm_, f.id);
    import_ids(stmts, ids, true);
    auto& tl = hp.modules[(size_t)f.unit].top_level;
    tl.insert(tl.end(), stmts.begin(), stmts.end());
  }
  SemaOptions ho;
  ho.cpu = host_cpu();
  ho.os = host_os();
  ho.output_name = opts_.output_name;
  ho.workspace = opts_.workspace;
  h->checker = std::make_unique<Checker>(h->ast, sm_, *h->types, hp, ho);
  Checker& hc = *h->checker;
  with_note(host_note(), [&] {
    hc.prepare_host();
    return 0;
  });
  h->files = prog_.files.size();
  host_ = std::move(h);
  return *host_;
}

}  // namespace

struct SemaSession::Impl {
  Checker c;
  Impl(AstContext& ast, SourceManager& sm, TypeTable& types, Program& prog, const SemaOptions& opts)
      : c(ast, sm, types, prog, opts) {}
};

SemaSession::SemaSession(AstContext& ast, SourceManager& sm, TypeTable& types, Program& prog, const SemaOptions& opts)
    : impl_(std::make_unique<Impl>(ast, sm, types, prog, opts)) {}
SemaSession::~SemaSession() = default;
void SemaSession::run() { impl_->c.run(); }
CompilerMessage SemaSession::next_message(SourceLoc loc) { return impl_->c.external_next_message(loc); }
void SemaSession::add_build_string(const std::string& text, SourceLoc loc) {
  impl_->c.external_add(text, false, loc);
}
void SemaSession::add_build_file(const std::string& path, SourceLoc loc) {
  impl_->c.external_add(path, true, loc);
}
void SemaSession::finish() { impl_->c.external_finish(); }
bool SemaSession::complete() const { return impl_->c.external_complete(); }
void SemaSession::check_templates(const std::function<bool(SourceLoc)>& wanted) { impl_->c.check_templates(wanted); }

void analyze(AstContext& ast, SourceManager& sm, TypeTable& types, Program& prog, const SemaOptions& opts) {
  SemaSession(ast, sm, types, prog, opts).run();
}

}  // namespace ojay
