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
  bool bounds_checks = true;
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
     << "  --no-bounds-check   disable array bounds checking\n"
     << "  --version           print version information\n"
     << "  -h, --help          show this help\n";
}

bool file_exists(const std::string& p) { return llvm::sys::fs::exists(p) && !llvm::sys::fs::is_directory(p); }

bool read_file(const std::string& path, std::string& out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  std::ostringstream ss;
  ss << in.rdbuf();
  out = ss.str();
  return true;
}

void print_diagnostic(const SourceManager& sm, SourceLoc loc, const char* kind, const std::string& msg) {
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
  Loader(AstContext& ast, SourceManager& sm, Program& prog, const std::vector<std::string>& import_dirs)
      : ast_(ast), sm_(sm), prog_(prog), import_dirs_(import_dirs) {}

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

 private:
  AstContext& ast_;
  SourceManager& sm_;
  Program& prog_;
  const std::vector<std::string>& import_dirs_;
  std::set<std::string> loaded_;
  std::map<std::string, int> modules_;  // module name -> unit index

  void load_file(const std::string& path, SourceLoc from, int unit) {
    llvm::SmallString<256> abs(path);
    llvm::sys::fs::make_absolute(abs);
    llvm::sys::path::remove_dots(abs, true);
    std::string key(abs);
    if (!loaded_.insert(key).second) return;
    std::string text;
    if (!read_file(path, text)) fail(from, "cannot open file '", path, "'");
    uint32_t id = sm_.add(path, std::move(text));
    prog_.files.push_back({id, unit, key});
    std::vector<Stmt*> stmts = parse_file(ast_, sm_, id);
    std::string dir(llvm::sys::path::parent_path(path));
    scan(stmts, dir, unit);
    auto& tl = prog_.modules[unit].top_level;
    tl.insert(tl.end(), stmts.begin(), stmts.end());
  }

  void scan(const std::vector<Stmt*>& stmts, const std::string& dir, int unit) {
    for (Stmt* s : stmts) {
      if (s->kind == NK::Load) {
        auto* l = static_cast<Load*>(s);
        std::string p = l->path;
        if (!llvm::sys::path::is_absolute(p) && !dir.empty()) p = dir + "/" + p;
        load_file(p, s->loc, unit);
      } else if (s->kind == NK::Import) {
        auto* im = static_cast<Import*>(s);
        im->module_id = import_module(im->module, s->loc, dir);
      } else if (s->kind == NK::Decl) {
        // `Name :: #import "Module";`
        auto* d = static_cast<Decl*>(s);
        if (d->is_const && d->values.size() == 1 && d->values[0]->kind == NK::Directive) {
          auto* de = static_cast<DirectiveExpr*>(d->values[0]);
          if (de->name.rfind("import:", 0) == 0) de->module_id = import_module(de->name.substr(7), de->loc, dir);
        }
      } else if (s->kind == NK::StaticIf) {
        // Imports/loads inside #if blocks are loaded unconditionally; sema only
        // makes the taken branch's imports visible.
        auto* si = static_cast<StaticIf*>(s);
        scan(si->then_s, dir, unit);
        scan(si->else_s, dir, unit);
      }
    }
  }

  int import_module(const std::string& name, SourceLoc loc, const std::string& dir) {
    auto it = modules_.find(name);
    if (it != modules_.end()) return it->second;
    int unit = (int)prog_.modules.size();
    std::vector<std::string> dirs = import_dirs_;
    dirs.insert(dirs.begin(), dir.empty() ? "." : dir + "/modules");
    for (const std::string& d : dirs) {
      std::string a = d + "/" + name + ".jai";
      std::string b = d + "/" + name + "/module.jai";
      std::string found = file_exists(a) ? a : file_exists(b) ? b : "";
      if (found.empty()) continue;
      prog_.modules.push_back({name, ModuleUnit::Kind::File, {}});
      modules_[name] = unit;
      load_file(found, loc, unit);
      return unit;
    }
    // Modules implemented inside the compiler.
    if (name == "Basic" || name == "Math" || name == "Hardware") {  // Hardware: ojay extension
      if (name == "Basic") prog_.import_basic = true;
      if (name == "Math") prog_.import_math = true;
      if (name == "Hardware") prog_.import_hardware = true;
      prog_.modules.push_back({name, ModuleUnit::Kind::Builtin, {}});
      modules_[name] = unit;
      return unit;
    }
    // Modules written in Jai that come with the compiler.
    if (const char* src = embedded_module_source(name)) {
      if (name == "Thread") prog_.uses_threads = true;
      prog_.modules.push_back({name, ModuleUnit::Kind::File, {}});
      modules_[name] = unit;
      uint32_t id = sm_.add("<" + name + ">", src);
      prog_.files.push_back({id, unit, "<" + name + ">"});
      std::vector<Stmt*> stmts = parse_file(ast_, sm_, id);
      scan(stmts, "", unit);
      auto& tl = prog_.modules[unit].top_level;
      tl.insert(tl.end(), stmts.begin(), stmts.end());
      return unit;
    }
    fail(loc, "module \"", name, "\" not found (searched ", dirs.size(), " director",
         dirs.size() == 1 ? "y" : "ies", "; use -I to add more)");
  }
};

