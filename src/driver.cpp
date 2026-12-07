// The compiler driver: Jai source in, one object file (or assembly / LLVM IR)
// out. Linking is deliberately not done here; see README.md for how to link
// objects against the runtime for each target.
#include "driver.h"

#include <llvm/IR/DiagnosticHandler.h>
#include <llvm/IR/DiagnosticInfo.h>
#include <llvm/IR/DiagnosticPrinter.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/IR/Module.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/Path.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Target/TargetMachine.h>
#include <llvm/Target/TargetOptions.h>
#include <llvm/TargetParser/Triple.h>

#include <cctype>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "codegen.h"
#include "parser.h"
#include "sema.h"

#ifndef OJAY_VERSION
#define OJAY_VERSION "0.1.0"
#endif

namespace ojay {

// Modules written in Jai (src/modules/*.jai, in the generated modules.cpp).
extern const char* const kHashTableSource;
extern const char* const kStringSource;
extern const char* const kRandomSource;
extern const char* const kFileSource;
extern const char* const kThreadSource;
extern const char* const kConsoleSource;
extern const char* const kCompilerSource;
extern const char* const kProgramPrintSource;
extern const char* const kPosixSource;

namespace {

// The source of a module written in Jai that comes with the compiler, or null.
const char* embedded_module_source(const std::string& name) {
  if (name == "Hash_Table") return kHashTableSource;
  if (name == "String") return kStringSource;
  if (name == "Random") return kRandomSource;
  if (name == "File") return kFileSource;
  if (name == "Thread") return kThreadSource;
  if (name == "Console") return kConsoleSource;
  if (name == "Compiler") return kCompilerSource;
  if (name == "Program_Print") return kProgramPrintSource;
  if (name == "POSIX") return kPosixSource;
  return nullptr;
}

enum class Emit { Object, Assembly, LLVMIR };

struct Options {
  std::string input;
  std::string output;
  Emit emit = Emit::Object;
  int opt_level = 0;
  std::string triple, cpu, features;
  std::string abi;  // --abi: the target ABI name (RISC-V: ilp32, ilp32f, ilp32d, ...)
  bool pic = false;
  std::vector<std::string> import_dirs;
  std::vector<std::string> sys_module_dirs;  // <prefix>/lib/ojay/modules (and $OJAY_MODULES_DIR)
  bool bounds_checks = true;
  std::string os;  // --os: an RTOS on a bare-metal target ("FREERTOS", "ZEPHYR"); empty: from the triple
};

void usage(const TargetDesc& t, std::ostream& os) {
  os << "usage: " << t.tool_name << " [options] <file.jai>\n"
     << "\n"
     << "Compiles a Jai program to a " << t.arch << " object file (default triple " << t.triple << ").\n"
     << "Link the object against the ojay runtime with your linker; see README.md.\n"
     << "\n"
     << "options:\n"
     << "  -o <path>           output file (default: input name with .o / .s / .ll)\n"
     << "  -c                  emit an object file (the default)\n"
     << "  -S                  emit target assembly\n"
     << "  --emit-llvm         emit LLVM IR (.ll)\n"
     << "  -O0 | -O1 | -O2 | -O3   optimization level (default -O0)\n"
     << "  --target <triple>   override the target triple\n"
     << "  --cpu <name>        override the target CPU (default " << t.cpu << ")\n"
     << "  --features <list>   override target features\n"
     << "  --abi <name>        target ABI (RISC-V: ilp32 (default), ilp32f, ilp32d with +f / +d)\n"
     << "  --pic / --no-pic    position-independent code (default " << (t.pic_by_default ? "--pic" : "--no-pic")
     << ")\n"
     << "  -I <dir>            add a module search directory\n"
     << "  --os <name>         bare metal: none (the default), or the RTOS the program runs under:\n"
     << "                      freertos, zephyr (sets OS; link with the RTOS's runtime library)\n"
     << "  --no-bounds-check   disable array bounds checking\n"
     << "  --version           print version information\n"
     << "  -h, --help          show this help\n";
}

bool file_exists(const std::string& p) { return llvm::sys::fs::exists(p) && !llvm::sys::fs::is_directory(p); }

// A check for an editor (analyze_for_editor): unsaved buffers to read instead
// of files, and the diagnostics, collected instead of printed.
struct EditorState {
  const std::map<std::string, std::string>* overlays = nullptr;
  struct Raw {
    SourceLoc loc;
    bool error;
    std::string message;
  };
  std::vector<Raw> diagnostics;
};
EditorState* g_editor = nullptr;

std::string absolute_path(const std::string& path) {
  llvm::SmallString<256> abs(path);
  llvm::sys::fs::make_absolute(abs);
  llvm::sys::path::remove_dots(abs, true);
  return std::string(abs);
}

// Default on-disk module directories: $OJAY_MODULES_DIR (colon-separated) and
// <prefix>/lib/ojay/modules next to the running compiler / ojay-lsp binary.
std::vector<std::string> default_sys_module_dirs(const char* argv0) {
  std::vector<std::string> out;
  auto add = [&](const std::string& p) {
    if (p.empty() || !llvm::sys::fs::is_directory(p)) return;
    std::string abs = absolute_path(p);
    if (std::find(out.begin(), out.end(), abs) == out.end()) out.push_back(std::move(abs));
  };
  if (const char* env = std::getenv("OJAY_MODULES_DIR"); env && *env) {
    std::stringstream ss(env);
    std::string part;
    while (std::getline(ss, part, ':')) add(part);
  }
  std::string exe = llvm::sys::fs::getMainExecutable(argv0 ? argv0 : "", reinterpret_cast<void*>(&driver_main));
  if (!exe.empty()) {
    llvm::SmallString<256> dir(llvm::sys::path::parent_path(exe));  // <prefix>/bin
    llvm::sys::path::remove_filename(dir);                          // <prefix>
    llvm::sys::path::append(dir, "lib", "ojay", "modules");
    add(std::string(dir));
  }
  return out;
}

bool read_file(const std::string& path, std::string& out) {
  if (g_editor && g_editor->overlays) {
    auto it = g_editor->overlays->find(absolute_path(path));
    if (it != g_editor->overlays->end()) {
      out = it->second;
      return true;
    }
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  std::ostringstream ss;
  ss << in.rdbuf();
  out = ss.str();
  return true;
}

void print_diagnostic(const SourceManager& sm, SourceLoc loc, const char* kind, const std::string& msg) {
  if (g_editor) {
    g_editor->diagnostics.push_back({loc, std::string(kind) == "error", msg});
    return;
  }
  if (loc.line == 0) {
    std::cerr << kind << ": " << msg << "\n";
    return;
  }
  std::cerr << sm.describe(loc) << ": " << kind << ": " << msg << "\n";
  std::string line = sm.line_text(loc);
  if (!line.empty()) {
    std::cerr << "    " << line << "\n    ";
    for (uint32_t i = 1; i < loc.col && i - 1 < line.size(); ++i) std::cerr << (line[i - 1] == '\t' ? '\t' : ' ');
    std::cerr << "^\n";
  }
}

void print_error(const SourceManager& sm, const CompileError& e) { print_diagnostic(sm, e.loc, "error", e.what()); }

void print_warnings(const SourceManager& sm, const Program& prog) {
  for (auto& w : prog.warnings) print_diagnostic(sm, w.loc, "warning", w.message);
}

// Loads the main file and everything it #loads / #imports. Each imported
// module is a separate unit (with its own scope in sema); the files a unit
// #loads belong to it.
class Loader {
 public:
  Loader(AstContext& ast, SourceManager& sm, Program& prog, const std::vector<std::string>& import_dirs,
         const std::vector<std::string>& sys_module_dirs)
      : ast_(ast), sm_(sm), prog_(prog), import_dirs_(import_dirs), sys_module_dirs_(sys_module_dirs) {}

  void load_main(const std::string& path) {
    prog_.modules.push_back({"", ModuleUnit::Kind::Main, {}});
    load_file(path, SourceLoc{}, 0);
  }

  // A workspace made by compiler_create_workspace: its files and build
  // strings (`#load` / `#import` in a string are relative to `dir`).
  void load_workspace(const std::vector<std::pair<bool, std::string>>& sources, const std::string& name,
                      const std::string& dir) {
    prog_.modules.push_back({"", ModuleUnit::Kind::Main, {}});
    int count = 0;
    for (auto& [is_file, text] : sources) {
      if (is_file) {
        load_file(text, SourceLoc{}, 0);
        continue;
      }
      std::string file = "<workspace " + name + ", build string " + std::to_string(++count) + ">";
      uint32_t id = sm_.add(file, text);
      prog_.files.push_back({id, 0, file});
      std::vector<Stmt*> stmts = parse_file(ast_, sm_, id);
      scan(stmts, dir, 0);
      auto& tl = prog_.modules[0].top_level;
      tl.insert(tl.end(), stmts.begin(), stmts.end());
    }
  }

  // Source added while compiling (add_build_string, add_build_file; see
  // SemaOptions::load_source): returns the statements it adds to the main
  // program (already in its top_level). Build strings' #loads / #imports
  // are relative to `dir`.
  std::vector<Stmt*> load_build_source(bool is_file, const std::string& text, const std::string& name, SourceLoc at,
                                       const std::string& dir) {
    size_t before = prog_.modules[0].top_level.size();
    if (is_file) {
      load_file(text, at, 0);
    } else {
      uint32_t id = sm_.add(name, text, at);
      prog_.files.push_back({id, 0, name});
      std::vector<Stmt*> stmts = parse_file(ast_, sm_, id);
      scan(stmts, dir, 0);
      auto& tl = prog_.modules[0].top_level;
      tl.insert(tl.end(), stmts.begin(), stmts.end());
    }
    auto& tl = prog_.modules[0].top_level;
    return std::vector<Stmt*>(tl.begin() + (long)before, tl.end());
  }

 private:
  AstContext& ast_;
  SourceManager& sm_;
  Program& prog_;
  const std::vector<std::string>& import_dirs_;
  const std::vector<std::string>& sys_module_dirs_;
  std::set<std::string> loaded_;
  std::map<std::string, int> modules_;  // module name (and its arguments, for an instance) -> unit index
  std::set<int> instance_units_;        // units that are instances with arguments: their files are loaded again

  // `into`: where the file's statements go; null: the unit's top level.
  void load_file(const std::string& path, SourceLoc from, int unit, std::vector<Stmt*>* into = nullptr) {
    llvm::SmallString<256> abs(path);
    llvm::sys::fs::make_absolute(abs);
    llvm::sys::path::remove_dots(abs, true);
    std::string key(abs);
    // An instance of a module with arguments has its own copy of the module's files.
    std::string seen = instance_units_.count(unit) ? std::to_string(unit) + ":" + key : key;
    if (!loaded_.insert(seen).second) return;
    std::string text;
    if (!read_file(path, text)) fail(from, "cannot open file '", path, "'");
    uint32_t id = sm_.add(path, std::move(text));
    prog_.files.push_back({id, unit, key});
    std::vector<Stmt*> stmts = parse_file(ast_, sm_, id);
    std::string dir(llvm::sys::path::parent_path(path));
    scan(stmts, dir, unit, into != nullptr);
    auto& tl = into ? *into : prog_.modules[unit].top_level;
    tl.insert(tl.end(), stmts.begin(), stmts.end());
  }

  // `conditional`: the statements are inside a top-level #if (or in a file
  // loaded there), so the files they #load belong to their #load statement.
  void scan(const std::vector<Stmt*>& stmts, const std::string& dir, int unit, bool conditional = false) {
    for (Stmt* s : stmts) {
      if (s->kind == NK::Load) {
        auto* l = static_cast<Load*>(s);
        std::string p = l->path;
        if (!llvm::sys::path::is_absolute(p) && !dir.empty()) p = dir + "/" + p;
        load_file(p, s->loc, unit, conditional ? &l->stmts : nullptr);
      } else if (s->kind == NK::Import) {
        auto* im = static_cast<Import*>(s);
        im->module_id = import_module(im->module, s->loc, dir, im->args, unit);
      } else if (s->kind == NK::Decl) {
        // `Name :: #import "Module";`
        auto* d = static_cast<Decl*>(s);
        if (d->is_const && d->values.size() == 1 && d->values[0]->kind == NK::Directive) {
          auto* de = static_cast<DirectiveExpr*>(d->values[0]);
          if (de->name.rfind("import:", 0) == 0)
            de->module_id = import_module(de->name.substr(7), de->loc, dir, de->import_args, unit);
        }
      } else if (s->kind == NK::StaticIf) {
        // Imports inside #if blocks are loaded unconditionally; sema only makes
        // the taken branch's imports visible. Files #loaded there are read
        // too, but their declarations exist only when the branch is taken.
        // Each branch may load a file the other loads.
        auto* si = static_cast<StaticIf*>(s);
        std::set<std::string> before = loaded_;
        scan(si->then_s, dir, unit, true);
        std::set<std::string> after_then = std::move(loaded_);
        loaded_ = std::move(before);
        scan(si->else_s, dir, unit, true);
        loaded_.insert(after_then.begin(), after_then.end());
      }
    }
  }

  // `args`: the import's arguments. Each list of module parameter arguments (as
  // written) has an instance of the module of its own; the program parameters
  // (the second list) are the program's, shared by all of them.
  int import_module(const std::string& name, SourceLoc loc, const std::string& dir, const ImportArgs& args,
                    int importer) {
    if (!args.program.empty()) {
      if (importer != 0)
        fail(args.program[0].loc, "program parameters of module \"", name,
             "\" can only be set by the main program, not by a module");
      auto [pp, fresh] = prog_.program_params.emplace(name, &args);
      if (!fresh && !same_program_args(*pp->second, args))
        fail(args.program[0].loc, "the program parameters of module \"", name, "\" are already set differently");
    }
    std::string key = args.key.empty() ? name : name + "(" + args.key + ")";
    auto it = modules_.find(key);
    if (it != modules_.end()) return it->second;
    int unit = (int)prog_.modules.size();
    int id = import_module_unit(name, loc, dir, key, args.key.empty() ? nullptr : &args, importer);
    (void)unit;
    return id;
  }

  // (As written: `(A = 2)` and `(A = 1 + 1)` count as different.)
  static bool same_program_args(const ImportArgs& a, const ImportArgs& b) { return a.program_key == b.program_key; }

  int import_module_unit(const std::string& name, SourceLoc loc, const std::string& dir, const std::string& key,
                         const ImportArgs* args, int importer) {
    int unit = (int)prog_.modules.size();
    auto add_unit = [&](ModuleUnit::Kind kind) {
      prog_.modules.push_back({name, kind, {}});
      prog_.modules.back().args = args;
      prog_.modules.back().importer = importer;
      modules_[key] = unit;
      if (args) instance_units_.insert(unit);
    };
    std::vector<std::string> dirs = import_dirs_;
    dirs.insert(dirs.begin(), dir.empty() ? "." : dir + "/modules");
    for (const std::string& d : dirs) {
      std::string a = d + "/" + name + ".jai";
      std::string b = d + "/" + name + "/module.jai";
      std::string found = file_exists(a) ? a : file_exists(b) ? b : "";
      if (found.empty()) continue;
      add_unit(ModuleUnit::Kind::File);
      load_file(found, loc, unit);
      return unit;
    }
    // Modules implemented inside the compiler.
    if (name == "Basic" || name == "Math" || name == "Hardware") {  // Hardware: ojay extension
      if (name == "Basic") prog_.import_basic = true;
      if (name == "Math") prog_.import_math = true;
      if (name == "Hardware") prog_.import_hardware = true;
      if (args) fail(loc, "module \"", name, "\" has no #module_parameters");
      add_unit(ModuleUnit::Kind::Builtin);
      return unit;
    }
    // Modules written in Jai that come embedded in the compiler.
    if (const char* src = embedded_module_source(name)) {
      if (name == "Thread") prog_.uses_threads = true;
      add_unit(ModuleUnit::Kind::File);
      uint32_t id = sm_.add("<" + name + ">", src);
      prog_.files.push_back({id, unit, "<" + name + ">"});
      std::vector<Stmt*> stmts = parse_file(ast_, sm_, id);
      scan(stmts, "", unit);
      auto& tl = prog_.modules[unit].top_level;
      tl.insert(tl.end(), stmts.begin(), stmts.end());
      return unit;
    }
    // On-disk modules shipped with ojay (<prefix>/lib/ojay/modules, $OJAY_MODULES_DIR).
    for (const std::string& d : sys_module_dirs_) {
      std::string a = d + "/" + name + ".jai";
      std::string b = d + "/" + name + "/module.jai";
      std::string found = file_exists(a) ? a : file_exists(b) ? b : "";
      if (found.empty()) continue;
      add_unit(ModuleUnit::Kind::File);
      load_file(found, loc, unit);
      return unit;
    }
    size_t searched = dirs.size() + sys_module_dirs_.size();
    fail(loc, "module \"", name, "\" not found (searched ", searched, " director",
         searched == 1 ? "y" : "ies", "; use -I to add more)");
  }
};

std::string default_output(const Options& o) {
  std::string stem(llvm::sys::path::stem(o.input));
  switch (o.emit) {
    case Emit::Object: return stem + ".o";
    case Emit::Assembly: return stem + ".s";
    case Emit::LLVMIR: return stem + ".ll";
  }
  return stem;
}

// What all the compilations of one compiler run share: the target, the
// source files and the types (so the messages of a workspace that its
// creator intercepts point to locations and Type_Infos the creator can use).
struct Shared {
  const TargetDesc& target;
  llvm::TargetMachine* tm;
  llvm::Triple triple;
  Options main;          // the command line's options
  std::string main_dir;  // the main file's directory (build strings' #load / #import)
  SourceManager sm;
  std::unique_ptr<TypeTable> types;
};

class Workspaces;

// One program (the one on the command line, or a workspace) compiled into
// one output file.
class Compilation {
 public:
  Compilation(Shared& sh, Options o, std::string module_name, int64_t workspace, Workspaces& ws)
      : sh_(sh), o_(std::move(o)), module_name_(std::move(module_name)), workspace_(workspace), ws_(ws) {
    ctx_.setDiagnosticHandler(std::make_unique<DiagHandler>(&llvm_failed_, sh_.sm));
  }

  Program prog;
  AstContext& ast() { return ast_; }

  // Loads the program and sets up its analysis (throws CompileError).
  void load(const std::function<void(Loader&)>& load);
  SemaSession& sema() { return *sema_; }
  bool has_sema() const { return sema_ != nullptr; }
  void print_note();
  void print_warnings_now() {
    print_warnings(sh_.sm, prog);
    prog.warnings.clear();
  }

  // The whole compilation; returns the exit status (errors are printed).
  // Errors are collected (error recovery: ErrorSink) and printed at the end;
  // after a syntax error the compiler stops before checking (an editor's
  // check goes on, for the names it resolves, but shows the syntax errors only).
  int run(const std::function<void(Loader&)>& load_program) {
    SinkScope scope(&sink_);
    try {
      load(load_program);
      if (sink_.parse_errors && !g_editor) return report_errors(nullptr);
      sema_->run();
    } catch (const CompileError& e) {
      return report_errors(&e);
    } catch (const Poisoned&) {  // (its error is among the reported ones)
      return report_errors(nullptr);
    }
    if (!sink_.errors.empty()) return report_errors(nullptr);
    print_warnings_now();
    return backend();
  }
  // The rest of a compilation whose messages were intercepted.
  int finish() {
    SinkScope scope(&sink_);
    try {
      sema_->finish();
    } catch (const CompileError& e) {
      return report_errors(&e);
    } catch (const Poisoned&) {
      return report_errors(nullptr);
    }
    if (!sink_.errors.empty()) return report_errors(nullptr);
    print_warnings_now();
    return backend();
  }

 private:
  Shared& sh_;
  Options o_;
  std::string module_name_;
  int64_t workspace_;
  Workspaces& ws_;
  AstContext ast_;
  llvm::LLVMContext ctx_;
  std::unique_ptr<llvm::Module> mod_;
  std::unique_ptr<Loader> loader_;
  SemaOptions so_;
  std::unique_ptr<SemaSession> sema_;
  bool llvm_failed_ = false, built_ = false, written_ = false, write_ok_ = true;

  ErrorSink sink_;  // the errors found so far (error recovery)
  using SinkScope = ErrorSinkScope;
  // There is no code for a program with errors: the compilation stops (from a
  // message loop waiting for the code: its #run stops), with the errors found.
  static constexpr const char* kStop = "\x01stop: the program has errors";
  [[noreturn]] void stop_for_errors() { throw CompileError(SourceLoc{}, kStop); }
  int report_errors(const CompileError* last) {
    if (last && std::string(last->what()).rfind(kStop, 0) == 0) last = nullptr;  // (not an error of its own)
    print_warnings_now();
    bool syntax_only = g_editor && sink_.parse_errors > 0;
    size_t n = syntax_only ? sink_.parse_errors : sink_.errors.size();
    std::vector<const CompileError*> order;  // by file (as loaded) and position
    for (size_t i = 0; i < n; ++i) order.push_back(&sink_.errors[i]);
    std::stable_sort(order.begin(), order.end(), [](const CompileError* a, const CompileError* b) {
      return std::tie(a->loc.file, a->loc.line, a->loc.col) < std::tie(b->loc.file, b->loc.line, b->loc.col);
    });
    for (const CompileError* e : order) print_error(sh_.sm, *e);
    if (last && !syntax_only) {
      bool again = false;
      for (auto& e : sink_.errors)
        again |= e.loc.file == last->loc.file && e.loc.line == last->loc.line && e.loc.col == last->loc.col &&
                 std::string(e.what()) == last->what();
      if (!again) print_error(sh_.sm, *last);
    }
    print_note();
    return 1;
  }

  // Errors LLVM reports while emitting code (e.g. a bad #asm instruction) fail the compilation.
  struct DiagHandler : llvm::DiagnosticHandler {
    bool* failed;
    const SourceManager& sm;
    DiagHandler(bool* f, const SourceManager& s) : failed(f), sm(s) {}
    bool handleDiagnostics(const llvm::DiagnosticInfo& di) override {
      if (di.getSeverity() == llvm::DS_Error) *failed = true;
      // An #asm block's error: the cookie codegen set is the block's file and line.
      uint64_t cookie = 0;
      std::string msg;
      if (auto* sd = llvm::dyn_cast<llvm::DiagnosticInfoSrcMgr>(&di)) {
        cookie = sd->getLocCookie();
        msg = sd->getSMDiag().getMessage().str();
      } else if (auto* ad = llvm::dyn_cast<llvm::DiagnosticInfoInlineAsm>(&di)) {
        cookie = ad->getLocCookie();
        msg = ad->getMsgStr().str();
      }
      if (cookie >> 32) {
        SourceLoc loc{(uint32_t)(cookie >> 32) - 1, (uint32_t)(cookie >> 12) & 0xFFFFF, (uint32_t)cookie & 0xFFF};
        print_diagnostic(sm, loc, di.getSeverity() == llvm::DS_Error ? "error" : "warning", "in #asm: " + msg);
        return true;
      }
      if (di.getSeverity() == llvm::DS_Error || di.getSeverity() == llvm::DS_Warning) {
        llvm::DiagnosticPrinterRawOStream dp(llvm::errs());
        llvm::errs() << (di.getSeverity() == llvm::DS_Error ? "error: " : "warning: ");
        di.print(dp);
        llvm::errs() << "\n";
      }
      return true;
    }
  };

  // Generating the code and writing the output file. They run after the
  // frontend, or earlier, from a message loop that waits for the phases
  // after typechecking.
  void build() {  // (throws CompileError)
    if (!sink_.errors.empty()) stop_for_errors();  // (a message loop asking for the code)
    built_ = true;
    if (g_editor) return;  // an editor's check: no code
    CodegenOptions copts;
    copts.bounds_checks = o_.bounds_checks;
    copts.module_name = module_name_;
    copts.abi = o_.abi;
    // Match the AAPCS bare-metal ABI used by arm-none-eabi libraries.
    copts.short_enums = sh_.target.platform == Platform::BareMetal && (sh_.triple.isARM() || sh_.triple.isThumb());
    mod_ = generate_module(ctx_, sh_.tm->createDataLayout(), o_.triple, prog, *sh_.types, sh_.sm, copts);

    // Optimization pipeline.
    llvm::LoopAnalysisManager lam;
    llvm::FunctionAnalysisManager fam;
    llvm::CGSCCAnalysisManager cgam;
    llvm::ModuleAnalysisManager mam;
    llvm::PassBuilder pb(sh_.tm);
    pb.registerModuleAnalyses(mam);
    pb.registerCGSCCAnalyses(cgam);
    pb.registerFunctionAnalyses(fam);
    pb.registerLoopAnalyses(lam);
    pb.crossRegisterProxies(lam, fam, cgam, mam);
    llvm::OptimizationLevel level = o_.opt_level == 0   ? llvm::OptimizationLevel::O0
                                    : o_.opt_level == 1 ? llvm::OptimizationLevel::O1
                                    : o_.opt_level == 2 ? llvm::OptimizationLevel::O2
                                                        : llvm::OptimizationLevel::O3;
    llvm::ModulePassManager mpm = o_.opt_level == 0 ? pb.buildO0DefaultPipeline(level)
                                                    : pb.buildPerModuleDefaultPipeline(level);
    mpm.run(*mod_, mam);
  }
  bool write() {  // whether the output file was written
    if (!sink_.errors.empty()) stop_for_errors();
    written_ = true;
    if (g_editor) return true;  // an editor's check: nothing is written
    std::error_code ec;
    llvm::raw_fd_ostream os(o_.output, ec, o_.emit == Emit::Object ? llvm::sys::fs::OF_None : llvm::sys::fs::OF_Text);
    if (ec) {
      std::cerr << sh_.target.tool_name << ": cannot write '" << o_.output << "': " << ec.message() << "\n";
      return false;
    }
    if (o_.emit == Emit::LLVMIR) {
      mod_->print(os, nullptr);
      return true;
    }
    llvm::legacy::PassManager pm;
    auto kind = o_.emit == Emit::Assembly ? llvm::CodeGenFileType::AssemblyFile : llvm::CodeGenFileType::ObjectFile;
    if (sh_.tm->addPassesToEmitFile(pm, os, nullptr, kind)) {
      std::cerr << sh_.target.tool_name << ": the target cannot emit this file type\n";
      return false;
    }
    pm.run(*mod_);
    if (llvm_failed_) {
      os.close();
      llvm::sys::fs::remove(o_.output);
      return false;
    }
    return true;
  }
  // What the analysis did not do of the backend.
  int backend() {
    if (!built_) {
      try {
        build();
      } catch (const CompileError& e) {
        print_error(sh_.sm, e);
        return 1;
      }
    }
    if (!written_) write_ok_ = write();
    return write_ok_ ? 0 : 1;
  }
};

// The workspaces made by compiler_create_workspace (ids 2, 3, ...): what
// was added to each and its build options. The driver compiles each after
// the program that made it, unless that program intercepts it: then it is
// compiled as the interceptor asks for its messages (and finished by the
// driver).
class Workspaces : public WorkspaceHost {
 public:
  struct Entry {
    std::string name, where;
    std::vector<std::pair<bool, std::string>> sources;  // (is a file, path or text)
    std::string output_name, output_path;
    bool compiled = false;
    bool intercepted = false;
    std::unique_ptr<Compilation> session;  // started by the interceptor's first compiler_wait_for_message
  };
  std::vector<std::unique_ptr<Entry>> list;
  Shared* shared = nullptr;

  int64_t create(const std::string& name, const std::string& where) override {
    auto e = std::make_unique<Entry>();
    e->name = name;
    e->where = where;
    list.push_back(std::move(e));
    return (int64_t)list.size() + 1;
  }
  std::string add_string(int64_t w, const std::string& text, SourceLoc at) override {
    Entry* e = find(w);
    if (e && e->session && !e->compiled) {
      ErrorSinkScope no_recovery(nullptr);  // (an intercepted workspace's errors stop its interceptor)
      e->session->sema().add_build_string(text, at);
      return "";
    }
    return add(w, false, text, "add_build_string");
  }
  std::string add_file(int64_t w, const std::string& path, SourceLoc at) override {
    if (!file_exists(path)) return "add_build_file: cannot open file '" + path + "'";
    Entry* e = find(w);
    if (e && e->session && !e->compiled) {
      ErrorSinkScope no_recovery(nullptr);
      e->session->sema().add_build_file(path, at);
      return "";
    }
    return add(w, true, path, "add_build_file");
  }
  std::string set_option(int64_t w, int option, const std::string& value) override {
    Entry* e = find(w);
    if (!e) return bad(w, "set_build_options");
    if (e->compiled) return compiled(w, "set_build_options");
    if (e->session)
      return "set_build_options: workspace " + std::to_string(w) + " is already being compiled (set its options "
             "before the first compiler_wait_for_message)";
    if (option == 0) {
      if (value.find('/') != std::string::npos)
        return "set_build_options: output_executable_name '" + value + "' has a '/' (the directory is output_path)";
      e->output_name = value;
    } else {
      e->output_path = value;
    }
    return "";
  }
  std::string get_option(int64_t w, int option, std::string* value) override {
    Entry* e = find(w);
    if (!e) return bad(w, "get_build_options");
    *value = option == 0 ? e->output_name : e->output_path;
    return "";
  }
  std::string intercept(int64_t w, bool on) override {
    Entry* e = find(w);
    if (!e) return bad(w, on ? "compiler_begin_intercept" : "compiler_end_intercept");
    if (on && e->compiled) return compiled(w, "compiler_begin_intercept");
    if (on && e->session && !e->intercepted)
      return "compiler_begin_intercept: workspace " + std::to_string(w) + " was intercepted before (and is compiled "
             "by the driver now)";
    e->intercepted = on;
    return "";
  }
  CompilerMessage next_message(int64_t w, SourceLoc loc) override {
    Entry* e = find(w);
    if (!e || !e->intercepted) fail(loc, "compiler_wait_for_message: workspace ", w, " is not intercepted");
    ErrorSinkScope no_recovery(nullptr);  // (an intercepted workspace's errors stop its interceptor)
    if (!e->session) {
      e->session = make(w);
      std::vector<std::pair<bool, std::string>> sources = std::move(e->sources);
      e->sources.clear();
      std::string label = e->name.empty() ? std::to_string(w) : e->name;
      e->session->load([&](Loader& l) { l.load_workspace(sources, label, shared->main_dir); });
    }
    try {
      return e->session->sema().next_message(loc);
    } catch (const CompileError&) {
      e->session->print_warnings_now();
      if (note.empty())  // (printed after the error: the interceptor's compilation fails with it)
        note = "note: in workspace " + std::to_string(w) + (e->name.empty() ? "" : " (\"" + e->name + "\")") +
               ", made by compiler_create_workspace at " + e->where + "\n";
      throw;
    }
  }
  std::string note;  // where the error an intercepted workspace's compilation failed with comes from

  // Compiles (or finishes) the workspaces made so far and those they make;
  // returns the exit status.
  int compile_all() {
    for (size_t i = 0; i < list.size(); ++i) {
      Entry& e = *list[i];
      int64_t id = (int64_t)i + 2;
      int rc = 0;
      if (e.session) {
        e.intercepted = false;
        rc = e.session->finish();
        e.compiled = true;
      } else {
        e.compiled = true;
        if (e.sources.empty()) continue;  // (nothing was added: no output)
        std::unique_ptr<Compilation> c = make(id);
        std::vector<std::pair<bool, std::string>> sources = e.sources;
        std::string label = e.name.empty() ? std::to_string(id) : e.name;
        rc = c->run([&](Loader& l) { l.load_workspace(sources, label, shared->main_dir); });
      }
      if (rc != 0) {
        std::cerr << "note: in workspace " << id << (e.name.empty() ? "" : " (\"" + e.name + "\")")
                  << ", made by compiler_create_workspace at " << e.where << "\n";
        return rc;
      }
    }
    return 0;
  }

 private:
  Entry* find(int64_t w) { return w >= 2 && w - 2 < (int64_t)list.size() ? list[(size_t)(w - 2)].get() : nullptr; }
  std::unique_ptr<Compilation> make(int64_t id) {
    Entry& e = *find(id);
    const Options& o = shared->main;
    Options wo = o;
    std::string name = e.output_name;
    if (name.empty()) name = std::string(llvm::sys::path::stem(o.output)) + "_workspace" + std::to_string(id);
    std::string dir = e.output_path.empty() ? std::string(llvm::sys::path::parent_path(o.output)) : e.output_path;
    wo.output = (dir.empty() ? "" : dir + "/") + name + (o.emit == Emit::Object ? ".o" : o.emit == Emit::Assembly ? ".s" : ".ll");
    return std::make_unique<Compilation>(*shared, wo, e.name.empty() ? std::to_string(id) : e.name, id, *this);
  }
  std::string add(int64_t w, bool file, const std::string& text, const char* what) {
    Entry* e = find(w);
    if (!e) return bad(w, what);
    if (e->compiled) return compiled(w, what);
    e->sources.push_back({file, text});
    return "";
  }
  static std::string bad(int64_t w, const char* what) {
    return std::string(what) + ": " + std::to_string(w) + " is not a workspace made by compiler_create_workspace";
  }
  static std::string compiled(int64_t w, const char* what) {
    return std::string(what) + ": workspace " + std::to_string(w) + " is already compiled";
  }
};

void Compilation::print_note() {
  std::cerr << ws_.note;
  ws_.note.clear();
}

void Compilation::load(const std::function<void(Loader&)>& load_program) {
  loader_ = std::make_unique<Loader>(ast_, sh_.sm, prog, o_.import_dirs, o_.sys_module_dirs);
  load_program(*loader_);
  llvm::Triple tr(llvm::Triple::normalize(o_.triple));
  so_.cpu = tr.isX86() ? "X64" : tr.isAArch64() ? "ARM64" : tr.isARM() || tr.isThumb() ? "ARM32"
          : tr.isRISCV() ? "RISCV32" : "X64";
  so_.os = tr.isOSLinux() ? "LINUX" : tr.isOSWindows() ? "WINDOWS" : tr.isMacOSX() ? "MACOS" : "NONE";
  if (!o_.os.empty()) so_.os = o_.os;  // --os: an RTOS
  prog.target_os = so_.os;
  so_.build_target_code = [this] { build(); };
  so_.write_output = [this] { return write_ok_ = write(); };
  so_.output_name = o_.output;
  so_.workspace = workspace_;
  so_.workspaces = &ws_;
  so_.load_source = [this](bool is_file, const std::string& text, const std::string& name, SourceLoc at) {
    return loader_->load_build_source(is_file, text, name, at, sh_.main_dir);
  };
  sema_ = std::make_unique<SemaSession>(ast_, sh_.sm, *sh_.types, prog, so_);
}

}  // namespace

void fill_editor_analysis(EditorAnalysis& out, const SourceManager& sm, AstContext& ast, Program& prog,
                          TypeTable& types, const std::vector<std::string>& sys_module_dirs,
                          const std::string& main_file);

int run_driver(int argc, char** argv, const TargetDesc& target, EditorAnalysis* editor_out) {
  Options o;
  o.triple = target.triple;
  o.cpu = target.cpu;
  o.features = target.features;
  o.pic = target.pic_by_default;
  o.sys_module_dirs = default_sys_module_dirs(argc > 0 ? argv[0] : "");
  bool cpu_given = false, features_given = false;

  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto need = [&](const char* what) -> std::string {
      if (i + 1 >= argc) {
        std::cerr << target.tool_name << ": missing argument for " << what << "\n";
        std::exit(2);
      }
      return argv[++i];
    };
    if (a == "-h" || a == "--help") {
      usage(target, std::cout);
      return 0;
    } else if (a == "--version") {
      std::cout << target.tool_name << " " << OJAY_VERSION << " (Jai frontend, LLVM backend; target " << target.triple
                << ")\n";
      return 0;
    } else if (a == "-o") {
      o.output = need("-o");
    } else if (a == "-c") {
      o.emit = Emit::Object;
    } else if (a == "-S") {
      o.emit = Emit::Assembly;
    } else if (a == "--emit-llvm") {
      o.emit = Emit::LLVMIR;
    } else if (a.size() == 3 && a[0] == '-' && a[1] == 'O' && a[2] >= '0' && a[2] <= '3') {
      o.opt_level = a[2] - '0';
    } else if (a == "--target") {
      o.triple = need("--target");
    } else if (a == "--cpu") {
      o.cpu = need("--cpu");
      cpu_given = true;
    } else if (a == "--features") {
      o.features = need("--features");
      features_given = true;
    } else if (a == "--abi") {
      o.abi = need("--abi");
    } else if (a == "--pic") {
      o.pic = true;
    } else if (a == "--no-pic") {
      o.pic = false;
    } else if (a == "-I") {
      o.import_dirs.push_back(need("-I"));
    } else if (a.rfind("-I", 0) == 0 && a.size() > 2) {
      o.import_dirs.push_back(a.substr(2));
    } else if (a == "--os") {
      std::string v = need("--os");
      if (v == "none") o.os = "";
      else if (v == "freertos") o.os = "FREERTOS";
      else if (v == "zephyr") o.os = "ZEPHYR";
      else {
        std::cerr << target.tool_name << ": unknown --os '" << v << "' (none, freertos, zephyr)\n";
        return 2;
      }
    } else if (a == "--no-bounds-check") {
      o.bounds_checks = false;
    } else if (!a.empty() && a[0] == '-') {
      std::cerr << target.tool_name << ": unknown option '" << a << "' (see --help)\n";
      return 2;
    } else if (o.input.empty()) {
      o.input = a;
    } else {
      std::cerr << target.tool_name << ": only one input file is supported (got '" << o.input << "' and '" << a
                << "')\n";
      return 2;
    }
  }
  if (o.input.empty()) {
    usage(target, std::cerr);
    return 2;
  }
  if (o.output.empty()) o.output = default_output(o);

  // ---------------------------------------------------------------- backend setup
  llvm::InitializeAllTargetInfos();
  llvm::InitializeAllTargets();
  llvm::InitializeAllTargetMCs();
  llvm::InitializeAllAsmPrinters();
  llvm::InitializeAllAsmParsers();

  o.triple = llvm::Triple::normalize(o.triple);
  llvm::Triple triple(o.triple);
  if (!o.os.empty() && (triple.getOS() != llvm::Triple::UnknownOS || !triple.isARM() && !triple.isThumb() && !triple.isRISCV())) {
    std::cerr << target.tool_name << ": --os is for bare-metal targets (the target is " << o.triple << ")\n";
    return 2;
  }
  // Another architecture (--target): its generic CPU, unless --cpu / --features say otherwise.
  if (triple.getArch() != llvm::Triple(llvm::Triple::normalize(target.triple)).getArch()) {
    if (!cpu_given) o.cpu = "generic";
    if (!features_given) o.features = "";
  }
  std::string err;
  const llvm::Target* tgt = llvm::TargetRegistry::lookupTarget(triple, err);
  if (!tgt) {
    std::cerr << target.tool_name << ": unknown target '" << o.triple << "': " << err << "\n";
    return 1;
  }
  llvm::TargetOptions topts;
  topts.MCOptions.ABIName = o.abi;
  if (triple.getEnvironment() == llvm::Triple::EABIHF || triple.getEnvironment() == llvm::Triple::GNUEABIHF)
    topts.FloatABIType = llvm::FloatABI::Hard;
  llvm::Reloc::Model reloc = o.pic ? llvm::Reloc::PIC_ : llvm::Reloc::Static;
  llvm::CodeGenOptLevel cg_level = o.opt_level == 0   ? llvm::CodeGenOptLevel::None
                                   : o.opt_level == 1 ? llvm::CodeGenOptLevel::Less
                                   : o.opt_level == 2 ? llvm::CodeGenOptLevel::Default
                                                      : llvm::CodeGenOptLevel::Aggressive;
  std::unique_ptr<llvm::TargetMachine> tm(
      tgt->createTargetMachine(triple, o.cpu, o.features, topts, reloc, std::nullopt, cg_level));
  if (!tm) {
    std::cerr << target.tool_name << ": could not create target machine for '" << o.triple << "'\n";
    return 1;
  }