// The workspaces made by compiler_create_workspace (ids 2, 3, ...): what
// was added to each and its build options. The driver compiles each after
// the program that made it.
class Workspaces : public WorkspaceHost {
 public:
  struct Entry {
    std::string name, where;
    std::vector<std::pair<bool, std::string>> sources;  // (is a file, path or text)
    std::string output_name, output_path;
    bool compiled = false;
  };
  std::vector<Entry> list;

  int64_t create(const std::string& name, const std::string& where) override {
    list.push_back(Entry{name, where, {}, "", "", false});
    return (int64_t)list.size() + 1;
  }
  std::string add_string(int64_t w, const std::string& text) override {
    return add(w, false, text, "add_build_string");
  }
  std::string add_file(int64_t w, const std::string& path) override {
    if (!file_exists(path)) return "add_build_file: cannot open file '" + path + "'";
    return add(w, true, path, "add_build_file");
  }
  std::string set_option(int64_t w, int option, const std::string& value) override {
    Entry* e = find(w);
    if (!e) return bad(w, "set_build_options");
    if (e->compiled) return compiled(w, "set_build_options");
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
  Entry* find(int64_t w) { return w >= 2 && w - 2 < (int64_t)list.size() ? &list[(size_t)(w - 2)] : nullptr; }

 private:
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

std::string default_output(const Options& o) {
  std::string stem(llvm::sys::path::stem(o.input));
  switch (o.emit) {
    case Emit::Object: return stem + ".o";
    case Emit::Assembly: return stem + ".s";
    case Emit::LLVMIR: return stem + ".ll";
  }
  return stem;
}

// Compiles one program (what `load` loads) into o.output. Returns the exit status.
int compile_program(const Options& o, const TargetDesc& target, llvm::TargetMachine* tm_, const llvm::Triple& triple,
                    const std::function<void(Loader&)>& load, const std::string& module_name, int64_t workspace,
                    Workspaces& workspaces) {
  struct TmRef {
    llvm::TargetMachine* p;
    llvm::TargetMachine* get() const { return p; }
    llvm::TargetMachine* operator->() const { return p; }
  } tm{tm_};
  SourceManager sm;
  AstContext ast;
  Program prog;
  // (The triple's pointer size: --target may name another architecture.)
  TypeTable types(TargetLayout{triple.isArch64Bit() ? 8 : triple.isArch32Bit() ? 4 : target.pointer_size});

  llvm::LLVMContext ctx;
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
  bool llvm_failed = false;
  ctx.setDiagnosticHandler(std::make_unique<DiagHandler>(&llvm_failed, sm));
  std::unique_ptr<llvm::Module> mod;

  // Generating the code and writing the output file. They run after the
  // frontend, or earlier, from a message loop (#run,stallable) that waits for
  // the phases after typechecking.
  bool built = false, written = false;
  auto build = [&] {  // (throws CompileError)
    built = true;
    CodegenOptions copts;
    copts.bounds_checks = o.bounds_checks;
    copts.module_name = module_name;
    copts.abi = o.abi;
    // Match the AAPCS bare-metal ABI used by arm-none-eabi libraries.
    copts.short_enums = target.platform == Platform::BareMetal && (triple.isARM() || triple.isThumb());
    mod = generate_module(ctx, tm->createDataLayout(), o.triple, prog, types, sm, copts);

    // Optimization pipeline.
    llvm::LoopAnalysisManager lam;
    llvm::FunctionAnalysisManager fam;
    llvm::CGSCCAnalysisManager cgam;
    llvm::ModuleAnalysisManager mam;
    llvm::PassBuilder pb(tm.get());
    pb.registerModuleAnalyses(mam);
    pb.registerCGSCCAnalyses(cgam);
    pb.registerFunctionAnalyses(fam);
    pb.registerLoopAnalyses(lam);
    pb.crossRegisterProxies(lam, fam, cgam, mam);
    llvm::OptimizationLevel level = o.opt_level == 0   ? llvm::OptimizationLevel::O0
                                    : o.opt_level == 1 ? llvm::OptimizationLevel::O1
                                    : o.opt_level == 2 ? llvm::OptimizationLevel::O2
                                                       : llvm::OptimizationLevel::O3;
    llvm::ModulePassManager mpm = o.opt_level == 0 ? pb.buildO0DefaultPipeline(level)
                                                   : pb.buildPerModuleDefaultPipeline(level);
    mpm.run(*mod, mam);
  };
  auto write = [&]() -> bool {  // whether the output file was written
    written = true;
    std::error_code ec;
    llvm::raw_fd_ostream os(o.output, ec, o.emit == Emit::Object ? llvm::sys::fs::OF_None : llvm::sys::fs::OF_Text);
    if (ec) {
      std::cerr << target.tool_name << ": cannot write '" << o.output << "': " << ec.message() << "\n";
      return false;
    }
    if (o.emit == Emit::LLVMIR) {
      mod->print(os, nullptr);
      return true;
    }
    llvm::legacy::PassManager pm;
    auto kind = o.emit == Emit::Assembly ? llvm::CodeGenFileType::AssemblyFile : llvm::CodeGenFileType::ObjectFile;
    if (tm->addPassesToEmitFile(pm, os, nullptr, kind)) {
      std::cerr << target.tool_name << ": the target cannot emit this file type\n";
      return false;
    }
    pm.run(*mod);
    if (llvm_failed) {
      os.close();
      llvm::sys::fs::remove(o.output);
      return false;
    }
    return true;
  };

  // ---------------------------------------------------------------- frontend
  bool write_ok = true;
  try {
    Loader loader(ast, sm, prog, o.import_dirs);
    load(loader);
    SemaOptions so;
    llvm::Triple tr(llvm::Triple::normalize(o.triple));
    so.cpu = tr.isX86() ? "X64" : tr.isAArch64() ? "ARM64" : tr.isARM() || tr.isThumb() ? "ARM32"
           : tr.isRISCV() ? "RISCV32" : "X64";
    so.os = tr.isOSLinux() ? "LINUX" : tr.isOSWindows() ? "WINDOWS" : tr.isMacOSX() ? "MACOS" : "NONE";
    so.build_target_code = build;
    so.write_output = [&] { return write_ok = write(); };
    so.output_name = o.output;
    so.workspace = workspace;
    so.workspaces = &workspaces;
    analyze(ast, sm, types, prog, so);
  } catch (const CompileError& e) {
    print_warnings(sm, prog);
    print_error(sm, e);
    return 1;
  }
  print_warnings(sm, prog);

  // ---------------------------------------------------------------- backend
  if (!built) {
    try {
      build();
    } catch (const CompileError& e) {
      print_error(sm, e);
      return 1;
    }
  }
  if (!written) write_ok = write();
  return write_ok ? 0 : 1;
}

}  // namespace

int driver_main(int argc, char** argv, const TargetDesc& target) {
  Options o;
  o.triple = target.triple;
  o.cpu = target.cpu;
  o.features = target.features;
  o.pic = target.pic_by_default;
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

  Workspaces workspaces;
  std::string main_dir(llvm::sys::path::parent_path(o.input));
  int rc = compile_program(o, target, tm.get(), triple, [&](Loader& l) { l.load_main(o.input); }, o.input, 1,
                           workspaces);
  if (rc != 0) return rc;
  // The workspaces the program made (and those they made), each into its own file.
  for (size_t i = 0; i < workspaces.list.size(); ++i) {
    Workspaces::Entry& e = workspaces.list[i];
    e.compiled = true;
    if (e.sources.empty()) continue;  // (nothing was added: no output)
    int64_t id = (int64_t)i + 2;
    Options wo = o;
    std::string name = e.output_name;
    if (name.empty()) name = std::string(llvm::sys::path::stem(o.output)) + "_workspace" + std::to_string(id);
    std::string dir = e.output_path.empty() ? std::string(llvm::sys::path::parent_path(o.output)) : e.output_path;
    wo.output = (dir.empty() ? "" : dir + "/") + name + (o.emit == Emit::Object ? ".o" : o.emit == Emit::Assembly ? ".s" : ".ll");
    std::vector<std::pair<bool, std::string>> sources = e.sources;
    std::string label = e.name.empty() ? std::to_string(id) : e.name;
    std::string where = e.where, wname = e.name;
    rc = compile_program(wo, target, tm.get(), triple,
                         [&](Loader& l) { l.load_workspace(sources, label, main_dir); }, label, id, workspaces);
    if (rc != 0) {
      std::cerr << "note: in workspace " << id << (wname.empty() ? "" : " (\"" + wname + "\")")
                << ", made by compiler_create_workspace at " << where << "\n";
      return rc;
    }
  }
  return 0;
}

}  // namespace ojay