  Shared shared{target, tm.get(), triple, o, std::string(llvm::sys::path::parent_path(o.input)), SourceManager(),
                // (The triple's pointer size: --target may name another architecture.)
                std::make_unique<TypeTable>(TargetLayout{triple.isArch64Bit() ? 8 : triple.isArch32Bit() ? 4
                                                                                                         : target.pointer_size})};
  Workspaces workspaces;
  workspaces.shared = &shared;
  Compilation main(shared, o, o.input, 1, workspaces);
  int rc = main.run([&](Loader& l) { l.load_main(o.input); });
  if (editor_out) {  // an editor's check: the main program only
    // The templates nothing instantiated, in the files the editor shows (not
    // the shipped modules' it has not opened), for the names in them.
    auto wanted = [&](SourceLoc loc) {
      while (loc.line != 0 && loc.file < shared.sm.count() && shared.sm.get(loc.file).origin.line != 0)
        loc = shared.sm.get(loc.file).origin;
      if (loc.line == 0 || loc.file >= shared.sm.count()) return false;
      const std::string& path = shared.sm.get(loc.file).path;
      if (path.empty() || path[0] == '<') return false;
      if (g_editor->overlays && g_editor->overlays->count(path)) return true;
      for (const std::string& d : o.sys_module_dirs)
        if (path.size() > d.size() && path.compare(0, d.size(), d) == 0 && path[d.size()] == '/') return false;
      return true;
    };
    try {
      if (main.has_sema()) main.sema().check_templates(wanted);
    } catch (...) {  // (whatever went wrong there, the analysis so far stands)
    }
    fill_editor_analysis(*editor_out, shared.sm, main.ast(), main.prog, *shared.types, o.sys_module_dirs,
                         absolute_path(o.input));
    return rc;
  }
  if (rc != 0) return rc;
  // The workspaces the program made (and those they made), each into its own file.
  return workspaces.compile_all();
}


int driver_main(int argc, char** argv, const TargetDesc& target) { return run_driver(argc, argv, target, nullptr); }

const TargetDesc* target_by_arch(const std::string& arch) {
  static const TargetDesc x86_64 = {"ojay-x86_64", "x86_64", "x86_64-pc-linux-gnu", "x86-64", "", 8,
                                    Platform::Linux, true};
  static const TargetDesc arm32 = {"ojay-arm32", "arm32", "thumbv8m.main-none-eabihf", "cortex-m33", "", 4,
                                   Platform::BareMetal, false};
  static const TargetDesc riscv = {"ojay-riscv", "riscv32", "riscv32-unknown-none-elf", "generic-rv32",
                                   "+m,+a,+c,+zicsr,+zifencei", 4, Platform::BareMetal, false};
  if (arch == "x86_64" || arch == "x86-64") return &x86_64;
  if (arch == "arm32" || arch == "arm") return &arm32;
  if (arch == "riscv32" || arch == "riscv") return &riscv;
  return nullptr;
}

EditorAnalysis analyze_for_editor(const std::vector<std::string>& args, const TargetDesc& target,
                                  const std::map<std::string, std::string>& overlays) {
  EditorState state;
  state.overlays = &overlays;
  g_editor = &state;
  std::vector<std::string> owned;
  owned.push_back(target.tool_name);
  owned.insert(owned.end(), args.begin(), args.end());
  std::vector<char*> argv;
  for (auto& a : owned) argv.push_back(a.data());
  argv.push_back(nullptr);
  EditorAnalysis out;
  struct Reset {
    ~Reset() { g_editor = nullptr; }
  } reset;
  run_driver((int)owned.size(), argv.data(), target, &out);
  return out;
}

namespace {

// The signatures of the procedures built into the compiler (as a call may
// be written: parameters `name: type`, with ` = default` where one may be
// left out), for hover and signature help.
struct BuiltinSignature {
  std::vector<std::string> params;
  std::string returns;  // empty: none
};
const BuiltinSignature* builtin_signature(const std::string& name) {
  static const std::map<std::string, BuiltinSignature> table = {
      {"size_of", {{"T: Type"}, "s64"}},
      {"type_of", {{"expression: Any"}, "Type"}},
      {"type_info", {{"T: Type"}, "*Type_Info"}},
      {"is_constant", {{"expression: Any"}, "bool"}},
      {"initializer_of", {{"T: Type"}, "(*T) #no_context"}},
      {"print", {{"format: string", "args: ..Any", "to_standard_error: bool = false"}, ""}},
      {"sprint", {{"format: string", "args: ..Any"}, "string"}},
      {"tprint", {{"format: string", "args: ..Any"}, "string"}},
      {"write_string", {{"s: string", "to_standard_error: bool = false"}, ""}},
      {"alloc", {{"size: s64", "allocator: Allocator = context.allocator"}, "*void"}},
      {"free", {{"memory: *void", "allocator: Allocator = context.allocator"}, ""}},
      {"realloc", {{"memory: *void", "size: s64", "old_size: s64", "allocator: Allocator = context.allocator"}, "*void"}},
      {"New", {{"T: Type", "initialized: bool = true", "allocator: Allocator = context.allocator"}, "*T"}},
      {"NewArray",
       {{"count: s64", "T: Type", "initialized: bool = true", "allocator: Allocator = context.allocator"}, "[] T"}},
      {"array_add", {{"array: *[..] T", "item: T = (a new element)"}, "*T"}},
      {"array_reserve", {{"array: *[..] T", "capacity: s64"}, ""}},
      {"array_free", {{"array: [] T"}, ""}},
      {"array_reset", {{"array: *[..] T"}, ""}},
      {"assert", {{"arg: bool", "message: string = \"\"", "args: ..Any", "loc: Source_Code_Location = #caller_location"}, ""}},
      {"exit", {{"status: s32"}, ""}},
      {"memcpy", {{"dest: *void", "source: *void", "count: s64"}, ""}},
      {"memset", {{"dest: *void", "value: u8", "count: s64"}, ""}},
      {"to_c_string", {{"s: string"}, "*u8"}},
      {"get_command_line_arguments", {{}, "[] string"}},
      {"volatile_load", {{"pointer: *T"}, "T"}},
      {"volatile_store", {{"pointer: *T", "value: T"}, ""}},
      {"sqrt", {{"x: float"}, "float"}},
      {"sin", {{"x: float"}, "float"}},
      {"cos", {{"x: float"}, "float"}},
      {"tan", {{"x: float"}, "float"}},
      {"floor", {{"x: float"}, "float"}},
      {"ceil", {{"x: float"}, "float"}},
      {"round", {{"x: float"}, "float"}},
      {"exp", {{"x: float"}, "float"}},
      {"log", {{"x: float"}, "float"}},
      {"atan2", {{"y: float", "x: float"}, "float"}},
      {"pow", {{"x: float", "y: float"}, "float"}},
  };
  auto it = table.find(name);
  return it == table.end() ? nullptr : &it->second;
}
std::string builtin_signature_text(const std::string& name, const BuiltinSignature& sig) {
  std::string s = name + " :: (";
  for (size_t i = 0; i < sig.params.size(); ++i) s += (i ? ", " : "") + sig.params[i];
  s += ")";
  if (!sig.returns.empty()) s += " -> " + sig.returns;
  return s;
}

// Turns what the check left (the syntax trees, their symbols and types, the
// diagnostics) into an EditorAnalysis.
class EditorIndexer {
 public:
  EditorIndexer(EditorAnalysis& out, const SourceManager& sm, AstContext& ast, Program& prog,
                const std::vector<std::string>& sys_module_dirs, const std::string& main_file)
      : out_(out), sm_(sm), ast_(ast), prog_(prog), sys_module_dirs_(sys_module_dirs), main_file_(main_file) {}

  void run() {
    skip_id_.assign(sm_.count(), false);
    for (const auto& f : prog_.files)
      if (!f.path.empty() && f.path[0] != '<' && sm_.get(f.id).origin.line == 0) {
        paths_[f.id] = f.path;
        out_.files.push_back(f.path);
        if (f.id < skip_id_.size()) skip_id_[f.id] = skip_file(f.path);
      }
    for (const auto& n : ast_.nodes())  // (parameters, by where they are declared: for highlighting)
      if (n->kind == NK::ProcLit && !skip_loc(n->loc))
        for (const Decl* d : static_cast<ProcLit*>(n.get())->params)
          if (!d->names.empty()) param_locs_.insert({d->names[0].loc.file, d->names[0].loc.line, d->names[0].loc.col});
    if (g_editor)
      for (auto& d : g_editor->diagnostics) {
        EditorDiagnostic e;
        e.at = place(d.loc, 0);
        e.error = d.error;
        e.message = d.message;
        out_.diagnostics.push_back(e);
      }
    // Declarations (a hover on a declaration's own name), and the top level.
    for (const auto& sc : prog_.scopes)
      for (auto& [name, sym] : sc->syms) {
        if (!skip_loc(sym->loc)) {
          declaration(sym);
          if (sc->is_module) outline(sym);
        }
        for (Symbol* o : sym->overloads) {
          if (skip_loc(o->loc)) continue;
          declaration(o);
          if (sc->is_module && o != sym) outline(o);
        }
      }
    // Uses: identifiers and members (also in the copies polymorphic instances and macros made).
    for (const auto& n : ast_.nodes()) {
      if (skip_loc(n->loc)) continue;
      if (n->kind == NK::Ident) {
        auto* id = static_cast<Ident*>(n.get());
        if (id->sym && !id->sym->name.empty()) use(id->loc, id->sym->name, id->sym);
      } else if (n->kind == NK::Member) {
        member(static_cast<Member*>(n.get()));
      } else if (n->kind == NK::StructDef) {  // its members' declarations
        auto* sd = static_cast<StructDef*>(n.get());
        if (Type* t = sd->struct_type)
          for (const StructField& f : t->fields) {
            if (f.name.empty() || skip_loc(f.loc)) continue;
            EditorLocation at = place(f.loc, 0, f.name);
            add_ref(at, at, f.name + ": " + type_name(f.type) + "    (a member of " + type_name(t) + ")", kTokProperty);
          }
      } else if (n->kind == NK::EnumDef) {
        auto* ed = static_cast<EnumDef*>(n.get());
        if (ed->type)
          if (const Type* t = ed->type->kind == TypeKind::TypeT && ed->is_const() ? ed->cv.t : nullptr)
            for (const EnumMember& m : t->members) {
              if (skip_loc(m.loc)) continue;
              EditorLocation at = place(m.loc, 0, m.name);
              add_ref(at, at, type_name(t) + "." + m.name + " :: " + int_str(m.value), kTokEnumMember, kModReadonly);
            }
      } else if (n->kind == NK::StructLit) {
        struct_literal_names(static_cast<StructLit*>(n.get()));
      } else if (n->kind == NK::Call) {
        named_arguments(static_cast<Call*>(n.get()));
        argument_hints(static_cast<Call*>(n.get()));
      } else if (n->kind == NK::Decl) {
        type_hints(static_cast<Decl*>(n.get()));
      } else if (n->kind == NK::StaticIf) {
        auto* si = static_cast<StaticIf*>(n.get());
        if (si->taken >= 0 && si->cond && !si->in_template) {
          EditorLocation at = place(leftmost(si->cond)->loc, 0);
          if (!at.file.empty()) add_hint(at, si->taken ? "true:" : "false:", 0, false, true);
        }
      } else if (n->kind == NK::Expansion) {
        macro_expansion(static_cast<MacroExpansion*>(n.get()));
      } else if (n->kind == NK::Insert) {
        auto* ins = static_cast<Insert*>(n.get());
        if (ins->from_code && ins->result) code_insert(ins->loc, print_stmts(ins->result->stmts));
      } else if (n->kind == NK::Directive) {
        auto* d = static_cast<DirectiveExpr*>(n.get());
        if (d->name == "insert" && d->inserted) code_insert(d->loc, print_expr(d->inserted));
      }
    }
    inserted_text();
    finish_hints();
    completion_data();
  }

  // ---------------------------------------------------------------- inlay hints, expansions

  // Hints by place; a type hint lists each type its instances gave (`: s64 | float32`).
  std::map<std::tuple<std::string, uint32_t, uint32_t>, std::pair<EditorHint, std::vector<std::string>>> hints_;
  void add_hint(const EditorLocation& at, const std::string& label, int kind, bool left, bool right) {
    if (at.file.empty() || skip_file(at.file)) return;
    auto key = std::make_tuple(at.file, at.line, at.col);
    auto it = hints_.find(key);
    if (it == hints_.end()) it = hints_.emplace(key, std::make_pair(EditorHint{at, label, kind, left, right},
                                                                     std::vector<std::string>{})).first;
    auto& parts = it->second.second;
    if (std::find(parts.begin(), parts.end(), label) == parts.end()) parts.push_back(label);
  }
  void finish_hints() {
    for (auto& [k, h] : hints_) {
      EditorHint hint = h.first;
      if (hint.kind == 1) {  // (": T" each)
        hint.label = ":";
        for (size_t i = 0; i < h.second.size(); ++i) hint.label += (i ? " |" : "") + h.second[i].substr(1);
      }
      out_.hints.push_back(hint);
    }
  }

  // `x := value`: the type it gets.
  void type_hints(Decl* d) {
    if (d->type_expr || d->values.empty() || d->is_const || d->broken) return;
    for (size_t i = 0; i < d->syms.size() && i < d->names.size(); ++i) {
      Symbol* s = d->syms[i];
      if (!s || !s->type || s->poisoned || s->kind != SymKind::Var) continue;
      EditorLocation at = place(d->names[i].loc, 0, d->names[i].name);
      if (at.file.empty()) continue;
      // (Only where the source infers it: `x := v`, not `x: T` (whose copies, as a macro's parameters, have none).)
      std::string line = sm_.line_text(d->names[i].loc);
      size_t after = line.find_first_not_of(" \t", at.col - 1 + at.len);
      bool inferred = after != std::string::npos && (line.compare(after, 2, ":=") == 0 || line[after] == ',');
      if (!inferred) continue;
      at.col += at.len;
      at.len = 0;
      add_hint(at, ": " + type_name(s->type), 1, false, false);
    }
  }

  // `f(1, "x")`: the names of the parameters literal arguments are for.
  void argument_hints(Call* c) {
    if (!c->callee || c->callee->kind != NK::Ident) return;
    Symbol* s = static_cast<Ident*>(c->callee)->sym;
    if (!s || !s->proc || s->proc->params.size() < 2) return;
    size_t pos = 0;
    for (const Arg& a : c->args) {
      if (!a.name.empty() || a.spread) break;  // (named ones say it themselves; after them, positions differ)
      if (pos >= s->proc->params.size() || s->proc->params[pos]->is_vararg) break;
      const Decl* d = s->proc->params[pos++];
      if (!a.value || d->names.empty()) continue;
      NK k = a.value->kind;
      bool literal = k == NK::IntLit || k == NK::FloatLit || k == NK::StringLit || k == NK::BoolLit || k == NK::NullLit ||
                     (k == NK::Unary && static_cast<Unary*>(a.value)->operand &&
                      static_cast<Unary*>(a.value)->operand->kind != NK::Ident);
      if (!literal) continue;
      EditorLocation at = place(a.value->loc, 0);
      if (!at.file.empty()) add_hint(at, d->names[0].name + ":", 2, false, true);
    }
  }

  // Where an expression starts (a binary one's location is its operator's).
  static const Expr* leftmost(const Expr* e) {
    for (;;) {
      if (e->kind == NK::Binary && static_cast<const Binary*>(e)->lhs) e = static_cast<const Binary*>(e)->lhs;
      else if (e->kind == NK::Member && static_cast<const Member*>(e)->base) e = static_cast<const Member*>(e)->base;
      else if (e->kind == NK::Call && static_cast<const Call*>(e)->callee) e = static_cast<const Call*>(e)->callee;
      else if (e->kind == NK::Index && static_cast<const Index*>(e)->base) e = static_cast<const Index*>(e)->base;
      else return e;
    }
  }

  // Expansions by place: one entry per place, with each different text (an
  // expansion inside a macro or a polymorphic procedure: one per expansion of that).
  std::map<std::tuple<std::string, uint32_t, uint32_t>, size_t> expansion_at_;
  void add_expansion(const EditorLocation& at, const std::string& title, const std::string& text) {
    if (at.file.empty() || skip_file(at.file)) return;
    auto key = std::make_tuple(at.file, at.line, at.col);
    auto it = expansion_at_.find(key);
    if (it != expansion_at_.end()) {  // (expanded again, by another expansion of the code it is in)
      EditorExpansion& e = out_.expansions[it->second];
      if (e.text != text && e.text.find("\n// ---- and, where expanded again:\n" + text) == std::string::npos)
        e.text += "\n// ---- and, where expanded again:\n" + text;
      return;
    }
    expansion_at_[key] = out_.expansions.size();
    out_.expansions.push_back({at, title, text});
  }

  // A macro's call: the code it expanded to, as checked (its parameters
  // declared with the arguments, then its body).
  void macro_expansion(MacroExpansion* x) {
    ProcLit* m = x->macro;
    if (!m || !x->body) return;
    EditorLocation at = place(x->loc, 0, m->name);
    if (at.file.empty()) at = place(x->loc, 0);
    if (at.file.empty()) return;
    std::string name = m->name.empty() ? "<anonymous>" : m->name;
    add_expansion(at, "macro " + name + ", expanded here (its arguments in place)", print_stmts(x->body->stmts));
  }

  // `#insert` of a Code value: the code it inserted, as checked.
  void code_insert(SourceLoc loc, const std::string& text) {
    EditorLocation at = place(loc, 0);
    if (at.file.empty()) return;
    std::string line = sm_.line_text(loc);
    if (at.col >= 1 && line.compare(at.col - 1, 7, "#insert") == 0) at.len = 7;
    add_expansion(at, "what #insert inserts here", text);
  }

  // `#insert` of a string, and the build strings of add_build_string: the text, where it went.
  void inserted_text() {
    for (uint32_t id = 0; id < sm_.count(); ++id) {
      const auto& f = sm_.get(id);
      if (f.origin.line == 0) continue;
      EditorLocation at = place(f.origin, 0);
      if (at.file.empty()) continue;
      std::string line = sm_.line_text(f.origin);
      if (line.compare(at.col - 1, 7, "#insert") == 0) at.len = 7;
      add_expansion(at, f.path.rfind("<build string", 0) == 0 ? "the build string (add_build_string)"
                                                              : "what #insert inserts here",
                    f.text);
    }
  }

 private:
  EditorAnalysis& out_;
  const SourceManager& sm_;
  AstContext& ast_;
  Program& prog_;
  const std::vector<std::string>& sys_module_dirs_;
  std::string main_file_;
  std::map<uint32_t, std::string> paths_;  // the program's files by id
  std::vector<bool> skip_id_;
  std::set<std::tuple<std::string, uint32_t, uint32_t>> seen_refs_, seen_outline_;

  bool is_sys_module(const std::string& path) const {
    for (const std::string& d : sys_module_dirs_) {
      if (path.size() > d.size() && path.compare(0, d.size(), d) == 0 && path[d.size()] == '/') return true;
    }
    return false;
  }

  // Skip per-node refs/symbols/hints/procs for unopened files under lib/ojay/modules
  // so importing large bindings (SDL3, GL, Vulkan) keeps ojay-lsp fast.
  bool skip_file(const std::string& path) const {
    if (!is_sys_module(path)) return false;
    if (path == main_file_) return false;
    if (g_editor && g_editor->overlays && g_editor->overlays->count(path)) return false;
    return true;
  }

  bool skip_loc(SourceLoc loc) const {
    return loc.file < skip_id_.size() && skip_id_[loc.file];
  }

  // Where `loc` is in a file of the program (text made by #insert: where it
  // was inserted). With a name, the location is checked against the text
  // (and moved past a '$', '`' or '.' before it); empty if it does not match.
  EditorLocation place(SourceLoc loc, uint32_t len, const std::string& name = "") {
    EditorLocation r;
    while (loc.line != 0 && loc.file < sm_.count() && sm_.get(loc.file).origin.line != 0) {
      loc = sm_.get(loc.file).origin;
      if (!name.empty()) return r;  // (a name inside inserted text has no place of its own)
    }
    auto it = paths_.find(loc.file);
    if (loc.line == 0 || it == paths_.end()) return r;
    if (!name.empty()) {
      std::string line = sm_.line_text(loc);
      uint32_t col = loc.col;
      auto is_id = [](unsigned char ch) { return std::isalnum(ch) || ch == '_' || ch >= 0x80; };
      auto at = [&](uint32_t c) {
        if (c < 1 || c - 1 + name.size() > line.size()) return false;
        if (line.compare(c - 1, name.size(), name) != 0) return false;
        size_t after = c - 1 + name.size();
        return after >= line.size() || !is_id((unsigned char)line[after]);
      };
      if (!at(col)) {
        if (at(col + 1)) col += 1;
        else return r;
      }
      loc.col = col;
      len = (uint32_t)name.size();
    }
    r.file = it->second;
    r.line = loc.line;
    r.col = loc.col;
    r.len = len;
    return r;
  }

  void add_ref(const EditorLocation& at, const EditorLocation& def, std::string hover, int token = -1, int mods = 0) {
    if (at.file.empty() || skip_file(at.file)) return;
    if (!seen_refs_.insert({at.file, at.line, at.col}).second) return;
    if (at.file == def.file && at.line == def.line && at.col == def.col) mods |= kModDeclaration;
    if (def.file.empty() || is_sys_module(def.file)) mods |= kModDefaultLibrary;  // (built in, or shipped module)
    out_.refs.push_back({at, def, std::move(hover), token, mods});
  }

  std::set<std::tuple<uint32_t, uint32_t, uint32_t>> param_locs_;

  // How a name of symbol s is highlighted.
  std::pair<int, int> token_of(const Symbol* s) {
    switch (s->kind) {
      case SymKind::Module: case SymKind::Library: return {kTokNamespace, 0};
      case SymKind::Type: {
        const Type* t = s->cv.t;
        if (t && t->kind == TypeKind::Struct && t->name == s->name) return {kTokStruct, 0};
        if (t && t->kind == TypeKind::Enum && t->name == s->name) return {kTokEnum, 0};
        return {kTokType, 0};
      }
      case SymKind::PolyStruct: return {kTokStruct, 0};
      case SymKind::Proc: case SymKind::PolyProc:
        return {s->proc && s->proc->is_macro ? kTokMacro : kTokFunction, 0};
      case SymKind::Builtin: return {kTokFunction, kModDefaultLibrary};
      case SymKind::Const: return {kTokVariable, kModReadonly};
      case SymKind::Var:
        return {param_locs_.count({s->loc.file, s->loc.line, s->loc.col}) ? kTokParameter : kTokVariable, 0};
    }
    return {kTokVariable, 0};
  }

  void declaration(Symbol* s) {
    if (!s || s->name.empty()) return;
    EditorLocation at = place(s->loc, 0, s->name);
    auto [tok, mods] = token_of(s);
    add_ref(at, at, describe(s), tok, mods);
  }

  void use(SourceLoc loc, const std::string& name, Symbol* s) {
    EditorLocation at = place(loc, 0, name);
    if (at.file.empty()) return;
    auto [tok, mods] = token_of(s);
    add_ref(at, s->kind == SymKind::Builtin ? EditorLocation{} : place(s->loc, 0, s->name), describe(s), tok, mods);
  }

  void member(Member* m) {
    if (m->mkind == MemberKind::Field && m->base && m->base->type) {
      Type* t = m->base->type;
      if (m->through_pointer && t->is_pointer()) t = t->elem;
      const StructField* f = nullptr;
      Type* owner = nullptr;
      for (int i : m->field_path) {
        t = const_cast<Type*>(t->underlying());
        if (t->kind != TypeKind::Struct || i < 0 || (size_t)i >= t->fields.size()) return;
        owner = t;
        f = &t->fields[(size_t)i];
        t = f->type;
      }
      if (!f || f->name != m->name) return;
      add_ref(place(m->name_loc, 0, m->name), place(f->loc, 0, f->name),
              f->name + ": " + type_name(f->type) + "    (a member of " + type_name(owner) + ")", kTokProperty);
    } else if (m->mkind == MemberKind::EnumValue && m->type) {
      const Type* et = m->type->underlying();
      for (const EnumMember& em : et->members)
        if (em.name == m->name) {
          add_ref(place(m->name_loc, 0, m->name), place(em.loc, 0, em.name),
                  type_name(m->type) + "." + em.name + " :: " + int_str(em.value), kTokEnumMember, kModReadonly);
          return;
        }
    }
  }

  // `S.{x = 1}`: the member each name sets.
  void struct_literal_names(StructLit* sl) {
    if (!sl->type) return;
    const Type* t = sl->type->underlying();
    if (t->kind != TypeKind::Struct) return;
    for (const Arg& a : sl->args) {
      if (a.name.empty()) continue;
      for (const StructField& f : t->fields)
        if (f.name == a.name) {
          add_ref(place(a.name_loc, 0, a.name), place(f.loc, 0, f.name),
                  f.name + ": " + type_name(f.type) + "    (a member of " + type_name(sl->type) + ")", kTokProperty);
          break;
        }
    }
  }

  // `f(a = 1)`: the parameter each name gives.
  void named_arguments(Call* c) {
    if (!c->callee || c->callee->kind != NK::Ident) return;
    Symbol* s = static_cast<Ident*>(c->callee)->sym;
    if (!s || !s->proc) return;
    for (const Arg& a : c->args) {
      if (a.name.empty()) continue;
      for (size_t i = 0; i < s->proc->params.size(); ++i) {
        const Decl* d = s->proc->params[i];
        if (d->names.empty() || d->names[0].name != a.name) continue;
        std::string t = s->type && i < s->type->params.size() ? type_name(s->type->params[i]) : "?";
        add_ref(place(a.name_loc, 0, a.name), place(d->names[0].loc, 0, a.name),
                a.name + ": " + t + "    (a parameter of " + s->name + ")", kTokParameter);
        break;
      }
    }
  }

  // ---------------------------------------------------------------- completion data

  std::map<const Type*, int> type_ids_;
  std::map<const Scope*, int> module_ids_;

  static int completion_kind(const Symbol* s) {
    switch (s->kind) {
      case SymKind::Proc: case SymKind::PolyProc: case SymKind::Builtin: return 3;  // Function
      case SymKind::Var: return 6;                                                   // Variable
      case SymKind::Const: return 21;                                                // Constant
      case SymKind::Module: case SymKind::Library: return 9;                         // Module
      case SymKind::PolyStruct: return 22;                                           // Struct
      case SymKind::Type: {
        const Type* t = s->cv.t;
        return t && t->kind == TypeKind::Enum ? 13 : t && t->kind == TypeKind::Struct ? 22 : 25;
      }
    }
    return 6;
  }

  // The types table entry for values of type t (a pointer: what it points to).
  int type_id(const Type* t) {
    if (!t) return -1;
    t = t->underlying();
    if (t->kind == TypeKind::Pointer && t->elem) t = t->elem->underlying();
    switch (t->kind) {
      case TypeKind::Struct: case TypeKind::Enum: case TypeKind::Array: case TypeKind::String: case TypeKind::Any:
        break;
      default: return -1;
    }
    auto it = type_ids_.find(t);
    if (it != type_ids_.end()) return it->second;
    int id = (int)out_.types.size();
    type_ids_[t] = id;
    out_.types.emplace_back();
    EditorType et;
    auto field = [&](const std::string& n, const Type* ft, EditorLocation at = {}) {
      EditorName m;
      m.name = n;
      m.detail = n + ": " + type_name(ft);
      m.kind = 5;  // Field
      m.type = type_id(ft);
      m.at = at;
      et.members.push_back(std::move(m));
    };
    std::function<void(const Type*)> struct_members = [&](const Type* st) {
      for (const StructField& f : st->fields) {
        if (f.anonymous) {  // its members are the struct's
          if (f.type) struct_members(f.type->underlying());
          continue;
        }
        field(f.name, f.type);
        if (f.is_using && f.type) {
          const Type* u = f.type->underlying();
          if (u->kind == TypeKind::Pointer && u->elem) u = u->elem->underlying();
          if (u->kind == TypeKind::Struct) struct_members(u);
        }
      }
      for (const StructConstant& c : st->constants) {
        EditorName m;
        m.name = c.name;
        m.detail = c.name + " :: " + (c.type ? type_name(c.type) : std::string("?"));
        m.kind = 21;  // Constant
        et.members.push_back(std::move(m));
      }
    };
    switch (t->kind) {
      case TypeKind::Struct:
        struct_members(t);
        break;
      case TypeKind::Enum:
        for (const EnumMember& m : t->members) {
          EditorName n;
          n.name = m.name;
          n.detail = type_name(t) + "." + m.name + " :: " + int_str(m.value);
          n.kind = 20;  // EnumMember
          n.type = id;
          et.members.push_back(std::move(n));
        }
        break;
      case TypeKind::Array:
        if (t->array_kind == ArrayKind::Fixed) {
          EditorName n;
          n.name = "count";
          n.detail = "count :: " + std::to_string(t->count);
          n.kind = 21;
          et.members.push_back(std::move(n));
        } else {
          field("count", T().s64);
          field("data", T().pointer_to(t->elem));
          if (t->array_kind == ArrayKind::Dynamic) field("allocated", T().s64);
        }
        et.elem = type_id(t->elem);
        break;
      case TypeKind::String:
        field("count", T().s64);
        field("data", T().pointer_to(T().u8));
        break;
      case TypeKind::Any:
        field("type", T().type_t);
        field("value_pointer", T().void_ptr);
        break;
      default: break;
    }
    out_.types[(size_t)id] = std::move(et);
    return id;
  }

  void add_using_names(std::vector<EditorName>& out, const Scope* sc, bool exported_only) {
    for (const UsingEntry& u : sc->usings) {
      if (exported_only && !u.exported) continue;
      if (u.var && u.var->type) {
        const Type* st = u.var->type->underlying();
        if (st->kind == TypeKind::Pointer && st->elem) st = st->elem->underlying();
        if (st->kind != TypeKind::Struct) continue;
        std::function<void(const Type*)> walk = [&](const Type* t) {
          for (const StructField& f : t->fields) {
            if (f.anonymous) {
              if (f.type) walk(f.type->underlying());
              continue;
            }
            EditorName n;
            n.name = f.name;
            n.detail = f.name + ": " + type_name(f.type);
            if (f.type && f.type->is_proc()) {
              n.kind = 3;  // Function
              n.is_proc = true;
              for (size_t i = 0; i < f.type->params.size(); ++i)
                n.params.push_back((int)i == f.type->vararg ? ".." + type_name(f.type->params[i]->elem)
                                                            : type_name(f.type->params[i]));
            } else {
              n.kind = 5;  // Field
              n.type = type_id(f.type);
            }
            out.push_back(std::move(n));
            if (f.is_using && f.type) {
              const Type* ut = f.type->underlying();
              if (ut->kind == TypeKind::Pointer && ut->elem) ut = ut->elem->underlying();
              if (ut->kind == TypeKind::Struct) walk(ut);
            }
          }
        };
        walk(st);
      } else if (u.enum_type) {
        for (const EnumMember& m : u.enum_type->members) {
          EditorName n;
          n.name = m.name;
          n.detail = type_name(u.enum_type) + "." + m.name + " :: " + int_str(m.value);
          n.kind = 20;  // EnumMember
          out.push_back(std::move(n));
        }
      }
    }
  }

  // The table entry of a module (`M.`): its declarations.
  int module_id(const Scope* sc) {
    if (!sc) return -1;
    auto it = module_ids_.find(sc);
    if (it != module_ids_.end()) return it->second;
    int id = (int)out_.types.size();
    module_ids_[sc] = id;
    out_.types.emplace_back();
    EditorType et;
    for (auto& [name, sym] : sc->syms) add_names(et.members, sym);
    add_using_names(et.members, sc, /*exported_only=*/true);
    out_.types[(size_t)id] = std::move(et);
    return id;
  }

  EditorName name_of(Symbol* s, bool need_at = false) {
    EditorName n;
    n.name = s->name;
    n.detail = describe(s);
    n.kind = completion_kind(s);
    if (need_at) n.at = place(s->loc, 0, s->name);
    if (s->kind == SymKind::Var || s->kind == SymKind::Const) n.type = type_id(s->type);
    else if (s->kind == SymKind::Type && s->cv.t && s->cv.t->kind == TypeKind::Enum) n.type = type_id(s->cv.t);
    else if (s->kind == SymKind::Module) n.type = module_id(s->module_scope);
    if (s->kind == SymKind::Proc && s->proc) {
      n.is_proc = true;
      const Type* t = s->type;
      for (size_t i = 0; i < s->proc->params.size(); ++i) {
        const Decl* d = s->proc->params[i];
        std::string p = d->names.empty() ? std::string("_") : d->names[0].name;
        p += ": ";
        if (t && i < t->params.size()) p += d->is_vararg ? ".." + type_name(t->params[i]->elem) : type_name(t->params[i]);
        if (!d->values.empty()) p += " = ...";
        n.params.push_back(p);
      }
    } else if (s->kind == SymKind::Builtin) {
      if (const BuiltinSignature* sig = builtin_signature(s->name)) {
        n.is_proc = true;
        n.detail = builtin_signature_text(s->name, *sig);
        for (const std::string& p : sig->params) {
          size_t eq = p.find(" = ");
          n.params.push_back(eq == std::string::npos ? p : p.substr(0, eq) + " = ...");
        }
      }
    } else if (s->kind == SymKind::PolyProc && s->proc) {  // (its parameters' types are patterns: their names)
      n.is_proc = true;
      for (const Decl* d : s->proc->params) n.params.push_back(d->names.empty() ? "_" : d->names[0].name);
    }
    return n;
  }

  void add_names(std::vector<EditorName>& out, Symbol* s) {
    if (!s || s->name.empty() || s->poisoned) return;
    if (s->overloads.size() > 1) {
      for (Symbol* o : s->overloads) out.push_back(name_of(o));
    } else {
      out.push_back(name_of(s));
    }
  }

  void completion_data() {
    // The names each unit sees: its own (also its files' #scope_file ones), its imports', the built-in ones.
    std::map<const Scope*, std::vector<const Scope*>> file_scopes;
    for (const auto& sc : prog_.scopes)
      if (sc->is_module && sc->parent && sc->parent->is_module) file_scopes[sc->parent].push_back(sc.get());
    // Only build completion tables for units that have at least one active (non-skipped) file.
    std::set<int> active_units;
    for (const auto& f : prog_.files) {
      auto path = paths_.find(f.id);
      if (path != paths_.end() && !skip_file(path->second)) active_units.insert(f.unit);
    }
    std::map<const Scope*, int> unit_of_scope;
    for (size_t u = 0; u < prog_.modules.size(); ++u) {
      if (!active_units.count((int)u)) continue;
      const Scope* us = prog_.modules[u].scope;
      if (!us) continue;
      auto known = unit_of_scope.find(us);  // (merged instances of a module share it)
      if (known != unit_of_scope.end()) continue;
      unit_of_scope[us] = (int)out_.units.size();
      std::vector<EditorName> names;
      std::set<const Scope*> done;
      auto add_scope = [&](const Scope* sc, bool imported) {
        if (!sc || !done.insert(sc).second) return;
        for (auto& [name, sym] : sc->syms) add_names(names, sym);
        add_using_names(names, sc, /*exported_only=*/imported);
      };
      add_scope(us, false);
      for (const Scope* fs : file_scopes[us]) add_scope(fs, false);
      for (const Scope* im : us->imports) add_scope(im, true);
      for (const Scope* p = us->parent; p; p = p->parent) add_scope(p, false);
      out_.units.push_back(std::move(names));
    }
    for (const auto& f : prog_.files) {
      auto path = paths_.find(f.id);
      if (path == paths_.end() || f.unit < 0 || (size_t)f.unit >= prog_.modules.size()) continue;
      auto u = unit_of_scope.find(prog_.modules[(size_t)f.unit].scope);
      if (u != unit_of_scope.end()) out_.file_unit[path->second] = u->second;
    }
    // Each procedure body with its names (one per body: polymorphic instances share the template's).
    std::map<std::tuple<std::string, uint32_t, uint32_t>, size_t> by_body;
    std::set<std::tuple<std::string, uint32_t, uint32_t, std::string>> seen;
    for (const auto& sc : prog_.scopes) {
      ProcLit* p = sc->proc;
      if (!p || !p->body || sc->is_module || skip_loc(p->body->loc)) continue;
      EditorLocation start = place(p->body->loc, 1), end = place(p->body->end, 1);
      if (start.file.empty() || end.file.empty() || end.file != start.file || skip_file(start.file)) continue;
      auto key = std::make_tuple(start.file, start.line, start.col);
      auto it = by_body.find(key);
      if (it == by_body.end()) {
        it = by_body.emplace(key, out_.procs.size()).first;
        out_.procs.push_back({start, end, {}});
      }
      for (auto& [name, sym] : sc->syms) {
        if (!sym || sym->name.empty() || sym->poisoned) continue;
        EditorName n = name_of(sym, /*need_at=*/true);
        if (n.at.file.empty()) continue;
        if (!seen.insert({n.at.file, n.at.line, n.at.col, n.name}).second) continue;
        out_.procs[it->second].names.push_back(std::move(n));
      }
    }
  }

  TypeTable& T() { return *types_; }
  TypeTable* types_ = nullptr;

 public:
  void set_types(TypeTable* t) { types_ = t; }

 private:
  static std::string int_str(__int128 v) {
    bool neg = v < 0;
    unsigned __int128 u = neg ? -(unsigned __int128)v : (unsigned __int128)v;
    std::string s;
    do {
      s.insert(s.begin(), char('0' + (int)(u % 10)));
      u /= 10;
    } while (u);
    return neg ? "-" + s : s;
  }

  static std::string value_str(const ConstValue& v) {
    switch (v.kind) {
      case ConstValue::Int: return int_str(v.i);
      case ConstValue::Float: {
        std::ostringstream os;
        os << v.f;
        return os.str();
      }
      case ConstValue::Bool: return v.b ? "true" : "false";
      case ConstValue::String: {
        std::string s = v.s.size() > 60 ? v.s.substr(0, 57) + "..." : v.s;
        std::string q = "\"";
        for (char c : s) q += c == '\n' ? std::string("\\n") : c == '"' ? std::string("\\\"") : std::string(1, c);
        return q + "\"";
      }
      case ConstValue::Null: return "null";
      case ConstValue::TypeV: return v.t ? type_name(v.t) : "?";
      default: return "";
    }
  }

  std::string proc_signature(const ProcLit* p, const Type* t) {
    std::string s = "(";
    for (size_t i = 0; i < p->params.size(); ++i) {
      if (i) s += ", ";
      const Decl* d = p->params[i];
      if (d->is_using) s += "using ";
      s += d->names.empty() ? std::string("_") : d->names[0].name;
      s += ": ";
      if (t && i < t->params.size()) s += (d->is_vararg ? ".." + type_name(t->params[i]->elem) : type_name(t->params[i]));
      else s += "?";
    }
    s += ")";
    if (t && !t->returns.empty()) {
      s += " -> ";
      for (size_t i = 0; i < t->returns.size(); ++i) {
        if (i) s += ", ";
        if (i < p->returns.size() && !p->returns[i].name.empty()) s += p->returns[i].name + ": ";
        s += type_name(t->returns[i]);
      }
    }
    if (p->c_call) s += " #c_call";
    if (p->is_foreign) s += " #foreign";
    if (p->is_macro) s += " #expand";
    return s;
  }

  // The declaration's line of source, for symbols the checker did not describe.
  std::string source_line(Symbol* s) {
    std::string line = sm_.line_text(s->loc);
    size_t b = line.find_first_not_of(" \t");
    if (b == std::string::npos) return s->name;
    line = line.substr(b);
    if (line.size() > 120) line = line.substr(0, 117) + "...";
    return line;
  }

  std::string describe(Symbol* s) {
    if (s->state != Symbol::State::Resolved && s->kind != SymKind::Builtin && s->kind != SymKind::Module &&
        !(s->kind == SymKind::Var && s->type))
      return source_line(s);
    switch (s->kind) {
      case SymKind::Var:
        return s->type ? s->name + ": " + type_name(s->type) : source_line(s);
      case SymKind::Const: {
        std::string v = value_str(s->cv);
        std::string t = s->type ? type_name(s->type) : "";
        if (s->type && s->type->is_untyped()) return s->name + " :: " + v;
        return s->name + " : " + t + " : " + (v.empty() ? "..." : v);
      }
      case SymKind::Type: {
        const Type* t = s->cv.t;
        if (!t) return source_line(s);
        if (t->name == s->name) {
          if (t->kind == TypeKind::Struct) return s->name + " :: " + (t->is_union ? "union" : "struct") +
                                                 "    (" + std::to_string(t->size) + " bytes)";
          if (t->kind == TypeKind::Enum) return s->name + " :: enum " + type_name(t->elem);
          if (t->distinct_of) return s->name + " :: #type,distinct " + type_name(t->distinct_of);
        }
        return s->name + " :: " + type_name(t);
      }
      case SymKind::Proc:
        return s->proc ? s->name + " :: " + proc_signature(s->proc, s->type) : source_line(s);
      case SymKind::Module: return s->name + " :: #import (a module)";
      case SymKind::Library: return s->name + " :: " + (s->library && s->library->system ? "#system_library" : "#library") +
                                    (s->library ? " \"" + s->library->lib_name + "\"" : "");
      case SymKind::Builtin:
        if (const BuiltinSignature* sig = builtin_signature(s->name))
          return builtin_signature_text(s->name, *sig) + "    (built in)";
        return s->name + "    (built in)";
      default: return source_line(s);
    }
  }

  void outline(Symbol* s) {
    if (!s || s->name.empty() || s->kind == SymKind::Builtin) return;
    EditorLocation at = place(s->loc, 0, s->name);
    if (at.file.empty() || skip_file(at.file)) return;
    if (!seen_outline_.insert({at.file, at.line, at.col}).second) return;
    EditorSymbol e;
    e.name = s->name;
    e.at = at;
    std::string d = describe(s);
    e.detail = d.rfind(s->name, 0) == 0 ? d.substr(s->name.size()) : d;
    size_t b = e.detail.find_first_not_of(" :");
    e.detail = b == std::string::npos ? "" : e.detail.substr(b);
    switch (s->kind) {
      case SymKind::Proc: case SymKind::PolyProc: e.kind = 12; break;      // Function
      case SymKind::Var: e.kind = 13; break;                              // Variable
      case SymKind::Const: e.kind = 14; break;                            // Constant
      case SymKind::Module: case SymKind::Library: e.kind = 2; break;     // Module
      case SymKind::PolyStruct: e.kind = 23; break;                       // Struct
      case SymKind::Type: {
        const Type* t = s->cv.t;
        e.kind = t && t->kind == TypeKind::Enum ? 10 : t && t->kind == TypeKind::Struct ? 23 : 26;
        if (t && t->name == s->name && t->kind == TypeKind::Struct)
          for (const StructField& f : t->fields) {
            EditorLocation fa = place(f.loc, 0, f.name);
            if (f.name.empty() || fa.file.empty()) continue;
            e.children.push_back({f.name, type_name(f.type), 8, fa, {}});  // Field
          }
        if (t && t->name == s->name && t->kind == TypeKind::Enum)
          for (const EnumMember& m : t->members) {
            EditorLocation ma = place(m.loc, 0, m.name);
            if (!ma.file.empty()) e.children.push_back({m.name, int_str(m.value), 22, ma, {}});  // EnumMember
          }
        break;
      }
      default: e.kind = 13;
    }
    out_.symbols.push_back(std::move(e));
  }
};

}  // namespace

void fill_editor_analysis(EditorAnalysis& out, const SourceManager& sm, AstContext& ast, Program& prog,
                          TypeTable& types, const std::vector<std::string>& sys_module_dirs,
                          const std::string& main_file) {
  EditorIndexer indexer(out, sm, ast, prog, sys_module_dirs, main_file);
  indexer.set_types(&types);
  indexer.run();
}

}  // namespace ojay
