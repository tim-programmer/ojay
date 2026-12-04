// Compile-time execution (`#run`). See interp.h.
//
// The interpreter follows codegen.cpp closely: the same evaluation order, the
// same integer wrap-around, the same treatment of `it` / `it_index` (re-read
// from memory after each iteration), defers run when their scope is left.
// Where the compiled program would have undefined behaviour (division by zero,
// out-of-range shifts or float-to-int conversions, invalid memory accesses) it
// reports an error instead.
#include "interp.h"

#include <pthread.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <optional>
#include <exception>
#include <map>
#include <set>
#include <unordered_map>

namespace ojay {

namespace {

using u64 = uint64_t;
using i64 = int64_t;

// Compile-time address space. The regions sit where none of the supported
// targets has memory-mapped registers, so a pointer to a fixed address (a
// register block) is never mistaken for compile-time memory. Everything fits
// in 32 bits, as pointers on ARM and RISC-V are 32-bit.
constexpr u64 kTypeBase = 0x6E00'0000;    // Type values: kTypeBase + kTypeStride * (index + 1), where its
constexpr u64 kTypeStride = 128;          //   Type_Info is (filled in when first accessed)
constexpr u64 kProcBase = 0x6F00'0000;    // procedure values: kProcBase + 8 * (index + 1)
constexpr u64 kStaticBase = 0x7000'0000;  // string literals, global variables
constexpr u64 kStaticSize = 16 << 20;
constexpr u64 kStackBase = 0x7100'0000;   // locals and temporaries
constexpr u64 kStackSize = 16 << 20;
constexpr u64 kHeapBase = 0x7200'0000;    // alloc, New, array_add, sprint

int64_t align_up(int64_t v, int64_t a) { return (v + a - 1) / a * a; }

u64 load_u(const uint8_t* p, int64_t n) {
  u64 v = 0;
  std::memcpy(&v, p, (size_t)(n < 8 ? n : 8));  // all targets (and the host) are little-endian
  return v;
}
void store_u(uint8_t* p, int64_t n, u64 v) { std::memcpy(p, &v, (size_t)(n < 8 ? n : 8)); }

u64 trunc_bits(u64 v, int bits) { return bits >= 64 ? v : v & ((u64(1) << bits) - 1); }
u64 sext(u64 v, int bits) {
  if (bits >= 64) return v;
  u64 m = u64(1) << (bits - 1);
  v = trunc_bits(v, bits);
  return (v ^ m) - m;
}

std::string hex(u64 v) {
  char buf[32];
  std::snprintf(buf, sizeof buf, "0x%llx", (unsigned long long)v);
  return buf;
}

// A value in target layout. Small values (scalars, strings, views) are stored
// inline.
class Val {
 public:
  Val() = default;
  explicit Val(int64_t n) { resize(n); }
  void resize(int64_t n) {
    n_ = n;
    if (n > (int64_t)sizeof small_) big_.assign((size_t)n, 0);
    else std::memset(small_, 0, (size_t)n);
  }
  int64_t size() const { return n_; }
  uint8_t* data() { return n_ > (int64_t)sizeof small_ ? big_.data() : small_; }
  const uint8_t* data() const { return n_ > (int64_t)sizeof small_ ? big_.data() : small_; }

 private:
  int64_t n_ = 0;
  alignas(8) uint8_t small_[32];
  std::vector<uint8_t> big_;
};

struct Region {
  const char* name;
  u64 base;
  u64 limit;
  std::vector<uint8_t> bytes;
};

enum class Flow { Normal, Break, Continue, Return };

// Thrown when a break, continue or return leaves a macro expansion that is
// part of an expression: it is caught by the statement being executed, which
// then passes the flow on as usual (running defers on the way).
struct FlowEscape {
  Flow flow;
};

struct Frame {
  ProcLit* proc = nullptr;  // null for the #run expression itself
  SourceLoc call_loc;
  std::vector<u64> vars;  // addresses of the locals, by Symbol::interp_slot (0: not declared yet)
  std::vector<Stmt*> defers;  // of the open scopes, innermost last
  Val ret;
};

// Runs f on a thread with a large stack (deep recursion in interpreted code
// recurses in the interpreter), unless already on one.
thread_local bool on_big_stack = false;

template <typename F>
void with_big_stack(F& f) {
  if (on_big_stack) return f();
  struct Ctx {
    F* f;
    std::exception_ptr ex;
  } ctx{&f, nullptr};
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, size_t(1) << 29);
  pthread_t th;
  void* (*tramp)(void*) = [](void* p) -> void* {
    auto* c = static_cast<Ctx*>(p);
    on_big_stack = true;
    try {
      (*c->f)();
    } catch (...) {
      c->ex = std::current_exception();
    }
    return nullptr;
  };
  int rc = pthread_create(&th, &attr, tramp, &ctx);
  pthread_attr_destroy(&attr);
  if (rc != 0) return f();  // no thread: run here
  pthread_join(th, nullptr);
  if (ctx.ex) std::rethrow_exception(ctx.ex);
}

}  // namespace

struct Interpreter::Impl {
  TypeTable& T;
  const SourceManager& sm;
  InterpHost& host;
  // Type and procedure values are ids; they are the same in every evaluation.
  std::vector<Type*> types;
  std::unordered_map<Type*, u64> type_ids;
  std::vector<ProcLit*> procs;
  std::unordered_map<ProcLit*, u64> proc_ids;
  std::unordered_map<ProcLit*, int> slot_counts;  // locals numbered so far, per procedure
  // Code_Node.ojay_syntax (index + 1): the syntax a node was made from, and
  // the Code value it is part of.
  std::vector<std::pair<Node*, int64_t>> syntax;

  Impl(TypeTable& t, const SourceManager& s, InterpHost& h) : T(t), sm(s), host(h) {}

  u64 type_id(Type* t) {
    auto it = type_ids.find(t);
    if (it != type_ids.end()) return it->second;
    if (kTypeBase + kTypeStride * (types.size() + 2) > kProcBase)
      throw CompileError(SourceLoc{}, "too many distinct types used as values during compile-time execution");
    types.push_back(t);
    return type_ids[t] = kTypeBase + kTypeStride * types.size();
  }
  Type* type_of_id(u64 v) {
    if (v <= kTypeBase || (v - kTypeBase) % kTypeStride || (v - kTypeBase) / kTypeStride > types.size()) return nullptr;
    return types[(v - kTypeBase) / kTypeStride - 1];
  }
  u64 proc_id(ProcLit* p) {
    auto it = proc_ids.find(p);
    if (it != proc_ids.end()) return it->second;
    procs.push_back(p);
    return proc_ids[p] = kProcBase + 8 * procs.size();
  }
  ProcLit* proc_of_id(u64 v) {
    if (v <= kProcBase || (v - kProcBase) % 8 || (v - kProcBase) / 8 > procs.size()) return nullptr;
    return procs[(v - kProcBase) / 8 - 1];
  }
};

namespace {

// One evaluation: its memory, call stack and step count.
class Machine {
 public:
  Machine(Interpreter::Impl& in, SourceLoc run_loc)
      : in_(in), T(in.T), sm_(in.sm), ps_(in.T.target().pointer_size), run_loc_(run_loc) {
    static_ = {"static", kStaticBase, kStaticSize, {}};
    stack_ = {"stack", kStackBase, kStackSize, {}};
    heap_ = {"heap", kHeapBase, (u64)Interpreter::kMemoryLimit, {}};
    static_.bytes.reserve(4096);
    stack_.bytes.reserve(1 << 16);
  }

  ConstValue run(Expr* e, bool want_result) {
    Frame root;
    frames_.push_back(&root);
    ConstValue out;
    try {
      if (!want_result) {
        eval_any(e);
      } else {
        Val v = eval(e);
        baked_.clear();
        out = read_const(v.data(), conc(e->type), "", e->loc);
        baked_.clear();
      }
    } catch (const FlowEscape&) {
      err(e->loc, "internal error: break, continue or return out of a #run expression");
    }
    keep_no_reset_globals(e->loc);
    frames_.pop_back();
    return out;
  }

  // `#no_reset` globals this evaluation used: what it left in them becomes their
  // initial value, for the next #run and in the program.
  void keep_no_reset_globals(SourceLoc loc) {
    for (auto& [s, addr] : globals_) {
      if (!s->decl || !s->decl->no_reset) continue;
      result_name_ = "#no_reset global '" + s->name + "'";
      baked_.clear();
      ConstValue cv = read_const(at(addr, sz(s->type), loc), conc(s->type), "", loc);
      baked_.clear();
      result_name_ = "the result";
      auto* init = in_.host.ast_context().make<DirectiveExpr>(s->decl->loc, "no_reset", nullptr);
      init->type = s->type;
      init->cv = cv;
      s->init = init;
      s->decl->uninit = false;  // (`= ---`: it has a value now)
    }
  }

 private:
  Interpreter::Impl& in_;
  TypeTable& T;
  const SourceManager& sm_;
  int ps_;
  SourceLoc run_loc_;
  std::string result_name_ = "the result";  // read_const's messages: what is being made a constant
  Region static_, stack_, heap_;
  std::vector<uint8_t> typeinfo_;     // the Type_Info of Type values (at kTypeBase), as accessed
  std::vector<bool> typeinfo_done_;   // per kTypeStride block: filled in
  std::map<u64, int64_t> heap_blocks_;  // live allocations: address -> size
  std::map<u64, std::set<u64>> separate_heaps_;  // CREATE_HEAP: the heap's handle -> its live blocks
  // read_const: the objects of the result baked so far, by address and the
  // type they are baked as. A pointer to one of them shares it (so pointers
  // to the same object, and cycles of pointers, survive baking).
  std::map<std::pair<u64, Type*>, std::shared_ptr<std::vector<ConstValue>>> baked_;
  std::unordered_map<const void*, u64> baked_objects_;  // put_const: where each Pointer constant's object is
  std::vector<Frame*> frames_;
  std::vector<Val> args_;  // arguments of the calls being made
  int64_t steps_ = 0;
  Stmt* flow_target_ = nullptr;  // loop targeted by the pending break / continue
  std::unordered_map<Symbol*, u64> globals_;
  std::unordered_map<std::string, u64> strings_;
  std::unordered_map<Type*, Val> defaults_;
  std::unordered_map<Type*, bool> needs_default_;
  u64 context_ = 0;  // address of the current Context (0: the default one, not yet made)
  // Macro expansions being evaluated, innermost last.
  struct ActiveExpansion {
    MacroExpansion* x;
    size_t* defer_mark;  // where the defers of the expansion's top level start
    Val* result;
  };
  std::vector<ActiveExpansion> expansions_;

  // ------------------------------------------------------------------ errors

  static std::string proc_name(const ProcLit* p) {
    return p->name.empty() ? "<anonymous procedure>" : "'" + p->name + "'";
  }

  template <typename... Args>
  [[noreturn, gnu::cold, gnu::noinline]] void err(SourceLoc loc, Args&&... args) {
    std::string msg = cat(std::forward<Args>(args)...);
    // The call stack, innermost first; the middle of a deep one is left out.
    const size_t n = frames_.size() - 1, inner = 10, outer = 4;
    for (size_t k = 0; k < n; ++k) {
      if (n > inner + outer && k == inner) {
        msg += "\n    ... (" + std::to_string(n - inner - outer) + " more calls)";
        k = n - outer - 1;
        continue;
      }
      Frame* f = frames_[n - k];
      msg += "\n    in " + proc_name(f->proc) + ", called at " + sm_.describe(f->call_loc);
    }
    msg += "\n    during compile-time execution (#run at " + sm_.describe(run_loc_) + ")";
    throw CompileError(loc, msg);
  }

  void step(SourceLoc loc) {
    if (++steps_ > Interpreter::kStepLimit)
      err(loc, "compile-time execution took more than ", Interpreter::kStepLimit,
          " steps; is there an infinite loop?");
  }

  // ------------------------------------------------------------------ types

  Type* conc(Type* t) {
    switch (t->kind) {
      case TypeKind::UntypedInt: return T.s64;
      case TypeKind::UntypedFloat: return T.f32;
      case TypeKind::Null: return T.void_ptr;
      default: return t;
    }
  }
  int64_t sz(Type* t) {
    t = conc(t);
    return t->kind == TypeKind::Void ? 0 : t->size;
  }
  int64_t al(Type* t) {
    t = conc(t);
    return t->align < 1 ? 1 : t->align;
  }
  static bool intlike(const Type* t) { return t->kind == TypeKind::Int || t->kind == TypeKind::Enum; }
  static bool ptrlike(const Type* t) {
    return t->kind == TypeKind::Pointer || t->kind == TypeKind::Proc || t->kind == TypeKind::Null ||
           t->kind == TypeKind::TypeT;
  }
  int bits(const Type* t) const {
    if (intlike(t)) return t->bits;
    if (t->kind == TypeKind::Bool) return 8;
    return ps_ * 8;
  }
  static bool sgn(const Type* t) { return intlike(t) && t->is_signed; }
  // Element size for pointer arithmetic (*void steps by bytes).
  int64_t elem_size(Type* ptr) { return ptr->elem->kind == TypeKind::Void ? 1 : sz(ptr->elem); }
  int64_t dyn_allocated_off() const { return align_up(8 + ps_, 8); }
  int64_t dyn_allocator_off() const { return dyn_allocated_off() + 8; }

  int64_t tuple_off(Type* tt, size_t index) {
    int64_t off = 0;
    for (size_t i = 0;; ++i) {
      off = align_up(off, al(tt->elems[i]));
      if (i == index) return off;
      off += sz(tt->elems[i]);
    }
  }

  // ------------------------------------------------------------------ memory

  u64 alloc(Region& r, int64_t size, int64_t align, SourceLoc loc) {
    u64 off = (u64)align_up((int64_t)r.bytes.size(), align);
    if (size < 0 || off + (u64)size > r.limit) {
      if (&r == &stack_) err(loc, "stack overflow during compile-time execution (more than ", kStackSize >> 20,
                             " MB of locals; is the recursion too deep?)");
      if (&r == &heap_) err(loc, "compile-time execution ran out of memory (allocating ", size,
                            " bytes; the limit is ", Interpreter::kMemoryLimit >> 20, " MB)");
      err(loc, "compile-time execution ran out of memory for static data");
    }
    r.bytes.resize(off + (u64)size);  // new bytes are zero
    return r.base + off;
  }
  u64 alloc_stack(Type* t, SourceLoc loc) { return alloc(stack_, sz(t), al(t), loc); }
  u64 alloc_var(Symbol* s, SourceLoc loc) { return alloc(stack_, sz(s->type), std::max(al(s->type), s->align), loc); }
  u64 heap_alloc(int64_t size, SourceLoc loc, int64_t align = 16) {
    if (size < 0) err(loc, "cannot allocate a negative number of bytes (", size, ")");
    if (align < 16) align = 16;
    if ((align & (align - 1)) != 0) err(loc, "alignment ", align, " is not a power of two");
    u64 a = alloc(heap_, size > 0 ? size : 1, align, loc);
    heap_blocks_[a] = size;
    return a;
  }
  void heap_free(u64 p, SourceLoc loc) {
    if (p == 0) return;
    auto it = heap_blocks_.find(p);
    if (it == heap_blocks_.end()) err(loc, "free() of ", hex(p), ", which was not returned by alloc");
    heap_blocks_.erase(it);
  }
  // default_allocator_proc on a heap made with CREATE_HEAP (as the runtime's
  // __ojay_heap_call): at compile time a separate heap is a set of blocks of
  // the one compile-time heap, all freed by DESTROY_HEAP. A given region is
  // not used.
  u64 heap_call(i64 mode, i64 size, i64 old_size, u64 old, u64 heap, SourceLoc loc) {
    enum { CREATE_HEAP = 7, DESTROY_HEAP = 8, IS_THIS_YOURS = 9, ALLOCATE_ALIGNED = 12 };
    if (mode == CREATE_HEAP) {
      if (size < 0) return 0;
      u64 h = heap_alloc(16, loc);
      separate_heaps_[h];
      return h;
    }
    if (!heap) return 0;
    auto it = separate_heaps_.find(heap);
    if (it == separate_heaps_.end())
      err(loc, "default_allocator_proc: ", hex(heap), " is not a heap made with CREATE_HEAP (or it was destroyed)");
    auto& blocks = it->second;
    auto own = [&](u64 p, const char* what) {
      if (!blocks.count(p)) err(loc, what, "() of ", hex(p), ", which is not an allocated block of this heap");
    };
    switch (mode) {
      case ALLOCATE: case ALLOCATE_ALIGNED: {
        u64 p = heap_alloc(size, loc, mode == ALLOCATE ? 16 : old_size);
        blocks.insert(p);
        return p;
      }
      case RESIZE: {
        if (old) own(old, "realloc");
        u64 p = heap_realloc(old, size, loc);
        blocks.erase(old);
        blocks.insert(p);
        return p;
      }
      case FREE:
        if (!old) return 0;
        own(old, "free");
        heap_free(old, loc);
        blocks.erase(old);
        return 0;
      case IS_THIS_YOURS: return old && blocks.count(old) ? 1 : 0;
      case DESTROY_HEAP:
        for (u64 p : blocks) heap_free(p, loc);
        separate_heaps_.erase(it);
        heap_free(heap, loc);
        return 0;
    }
    return 0;
  }
  u64 heap_realloc(u64 p, int64_t size, SourceLoc loc) {
    if (p == 0) return heap_alloc(size, loc);
    auto it = heap_blocks_.find(p);
    if (it == heap_blocks_.end()) err(loc, "realloc() of ", hex(p), ", which was not returned by alloc");
    int64_t old = it->second;
    u64 n = heap_alloc(size, loc);
    int64_t keep = old < size ? old : size;
    if (keep > 0) std::memmove(at(n, keep, loc), at(p, keep, loc), (size_t)keep);
    heap_blocks_.erase(p);
    return n;
  }

  // A host pointer to `n` bytes of compile-time memory at address `a`. Valid
  // until the next allocation.
  uint8_t* at(u64 a, int64_t n, SourceLoc loc) {
    u64 off = a - kStackBase;  // most accesses are to locals
    if (off <= stack_.bytes.size() && (u64)n <= stack_.bytes.size() - off) return stack_.bytes.data() + off;
    return at_slow(a, n, loc);
  }
  [[gnu::noinline]] uint8_t* at_slow(u64 a, int64_t n, SourceLoc loc) {
    for (Region* r : {&heap_, &static_})
      if (a >= r->base && a - r->base <= r->bytes.size() && (u64)n <= r->bytes.size() - (a - r->base))
        return r->bytes.data() + (a - r->base);
    if (a > kTypeBase && a < kProcBase) {  // a Type's Type_Info
      u64 block = (a - kTypeBase) / kTypeStride * kTypeStride + kTypeBase;
      if (Type* t = in_.type_of_id(block)) {
        uint8_t* p = type_info_block(block, t, loc);
        Type* st = type_info_struct(t);
        if (a + (u64)n > block + (u64)sz(st))
          err(loc, "invalid memory access at address ", hex(a), " (", n, " bytes, past the end of the ", type_name(st),
              " of ", type_name(t), ": a Type_Info cast to the wrong Type_Info_* struct?)");
        return p + (a - block);
      }
    }
    if (a == 0) err(loc, "null pointer dereference");
    if (a < 4096) err(loc, "invalid memory access at address ", hex(a), " (an offset from a null pointer?)");
    if (in_.proc_of_id(a) || in_.type_of_id(a))
      err(loc, "invalid memory access at address ", hex(a), " (a procedure or Type value used as a pointer)");
    for (Region* r : {&stack_, &heap_, &static_})
      if (a >= r->base && a < r->base + r->limit)
        err(loc, "invalid memory access at address ", hex(a), " (", n, " bytes, outside the allocated ", r->name,
            " memory: a dangling or out-of-bounds pointer)");
    err(loc, "invalid memory access at address ", hex(a),
        ": compile-time code can only use memory it allocated itself (fixed addresses such as memory-mapped "
        "registers do not exist during #run)");
  }

  Val load(u64 a, Type* t, SourceLoc loc) {
    Val v(sz(t));
    if (v.size()) std::memcpy(v.data(), at(a, v.size(), loc), (size_t)v.size());
    return v;
  }
  void store(u64 a, const Val& v, SourceLoc loc) {
    if (v.size()) std::memcpy(at(a, v.size(), loc), v.data(), (size_t)v.size());
  }
  u64 load_ptr(u64 a, SourceLoc loc) { return load_u(at(a, ps_, loc), ps_); }
  i64 load_i64(u64 a, SourceLoc loc) { return (i64)load_u(at(a, 8, loc), 8); }
  void store_ptr(u64 a, u64 v, SourceLoc loc) { store_u(at(a, ps_, loc), ps_, v); }
  void store_i64(u64 a, i64 v, SourceLoc loc) { store_u(at(a, 8, loc), 8, (u64)v); }

  // ------------------------------------------------------------------ runtime type information

  // The Type_Info of t (Type value `id`), laid out as codegen lays it out,
  // filled in the first time it is accessed. Strings and arrays it points to
  // go in static memory.
  uint8_t* type_info_block(u64 id, Type* t, SourceLoc loc) {
    size_t off = (size_t)(id - kTypeBase);
    if (typeinfo_.size() < off + kTypeStride) {
      typeinfo_.resize(off + kTypeStride, 0);
      typeinfo_done_.resize(typeinfo_.size() / kTypeStride, false);
    }
    size_t idx = off / kTypeStride;
    if (!typeinfo_done_[idx]) {
      typeinfo_done_[idx] = true;
      fill_type_info(off, t, loc);
    }
    return typeinfo_.data() + off;
  }

  // Byte offset of member `name` of Type_Info_* struct st (the members of its
  // `using info: Type_Info` included).
  int64_t ti_offset(Type* st, const char* name) {
    for (const StructField& f : st->fields) {
      if (f.name == name) return f.offset;
      if (f.is_using && f.type->kind == TypeKind::Struct)
        for (const StructField& g : f.type->fields)
          if (g.name == name) return f.offset + g.offset;
    }
    throw CompileError(SourceLoc{}, cat("internal error: Type_Info has no member '", name, "'"));
  }

  // A view of `n` elements of `esz` bytes in static memory; returns its data address.
  // A [] string of `notes` in static memory: (count, data).
  std::pair<int64_t, u64> ti_strings(const std::vector<std::string>& notes, SourceLoc loc) {
    int64_t ssz = sz(T.string_t);
    u64 a = ti_array((int64_t)notes.size(), ssz, 8, loc);
    for (size_t i = 0; i < notes.size(); ++i) {
      uint8_t* p = at(a + (u64)((int64_t)i * ssz), ssz, loc);
      store_u(p, 8, notes[i].size());
      store_u(p + 8, ps_, notes[i].empty() ? 0 : intern(notes[i], loc));
    }
    return {(int64_t)notes.size(), a};
  }

  u64 ti_array(int64_t n, int64_t esz, int64_t align, SourceLoc loc) {
    if (n == 0) return 0;
    u64 a = alloc(static_, n * esz, align, loc);
    std::memset(at(a, n * esz, loc), 0, (size_t)(n * esz));
    return a;
  }

  // The Type_Info_* struct of t's Type_Info, and its Type_Info_Tag.
  Type* type_info_struct(Type* t, int64_t* tag = nullptr) {
    const Program::TypeInfoTypes& ti = in_.host.type_info_types();
    t = conc(t);
    Type* st = ti.info;
    int64_t g = 6;  // VOID
    if (t->distinct_of) {
      if (tag) *tag = 15;  // VARIANT
      return ti.variant;
    }
    switch (t->kind) {
      case TypeKind::Int: g = 0; st = ti.integer; break;
      case TypeKind::Float: g = 1; st = ti.float_; break;
      case TypeKind::Bool: g = 2; break;
      case TypeKind::String: g = 3; break;
      case TypeKind::Pointer: case TypeKind::Null: g = 4; st = ti.pointer; break;
      case TypeKind::Proc: g = 5; st = ti.procedure; break;
      case TypeKind::Struct: g = 7; st = ti.struct_; break;
      case TypeKind::Array: g = 8; st = ti.array; break;
      case TypeKind::Any: g = 10; break;
      case TypeKind::Enum: g = 11; st = ti.enum_; break;
      case TypeKind::TypeT: g = 13; break;
      case TypeKind::Code: g = 14; break;
      case TypeKind::OverloadSet: g = 9; st = ti.overload_set; break;
      case TypeKind::PolyVar: g = 12; st = ti.poly_var; break;
      default: break;
    }
    if (tag) *tag = g;
    return st;
  }

  void fill_type_info(size_t off, Type* t, SourceLoc loc) {
    const Program::TypeInfoTypes& ti = in_.host.type_info_types();
    t = conc(t);
    in_.host.prepare_type(t);
    int64_t tag;
    Type* st = type_info_struct(t, &tag);
    if (sz(st) > (int64_t)kTypeStride)
      throw CompileError(loc, cat("internal error: ", type_name(st), " is larger than kTypeStride"));
    // `typeinfo_` may grow (and move) while this is filled in, so write through offsets.
    auto put = [&](const char* name, int64_t n, u64 v) { store_u(typeinfo_.data() + off + ti_offset(st, name), n, v); };
    auto put_view = [&](const char* name, int64_t n, u64 data) {
      put(name, 8, (u64)n);
      store_u(typeinfo_.data() + off + ti_offset(st, name) + 8, ps_, data);
    };
    put("type", 4, (u64)tag);
    put("runtime_size", 8, (t->kind == TypeKind::Void || t->kind == TypeKind::Tuple || t->kind == TypeKind::OverloadSet ||
                            t->kind == TypeKind::PolyVar)
                               ? 0
                               : (u64)sz(t));
    if (t->distinct_of) {  // Type_Info_Variant
      std::string name = type_name(t);
      u64 name_str = intern(name, loc);
      put("name", 8, name.size());
      store_u(typeinfo_.data() + off + ti_offset(st, "name") + 8, ps_, name_str);
      put("variant_of", ps_, in_.type_id(t->distinct_of));
      put("variant_flags", 4, t->isa ? 1 : 0);
      return;
    }
    switch (t->kind) {
      case TypeKind::Int: put("signed", 1, t->is_signed ? 1 : 0); break;
      case TypeKind::Pointer: put("pointer_to", ps_, in_.type_id(t->elem)); break;
      case TypeKind::Null: put("pointer_to", ps_, in_.type_id(T.void_t)); break;
      case TypeKind::Array:
        put("element_type", ps_, in_.type_id(t->elem));
        put("array_type", 4, t->array_kind == ArrayKind::Fixed ? 0 : t->array_kind == ArrayKind::View ? 1 : 2);
        put("array_count", 8, t->array_kind == ArrayKind::Fixed ? (u64)t->count : (u64)-1);
        break;
      case TypeKind::Enum: {
        std::string name = type_name(t);
        u64 name_str = name.empty() ? 0 : intern(name, loc);
        put("name", 8, name.size());
        store_u(typeinfo_.data() + off + ti_offset(st, "name") + 8, ps_, name_str);
        put("internal_type", ps_, in_.type_id(t->elem));
        put("enum_type_flags", 4, t->is_flags ? 1 : 0);
        int64_t n = (int64_t)t->members.size();
        int64_t ssz = sz(T.string_t);
        u64 names = ti_array(n, ssz, 8, loc);
        u64 values = ti_array(n, 8, 8, loc);
        for (int64_t i = 0; i < n; ++i) {
          const EnumMember& m = t->members[(size_t)i];
          u64 s_addr = m.name.empty() ? 0 : intern(m.name, loc);
          uint8_t* p = at(names + (u64)(i * ssz), ssz, loc);
          store_u(p, 8, m.name.size());
          store_u(p + 8, ps_, s_addr);
          store_u(at(values + (u64)(i * 8), 8, loc), 8, (u64)(int64_t)m.value);
        }
        put_view("names", n, names);
        put_view("values", n, values);
        if (!t->struct_notes.empty()) {
          auto [nn, na] = ti_strings(t->struct_notes, loc);
          put_view("notes", nn, na);
        }
        bool member_notes = false;
        for (auto& m : t->members) member_notes |= !m.notes.empty();
        if (member_notes) {
          int64_t vsz = sz(T.array_of(T.string_t, ArrayKind::View));
          u64 per = ti_array(n, vsz, 8, loc);
          for (int64_t i = 0; i < n; ++i) {
            const EnumMember& m = t->members[(size_t)i];
            if (m.notes.empty()) continue;
            auto [nn, na] = ti_strings(m.notes, loc);
            uint8_t* p = at(per + (u64)(i * vsz), vsz, loc);
            store_u(p, 8, (u64)nn);
            store_u(p + 8, ps_, na);
          }
          put_view("member_notes", n, per);
        }
        break;
      }
      case TypeKind::Struct: {
        std::string name = type_name(t);
        u64 name_str = name.empty() ? 0 : intern(name, loc);
        put("name", 8, name.size());
        store_u(typeinfo_.data() + off + ti_offset(st, "name") + 8, ps_, name_str);
        put("textual_flags", 4, (t->is_union ? 0x2 : 0) | (t->no_padding ? 0x4 : 0) | (t->has_align ? 0x10 : 0));
        Type* mt = ti.member;
        // The fields with the constants among them (as codegen lists them).
        struct M { const std::string* name; Type* type; int64_t offset; uint32_t flags; const StructField* f = nullptr; };
        std::vector<M> list;
        size_t k = 0;
        auto consts_before = [&](size_t i) {
          for (; k < t->constants.size() && t->constants[k].field_index <= i; ++k) {
            const StructConstant& c = t->constants[k];
            list.push_back({&c.name, c.type, 0, 0x1u | (c.type->is_proc() ? 0x8u : 0u)});
          }
        };
        for (size_t i = 0; i < t->fields.size(); ++i) {
          consts_before(i);
          const StructField& f = t->fields[i];
          uint32_t flags = (f.is_using ? 0x4 : 0) | (f.anonymous ? 0x100 : 0) | (conc(f.type)->is_proc() ? 0x8 : 0);
          list.push_back({&f.name, f.type, f.offset, flags, &f});
        }
        consts_before(SIZE_MAX);
        int64_t n = (int64_t)list.size();
        int64_t msz = sz(mt);
        u64 members = ti_array(n, msz, mt->align, loc);
        for (int64_t i = 0; i < n; ++i) {
          const M& m = list[(size_t)i];
          u64 s_addr = m.name->empty() ? 0 : intern(*m.name, loc);
          uint8_t* p = at(members + (u64)(i * msz), msz, loc);
          int64_t no = ti_offset(mt, "name");
          store_u(p + no, 8, m.name->size());
          store_u(p + no + 8, ps_, s_addr);
          store_u(p + ti_offset(mt, "type"), ps_, in_.type_id(m.type));
          store_u(p + ti_offset(mt, "offset_in_bytes"), 8, (u64)m.offset);
          store_u(p + ti_offset(mt, "flags"), 4, m.flags);
          if (m.f && !m.f->notes.empty()) {
            auto [nn, na] = ti_strings(m.f->notes, loc);
            store_u(p + ti_offset(mt, "notes"), 8, (u64)nn);
            store_u(p + ti_offset(mt, "notes") + 8, ps_, na);
          }
        }
        put_view("members", n, members);
        if (!t->struct_notes.empty()) {
          auto [nn, na] = ti_strings(t->struct_notes, loc);
          put_view("notes", nn, na);
        }
        if (!t->is_union && !t->is_poly_source)
          if (ProcLit* ip = in_.host.initializer_for(t)) put("initializer", ps_, in_.proc_id(ip));
        if (t->poly_source) {  // an instance of a polymorphic struct: its source and parameters
          put("polymorph_source_struct", ps_, in_.type_id(t->poly_source));
          int64_t np = (int64_t)t->poly_params.size();
          std::vector<int64_t> offs;
          int64_t total = 0, max_align = 1;
          for (auto& pp : t->poly_params) {
            int64_t a = al(pp.type);
            total = (total + a - 1) / a * a;
            offs.push_back(total);
            total += sz(pp.type);
            max_align = std::max(max_align, a);
          }
          u64 storage = ti_array(total, 1, max_align, loc);
          u64 params = ti_array(np, msz, mt->align, loc);
          for (int64_t i = 0; i < np; ++i) {
            const Type::PolyParam& pp = t->poly_params[(size_t)i];
            if (sz(pp.type) > 0) put_const(at(storage + (u64)offs[(size_t)i], sz(pp.type), loc), *pp.value, pp.type, loc);
            uint8_t* p = at(params + (u64)(i * msz), msz, loc);
            int64_t no = ti_offset(mt, "name");
            store_u(p + no, 8, pp.name.size());
            store_u(p + no + 8, ps_, pp.name.empty() ? 0 : intern(pp.name, loc));
            store_u(p + ti_offset(mt, "type"), ps_, in_.type_id(pp.type));
            store_u(p + ti_offset(mt, "offset_in_bytes"), 8, (u64)offs[(size_t)i]);
          }
          put_view("specified_parameters", np, params);
          put_view("constant_storage", total, storage);
        }
        break;
      }
      case TypeKind::Proc: {
        int64_t na = (int64_t)t->params.size(), nr = (int64_t)t->returns.size();
        u64 args = ti_array(na, ps_, ps_, loc);
        u64 rets = ti_array(nr, ps_, ps_, loc);
        for (int64_t i = 0; i < na; ++i) store_u(at(args + (u64)(i * ps_), ps_, loc), ps_, in_.type_id(t->params[(size_t)i]));
        for (int64_t i = 0; i < nr; ++i) store_u(at(rets + (u64)(i * ps_), ps_, loc), ps_, in_.type_id(t->returns[(size_t)i]));
        put_view("argument_types", na, args);
        put_view("return_types", nr, rets);
        put("procedure_flags", 4, (t->c_call ? 1 : 0) | (t->variadic ? 2 : 0));
        break;
      }
      case TypeKind::OverloadSet: {
        int64_t n = (int64_t)t->elems.size();
        u64 es = ti_array(n, ps_, ps_, loc);
        for (int64_t i = 0; i < n; ++i) store_u(at(es + (u64)(i * ps_), ps_, loc), ps_, in_.type_id(t->elems[(size_t)i]));
        put_view("entries", n, es);
        break;
      }
      case TypeKind::PolyVar: {
        u64 s = intern(t->name, loc);
        put("name", 8, t->name.size());
        store_u(typeinfo_.data() + off + ti_offset(st, "name") + 8, ps_, s);
        break;
      }
      default:
        break;
    }
  }

  u64 intern(const std::string& s, SourceLoc loc) {
    auto it = strings_.find(s);
    if (it != strings_.end()) return it->second;
    u64 a = alloc(static_, (int64_t)s.size() + 1, 1, loc);
    if (!s.empty()) std::memcpy(at(a, (int64_t)s.size(), loc), s.data(), s.size());
    return strings_[s] = a;
  }

  // ------------------------------------------------------------------ scalar values

  u64 get_int(const Val& v, Type* t, int64_t off = 0) {
    t = conc(t);
    u64 raw = load_u(v.data() + off, sz(t));
    return sgn(t) ? sext(raw, bits(t)) : raw;
  }
  Val make_int(Type* t, u64 x) {
    t = conc(t);
    Val v(sz(t));
    store_u(v.data(), v.size(), trunc_bits(x, bits(t)));
    return v;
  }
  u64 get_ptr(const Val& v, int64_t off = 0) { return load_u(v.data() + off, ps_); }
  Val make_ptr(u64 p) {
    Val v(ps_);
    store_u(v.data(), ps_, p);
    return v;
  }
  double get_float(const Val& v, Type* t) {
    if (conc(t)->bits == 32) {
      float f;
      std::memcpy(&f, v.data(), 4);
      return f;
    }
    double d;
    std::memcpy(&d, v.data(), 8);
    return d;
  }
  Val make_float(Type* t, double d) {
    Val v(sz(t));
    if (conc(t)->bits == 32) {
      float f = (float)d;
      std::memcpy(v.data(), &f, 4);
    } else {
      std::memcpy(v.data(), &d, 8);
    }
    return v;
  }
  Val make_bool(bool b) {
    Val v(1);
    v.data()[0] = b ? 1 : 0;
    return v;
  }
  bool truth(const Val& v, Type* t) {
    t = conc(t);
    switch (t->kind) {
      case TypeKind::Bool: return v.data()[0] != 0;
      case TypeKind::Float: return get_float(v, t) != 0.0 || std::isnan(get_float(v, t));
      default: return load_u(v.data(), sz(t)) != 0;
    }
  }
  Val make_string(i64 count, u64 data) {
    Val v(sz(T.string_t));
    store_u(v.data(), 8, (u64)count);
    store_u(v.data() + 8, ps_, data);
    return v;
  }
  // A string or array view value: count and data.
  std::pair<i64, u64> view_parts(const Val& v) { return {(i64)load_u(v.data(), 8), load_u(v.data() + 8, ps_)}; }
  std::string read_string(const Val& v, SourceLoc loc) {
    auto [n, data] = view_parts(v);
    if (n < 0) err(loc, "string has a negative count (", n, ")");
    if (n == 0) return "";
    return std::string((const char*)at(data, n, loc), (size_t)n);
  }

  // ------------------------------------------------------------------ constants

  // Writes constant `cv` of type t into a host buffer.
  void put_const(uint8_t* p, const ConstValue& cv, Type* t, SourceLoc loc) {
    t = conc(t);
    switch (cv.kind) {
      case ConstValue::Int:
        if (t->kind == TypeKind::Float) {
          Val f = make_float(t, (double)cv.i);
          std::memcpy(p, f.data(), (size_t)f.size());
        } else if (t->kind == TypeKind::Bool) {
          p[0] = cv.i != 0;
        } else {
          store_u(p, sz(t), (u64)cv.i);
        }
        return;
      case ConstValue::Float:
        if (intlike(t)) {
          store_u(p, sz(t), (u64)(i64)cv.f);
        } else {
          Val f = make_float(t, cv.f);
          std::memcpy(p, f.data(), (size_t)f.size());
        }
        return;
      case ConstValue::Bool: p[0] = cv.b ? 1 : 0; return;
      case ConstValue::String: {
        u64 data = intern(cv.s, loc);
        store_u(p, 8, cv.s.size());
        store_u(p + 8, ps_, data);
        return;
      }
      case ConstValue::Null: store_u(p, ps_, 0); return;
      case ConstValue::Address: store_u(p, intlike(t) ? sz(t) : ps_, (u64)cv.i); return;
      case ConstValue::TypeV: store_u(p, ps_, in_.type_id(cv.t)); return;
      case ConstValue::Code: store_u(p, 8, (u64)cv.i); return;
      case ConstValue::Proc: store_u(p, ps_, in_.proc_id(cv.proc)); return;
      case ConstValue::Pointer: {  // the object, once per machine, in static memory
        if (!cv.elems) {  // a Type_Info (`#run type_info(T)`)
          store_u(p, ps_, in_.type_id(cv.t));
          return;
        }
        auto it = baked_objects_.find(cv.elems.get());
        u64 a;
        if (it != baked_objects_.end()) {
          a = it->second;
        } else {
          a = alloc(static_, sz(cv.t), al(cv.t), loc);
          baked_objects_[cv.elems.get()] = a;
          put_const(at(a, sz(cv.t), loc), (*cv.elems)[0], cv.t, loc);
        }
        store_u(p, ps_, a + (u64)cv.i);
        return;
      }
      case ConstValue::Aggregate: {
        const auto& es = *cv.elems;
        if (es.empty()) return;  // zero value
        if (t->kind == TypeKind::Array && !t->is_fixed_array()) {  // count, data (a dynamic array: allocated 0)
          put_const(p, es[0], T.s64, loc);
          put_const(p + 8, es[1], T.pointer_to(t->elem), loc);
          return;
        }
        if (t->kind == TypeKind::Any) {
          put_const(p, es[0], T.type_t, loc);
          put_const(p + ps_, es[1], T.void_ptr, loc);
          return;
        }
        if (t->is_union) {  // (member index, its value)
          put_const(p, es[1], t->fields[(size_t)es[0].i].type, loc);
          return;
        }
        if (t->is_fixed_array()) {
          for (size_t i = 0; i < es.size(); ++i) put_const(p + (int64_t)i * sz(t->elem), es[i], t->elem, loc);
        } else {
          for (size_t i = 0; i < es.size() && i < t->fields.size(); ++i)
            put_const(p + t->fields[i].offset, es[i], t->fields[i].type, loc);
        }
        return;
      }
      case ConstValue::None: break;
    }
    err(loc, "internal error: constant without a value");
  }
  Val const_val(const ConstValue& cv, Type* t, SourceLoc loc) {
    Val v(sz(t));
    put_const(v.data(), cv, t, loc);
    return v;
  }

  // The result value (in a host buffer) as a constant. `path` names the part
  // being converted, for diagnostics.
  ConstValue read_const(const uint8_t* p, Type* t, const std::string& path, SourceLoc loc) {
    t = conc(t);
    auto where = [&] { return path.empty() ? result_name_ : result_name_ + "'s " + path; };
    switch (t->kind) {
      case TypeKind::Void: return ConstValue{};
      case TypeKind::Bool: return ConstValue::of_bool(p[0] != 0);
      case TypeKind::Int:
      case TypeKind::Enum: {
        u64 raw = load_u(p, sz(t));
        return ConstValue::of_int(sgn(t) ? (__int128)(i64)sext(raw, bits(t)) : (__int128)raw);
      }
      case TypeKind::Float: {
        Val v(sz(t));
        std::memcpy(v.data(), p, (size_t)sz(t));
        return ConstValue::of_float(get_float(v, t));
      }
      case TypeKind::String: {
        i64 n = (i64)load_u(p, 8);
        u64 data = load_u(p + 8, ps_);
        if (n < 0) err(loc, where(), " is a string with a negative count (", n, ")");
        if (n == 0) return ConstValue::of_string("");
        return ConstValue::of_string(std::string((const char*)at(data, n, loc), (size_t)n));
      }
      case TypeKind::TypeT: {
        u64 v = load_u(p, ps_);
        if (v == 0) return ConstValue::null();
        Type* ty = in_.type_of_id(v);
        if (!ty) err(loc, where(), " is not a valid Type value (", hex(v), ")");
        return ConstValue::of_type(ty);
      }
      case TypeKind::Code: return ConstValue::code((__int128)load_u(p, 8));
      case TypeKind::Pointer:
      case TypeKind::Proc: {
        u64 v = load_u(p, ps_);
        if (v == 0) return ConstValue::null();
        if (t->kind == TypeKind::Proc) {
          ProcLit* pl = in_.proc_of_id(v);
          if (!pl) err(loc, where(), " (of type ", type_name(t), ") is not a valid procedure value (", hex(v), ")");
          return ConstValue::procedure(pl);
        }
        // A Type's Type_Info (`#run type_info(T)`): the compiled program's.
        if (Type* ty = in_.type_of_id(v)) {
          ConstValue c;
          c.kind = ConstValue::Pointer;  // without an object: the Type_Info of c.t
          c.t = ty;
          return c;
        }
        if (conc(t->elem)->kind == TypeKind::Void || sz(t->elem) <= 0) return bake_untyped_pointer(v, t, path, loc);
        return bake_pointer(v, conc(t->elem), path, loc);
      }
      case TypeKind::Array: {
        if (t->is_fixed_array()) {
          std::vector<ConstValue> es;
          es.reserve((size_t)t->count);
          for (int64_t i = 0; i < t->count; ++i)
            es.push_back(read_const(p + i * sz(t->elem), t->elem, path + "[" + std::to_string(i) + "]", loc));
          return ConstValue::aggregate(std::move(es));
        }
        // A view or dynamic array: its items become a baked array (a dynamic
        // array owns no memory then: allocated is 0, and growing it copies).
        i64 n = (i64)load_u(p, 8);
        u64 data = load_u(p + 8, ps_);
        if (n < 0) err(loc, where(), " is an array with a negative count (", n, ")");
        if (n == 0 || data == 0) return ConstValue::aggregate({});
        Type* elem = conc(t->elem);
        Type* storage = T.array_of(elem, ArrayKind::Fixed, n);
        in_.host.prepare_type(storage);
        std::vector<ConstValue> es{ConstValue::of_int(n), bake_object(data, storage, 0, path + ".data", loc)};
        return ConstValue::aggregate(std::move(es));
      }
      case TypeKind::Struct: {
        if (t->is_union) {  // through its first member that covers it all (so every byte is kept)
          for (size_t i = 0; i < t->fields.size(); ++i) {
            const StructField& f = t->fields[i];
            if (f.type->kind == TypeKind::Void || sz(f.type) != sz(t)) continue;
            std::string sub = f.name.empty() ? path : (path.empty() ? f.name : path + "." + f.name);
            std::vector<ConstValue> es{ConstValue::of_int((__int128)i), read_const(p, f.type, sub, loc)};
            return ConstValue::aggregate(std::move(es));
          }
          err(loc, where(), " is a union (", type_name(t), ") none of whose members covers all of it, so it "
              "cannot be baked into a #run result");
        }
        std::vector<ConstValue> es;
        es.reserve(t->fields.size());
        for (auto& f : t->fields) {
          std::string sub = f.name.empty() ? path : (path.empty() ? f.name : path + "." + f.name);
          es.push_back(f.type->kind == TypeKind::Void ? ConstValue{} : read_const(p + f.offset, f.type, sub, loc));
        }
        return ConstValue::aggregate(std::move(es));
      }
      case TypeKind::Any: {  // the value it points to is baked
        u64 tv = load_u(p, ps_);
        u64 v = load_u(p + ps_, ps_);
        if (tv == 0 && v == 0) return ConstValue::aggregate({});
        Type* vt = in_.type_of_id(tv);
        if (!vt) err(loc, where(), " is an Any with an invalid type (", hex(tv), ")");
        vt = conc(vt);
        std::vector<ConstValue> es{ConstValue::of_type(vt)};
        if (v == 0 || sz(vt) <= 0) {
          es.push_back(ConstValue::null());
        } else {
          Type* storage = T.array_of(vt, ArrayKind::Fixed, 1);
          in_.host.prepare_type(storage);
          es.push_back(bake_object(v, storage, 0, path + ".value_pointer", loc));
        }
        return ConstValue::aggregate(std::move(es));
      }
      default:
        err(loc, where(), " has type ", type_name(t), ", which cannot be a #run result");
    }
  }

  // A pointer of a #run result to an `elem` at address v: the object it points
  // into is baked with it, as a fixed array: the whole heap block when v points
  // to an item of one (so pointer arithmetic within the block keeps working),
  // else the one item.
  ConstValue bake_pointer(u64 v, Type* elem, const std::string& path, SourceLoc loc) {
    int64_t es = sz(elem);
    u64 base = v;
    int64_t n = 1;
    auto it = heap_blocks_.upper_bound(v);
    if (it != heap_blocks_.begin()) {
      --it;
      int64_t size = it->second;
      if (v < it->first + (u64)size && (v - it->first) % (u64)es == 0 && size % es == 0) {
        base = it->first;
        n = size / es;
      }
    }
    Type* storage = T.array_of(elem, ArrayKind::Fixed, n);
    in_.host.prepare_type(storage);
    return bake_object(base, storage, (int64_t)(v - base), path + ".*", loc);
  }

  // The baked object at `base` (of type `storage`), shared with the other
  // pointers of the result to it: a pointer constant `offset` bytes into it.
  // Its holder is registered before its contents are read, so a pointer back
  // to it (a cycle) refers to it too.
  ConstValue bake_object(u64 base, Type* storage, int64_t offset, const std::string& path, SourceLoc loc) {
    ConstValue c;
    c.kind = ConstValue::Pointer;
    c.t = storage;
    c.i = offset;
    auto key = std::make_pair(base, storage);
    auto it = baked_.find(key);
    if (it != baked_.end()) {
      c.elems = it->second;
      return c;
    }
    auto holder = std::make_shared<std::vector<ConstValue>>(1);
    baked_[key] = holder;
    (*holder)[0] = read_const(at(base, sz(storage), loc), storage, path, loc);
    c.elems = holder;
    return c;
  }

  // A *void (or a pointer to something of no size) in a #run result: it must
  // point into a heap block. When the result also reaches that block through a
  // typed pointer it shares that object; otherwise the block is baked as bytes
  // (pointers stored in it are not followed, so they would be meaningless).
  ConstValue bake_untyped_pointer(u64 v, Type* t, const std::string& path, SourceLoc loc) {
    auto it = heap_blocks_.upper_bound(v);
    if (it == heap_blocks_.begin() || v >= std::prev(it)->first + (u64)std::prev(it)->second)
      err(loc, "the result's ", path.empty() ? "value" : path, " (of type ", type_name(t),
          ") points to data of unknown type outside the heap; a #run "
          "result can only hold such a pointer into memory it allocated");
    --it;
    u64 base = it->first;
    for (auto& [key, holder] : baked_) {
      if (key.first != base) continue;
      ConstValue c;
      c.kind = ConstValue::Pointer;
      c.t = key.second;
      c.i = (int64_t)(v - base);
      c.elems = holder;
      return c;
    }
    int64_t size = it->second > 0 ? it->second : 1;
    Type* storage = T.array_of(T.u8, ArrayKind::Fixed, size);
    in_.host.prepare_type(storage);
    return bake_object(base, storage, (int64_t)(v - base), path + ".*", loc);
  }

  // ------------------------------------------------------------------ Code_Node (module Compiler)
  //
  // compiler_get_nodes: the syntax of a Code value as Code_* structs in this
  // machine's heap; compiler_get_code: such structs back to syntax. Each node
  // records the syntax it was made from (ojay_syntax), so kinds without a
  // node type of their own (.OTHER) go back unchanged.

  enum NodeKind : u64 {
    NK_OTHER = 0, NK_LITERAL, NK_IDENT, NK_UNARY, NK_BINARY, NK_CALL, NK_CAST, NK_BLOCK, NK_DECLARATION, NK_IF,
    NK_WHILE, NK_FOR, NK_RETURN, NK_SUBSCRIPT, NK_IFX, NK_BREAK, NK_CONTINUE, NK_DEFER,
    NK_NOTE, NK_STRUCT, NK_PROCEDURE_HEADER, NK_CASE, NK_DIRECTIVE, NK_PROCEDURE_BODY, NK_TYPE_INST,
    NK_ENUM, NK_USING, NK_PUSH_CONTEXT, NK_COMPOUND, NK_COMMA, NK_REMOVE, NK_ASM,
  };
  // Code_Type_Instantiation.inst_flags, Code_Declaration.flags, Code_Procedure_Header.procedure_flags.
  static constexpr u64 TI_POINTER = 1, TI_VIEW = 2, TI_FIXED = 4, TI_DYNAMIC = 8, TI_PROCEDURE = 0x10, TI_C_CALL = 0x20;
  static constexpr u64 DECL_CONSTANT = 1, DECL_UNINIT = 2, DECL_USING = 4, DECL_VARARGS = 8, DECL_BAKED = 0x10,
                       DECL_AUTO_BAKED = 0x20, DECL_AS = 0x40;
  static constexpr u64 PH_POLY = 1, PH_MACRO = 2, PH_FOREIGN = 4, PH_C_CALL = 8, PH_COMPILER = 0x10,
                       PH_SHORT_LAMBDA = 0x20, PH_INSERT_GENERATOR = 0x40, PH_NO_CALL = 0x80,
                       PH_ENTRY_POINT = 0x100, PH_ELSEWHERE = 0x200;
  // Code_Ident.ident_flags, Code_Directive.directive_flags.
  static constexpr u64 IDENT_POLY = 1, IDENT_INTERFACE = 2, DIR_HOST = 1, DIR_STALLABLE = 2;
  // Code_Struct.struct_flags, Code_Enum.enum_flags.
  static constexpr u64 STRUCT_UNION = 1, ENUM_FLAGS = 1;
  // Type_Info_Tag values of Code_Literal.value_type.
  static constexpr u64 TAG_STRUCT = 7, TAG_ARRAY = 8;
  // Code_If.if_flags, Code_Case.flags.
  static constexpr u64 IF_SWITCH = 1, IF_COMPLETE = 2, IF_STATIC = 4, CASE_THROUGH = 1;
  static constexpr u64 OP_DEREF = 0x120, OP_SPREAD = 0x121;
  static constexpr u64 NODE_BACKTICK = 1;  // Code_Node.node_flags

  Type* node_type(const char* name) { return in_.host.code_node_type(name); }

  // The offset of member `name` of struct t (through `using` / `#as using`
  // members and anonymous structs and unions).
  bool find_field(Type* t, const std::string& name, int64_t* off) {
    for (const StructField& f : t->fields) {
      if (f.name == name) { *off = f.offset; return true; }
      if ((f.is_using || f.anonymous) && conc(f.type)->kind == TypeKind::Struct) {
        int64_t sub;
        if (find_field(conc(f.type), name, &sub)) { *off = f.offset + sub; return true; }
      }
    }
    return false;
  }
  int64_t field(Type* t, const char* name) {
    int64_t off;
    if (!find_field(t, name, &off))
      throw CompileError(SourceLoc{}, cat("internal error: ", t->name, " has no member '", name, "'"));
    return off;
  }
  void put_u(u64 a, Type* t, const char* f, int64_t size, u64 v, SourceLoc loc) {
    store_u(at(a + (u64)field(t, f), size, loc), size, v);
  }
  u64 get_u(u64 a, Type* t, const char* f, int64_t size, SourceLoc loc) {
    return load_u(at(a + (u64)field(t, f), size, loc), size);
  }
  void put_str(u64 a, Type* t, const char* f, const std::string& s, SourceLoc loc) {
    u64 p = a + (u64)field(t, f);
    store_u(at(p, 8, loc), 8, s.size());
    store_u(at(p + 8, ps_, loc), ps_, s.empty() ? 0 : intern(s, loc));
  }
  std::string get_str(u64 a, Type* t, const char* f, SourceLoc loc) {
    u64 p = a + (u64)field(t, f);
    i64 n = (i64)load_u(at(p, 8, loc), 8);
    u64 d = load_u(at(p + 8, ps_, loc), ps_);
    if (n <= 0 || !d) return "";
    return std::string((const char*)at(d, n, loc), (size_t)n);
  }
  // A view member: (count, data) of `n` pointers to the nodes given.
  void put_node_view(u64 a, Type* t, const char* f, const std::vector<u64>& nodes, SourceLoc loc) {
    u64 data = 0;
    if (!nodes.empty()) {
      data = heap_alloc((i64)nodes.size() * ps_, loc, ps_);
      for (size_t i = 0; i < nodes.size(); ++i) store_u(at(data + i * ps_, ps_, loc), ps_, nodes[i]);
    }
    u64 p = a + (u64)field(t, f);
    store_u(at(p, 8, loc), 8, nodes.size());
    store_u(at(p + 8, ps_, loc), ps_, data);
  }

  u64 new_node(const char* type_name_, u64 kind, const Node* src, int64_t code, SourceLoc loc) {
    Type* t = node_type(type_name_);
    u64 a = heap_alloc(sz(t), loc, al(t));
    std::memset(at(a, sz(t), loc), 0, (size_t)sz(t));
    Type* base = node_type("Code_Node");
    put_u(a, base, "kind", sz(conc(field_type(base, "kind"))), kind, loc);
    SourceLoc sl = src ? src->loc : loc;
    put_u(a, base, "l0", 4, sl.line, loc);
    put_u(a, base, "c0", 4, sl.col, loc);
    put_u(a, base, "l1", 4, sl.line, loc);
    put_u(a, base, "c1", 4, sl.col, loc);
    if (src) {
      in_.syntax.push_back({const_cast<Node*>(src), code});
      put_u(a, base, "ojay_syntax", 8, in_.syntax.size(), loc);
      put_typing(a, type_name_, src, loc);
    }
    return a;
  }

  // ---- typed nodes
  //
  // The nodes get `type` (and identifiers `resolved_declaration`) from the
  // checked syntax: for compiler_get_nodes the checked copy of the Code
  // (typed_), for the message loop the program's own syntax (checked_syntax_).

  const InterpHost::TypedCode* typed_ = nullptr;
  bool checked_syntax_ = false;
  std::unordered_map<Symbol*, u64> decl_nodes_;  // one Code_Declaration per declaration

  struct TypingMode {
    Machine& m;
    const InterpHost::TypedCode* typed;
    bool checked;
    TypingMode(Machine& i, const InterpHost::TypedCode* t, bool c) : m(i), typed(i.typed_), checked(i.checked_syntax_) {
      m.typed_ = t;
      m.checked_syntax_ = c;
    }
    ~TypingMode() {
      m.typed_ = typed;
      m.checked_syntax_ = checked;
    }
  };

  // The checked node for syntax `src`, or null.
  const Node* checked_twin(const Node* src) {
    if (checked_syntax_) return src;
    if (!typed_) return nullptr;
    auto it = typed_->twins.find(src);
    return it == typed_->twins.end() ? nullptr : it->second;
  }

  // The type a node reports: untyped constants as the type they default to.
  Type* reported_type(Type* t) {
    if (!t) return nullptr;
    switch (t->kind) {
      case TypeKind::UntypedInt: return in_.T.s64;
      case TypeKind::UntypedFloat: return in_.T.f32;
      case TypeKind::Null: return in_.T.void_ptr;
      case TypeKind::Tuple: return t->elems.empty() ? nullptr : t->elems[0];  // (a call's first value)
      default: return t;
    }
  }

  void put_typing(u64 a, const char* type_name_, const Node* src, SourceLoc loc) {
    const Node* c = checked_twin(src);
    if (!c) return;
    Type* t = nullptr;
    Symbol* sym = nullptr;
    if (c->kind < NK::Block) {
      auto* e = static_cast<const Expr*>(c);
      t = e->type;
      if (!t && typed_) {
        auto r = typed_->replaced.find(e);
        if (r != typed_->replaced.end()) t = r->second;
      }
      if (e->kind == NK::Ident) sym = static_cast<const Ident*>(e)->sym;
    } else if (c->kind == NK::Decl) {
      auto* d = static_cast<const Decl*>(c);
      if (!d->syms.empty() && d->syms[0]) t = d->syms[0]->type;
    }
    t = reported_type(t);
    if (t) put_u(a, node_type("Code_Node"), "type", ps_, in_.type_id(t), loc);
    if (sym && std::strcmp(type_name_, "Code_Ident") == 0)
      put_u(a, node_type("Code_Ident"), "resolved_declaration", ps_, declaration_for(sym, loc), loc);
  }

  // The Code_Declaration of what `s` names (null for built-in names, which
  // have no declaration).
  u64 declaration_for(Symbol* s, SourceLoc loc) {
    auto it = decl_nodes_.find(s);
    if (it != decl_nodes_.end()) return it->second;
    if (!s->decl || s->kind == SymKind::Builtin || s->kind == SymKind::Library || s->kind == SymKind::Module)
      return 0;
    TypingMode mode(*this, nullptr, true);
    return declaration_node(s, loc);
  }
  Type* field_type(Type* t, const char* name) {
    for (const StructField& f : t->fields)
      if (f.name == name) return f.type;
    throw CompileError(SourceLoc{}, cat("internal error: ", t->name, " has no member '", name, "'"));
  }

  static u64 binop_code(BinOp op) {
    switch (op) {
      case BinOp::Add: return '+'; case BinOp::Sub: return '-'; case BinOp::Mul: return '*';
      case BinOp::Div: return '/'; case BinOp::Mod: return '%'; case BinOp::BitAnd: return '&';
      case BinOp::BitOr: return '|'; case BinOp::BitXor: return '^'; case BinOp::Lt: return '<';
      case BinOp::Gt: return '>'; case BinOp::Eq: return 0x100; case BinOp::Ne: return 0x101;
      case BinOp::Le: return 0x102; case BinOp::Ge: return 0x103; case BinOp::LogAnd: return 0x104;
      case BinOp::LogOr: return 0x105; case BinOp::Shl: return 0x106; case BinOp::Shr: return 0x107;
      case BinOp::Rotl: return 0x108; case BinOp::Rotr: return 0x109;
    }
    return 0;
  }
  static bool code_binop(u64 c, BinOp* op) {
    static const std::pair<u64, BinOp> table[] = {
        {'+', BinOp::Add}, {'-', BinOp::Sub}, {'*', BinOp::Mul}, {'/', BinOp::Div}, {'%', BinOp::Mod},
        {'&', BinOp::BitAnd}, {'|', BinOp::BitOr}, {'^', BinOp::BitXor}, {'<', BinOp::Lt}, {'>', BinOp::Gt},
        {0x100, BinOp::Eq}, {0x101, BinOp::Ne}, {0x102, BinOp::Le}, {0x103, BinOp::Ge}, {0x104, BinOp::LogAnd},
        {0x105, BinOp::LogOr}, {0x106, BinOp::Shl}, {0x107, BinOp::Shr},
        {0x108, BinOp::Rotl}, {0x109, BinOp::Rotr}};
    for (auto& [k, v] : table)
      if (k == c) { *op = v; return true; }
    return false;
  }
  static const std::pair<u64, Tok>* assign_table(size_t* n) {
    static const std::pair<u64, Tok> table[] = {
        {'=', Tok::Eq}, {0x110, Tok::PlusEq}, {0x111, Tok::MinusEq}, {0x112, Tok::StarEq}, {0x113, Tok::SlashEq},
        {0x114, Tok::PercentEq}, {0x115, Tok::AmpEq}, {0x116, Tok::PipeEq}, {0x117, Tok::CaretEq},
        {0x118, Tok::ShlEq}, {0x119, Tok::ShrEq}, {0x11A, Tok::RotlEq}, {0x11B, Tok::RotrEq}};
    *n = sizeof table / sizeof table[0];
    return table;
  }

  // `[] Code_Argument` member f of the struct at a, from `args`.
  void put_args(u64 a, Type* t, const char* f, const std::vector<Arg>& in, int64_t code, SourceLoc loc,
                std::vector<u64>* exprs = nullptr) {
    Type* argt = node_type("Code_Argument");
    u64 args = in.empty() ? 0 : heap_alloc((i64)in.size() * sz(argt), loc, al(argt));
    for (size_t i = 0; i < in.size(); ++i) {
      u64 ap = args + i * (u64)sz(argt);
      std::memset(at(ap, sz(argt), loc), 0, (size_t)sz(argt));
      u64 x = expr_nodes(in[i].value, code, loc);
      if (in[i].spread) {  // `..x`: a unary SPREAD
        u64 u = new_node("Code_Unary_Operator", NK_UNARY, nullptr, code, in[i].value->loc);
        Type* ut = node_type("Code_Unary_Operator");
        put_u(u, ut, "operator_type", 4, OP_SPREAD, loc);
        put_u(u, ut, "subexpression", ps_, x, loc);
        put_u(u, node_type("Code_Node"), "type", ps_, get_u(x, node_type("Code_Node"), "type", ps_, loc), loc);
        x = u;
      }
      if (exprs) exprs->push_back(x);
      put_u(ap, argt, "expression", ps_, x, loc);
      if (!in[i].name.empty()) put_u(ap, argt, "name", ps_, ident_node(in[i].name, nullptr, code, in[i].name_loc), loc);
    }
    u64 p = a + (u64)field(t, f);
    store_u(at(p, 8, loc), 8, in.size());
    store_u(at(p + 8, ps_, loc), ps_, args);
  }
  // `[] Code_Argument` member f of the struct at a, as arguments.
  std::vector<Arg> get_args(u64 a, Type* t, const char* f, SourceLoc loc) {
    Type* argt = node_type("Code_Argument");
    u64 p = a + (u64)field(t, f);
    i64 n = (i64)load_u(at(p, 8, loc), 8);
    u64 data = load_u(at(p + 8, ps_, loc), ps_);
    std::vector<Arg> out;
    for (i64 i = 0; i < n; ++i) {
      u64 ap = data + (u64)(i * sz(argt));
      Arg x;
      u64 ex = get_u(ap, argt, "expression", ps_, loc);
      if (ex && is_spread(ex, loc)) {
        x.spread = true;
        ex = get_u(ex, node_type("Code_Unary_Operator"), "subexpression", ps_, loc);
      }
      x.value = need_expr(ex, loc, "Code_Argument.expression");
      u64 nm = get_u(ap, argt, "name", ps_, loc);
      if (nm) {
        x.name = get_str(nm, node_type("Code_Ident"), "name", loc);
        if (x.name.empty()) err(loc, "compiler_get_code: a Code_Argument's name has no name");
        x.name_loc = x.value->loc;
      }
      out.push_back(x);
    }
    return out;
  }
  // Whether node a is `..x` (a Code_Unary_Operator SPREAD).
  bool is_spread(u64 a, SourceLoc loc) {
    return read_node(a, loc).kind == NK_UNARY &&
           get_u(a, node_type("Code_Unary_Operator"), "operator_type", 4, loc) == OP_SPREAD;
  }
  void set_node_flags(u64 a, u64 flags, SourceLoc loc) {
    if (flags) put_u(a, node_type("Code_Node"), "node_flags", 4, get_u(a, node_type("Code_Node"), "node_flags", 4, loc) | flags, loc);
  }
  bool backtick(u64 a, SourceLoc loc) { return get_u(a, node_type("Code_Node"), "node_flags", 4, loc) & NODE_BACKTICK; }
  // The node pointers of `[] *Code_Node` member f of the struct at a.
  std::vector<u64> get_node_view(u64 a, Type* t, const char* f, SourceLoc loc) {
    u64 p = a + (u64)field(t, f);
    i64 n = (i64)load_u(at(p, 8, loc), 8);
    u64 data = load_u(at(p + 8, ps_, loc), ps_);
    std::vector<u64> out;
    for (i64 i = 0; i < n; ++i) out.push_back(load_u(at(data + (u64)(i * ps_), ps_, loc), ps_));
    return out;
  }

  // The directives that are Code_Directive nodes: name, whether it takes an
  // operand, and whether that must be a call.
  struct DirectiveInfo {
    const char* name;
    bool operand;
    bool call;
  };
  static const DirectiveInfo* directive_info(const std::string& name) {
    static const DirectiveInfo table[] = {
        {"run", true, false}, {"insert", true, false}, {"code", true, false}, {"location", true, false},
        {"exists", true, false}, {"procedure_of_call", true, true}, {"bake_arguments", true, true},
        {"bake_constants", true, true}, {"distinct", true, false}, {"isa", true, false},
        {"caller_location", false, false}, {"procedure_name", false, false}, {"this", false, false},
        {"assert", true, false}, {"import", true, false}, {"load", true, false}, {"library", true, false},
        {"system_library", true, false}};
    for (const DirectiveInfo& d : table)
      if (name == d.name) return &d;
    return nullptr;
  }

  // The procedure of `#insert -> T { ... }`, which the parser makes `#run`
  // of a call of a procedure named "#insert"; else null.
  static const ProcLit* insert_generator(const DirectiveExpr* d) {
    if (d->name != "run" || !d->operand || d->operand->kind != NK::Call) return nullptr;
    auto* c = static_cast<const Call*>(d->operand);
    if (!c->args.empty() || !c->callee || c->callee->kind != NK::ProcLit) return nullptr;
    auto* p = static_cast<const ProcLit*>(c->callee);
    return p->name == "#insert" ? p : nullptr;
  }

  u64 directive_node(const std::string& name, const Node* src, u64 operand, int64_t code, SourceLoc loc) {
    const char* tn = name == "insert" ? "Code_Directive_Insert" : name == "assert" ? "Code_Directive_Assert" : "Code_Directive";
    u64 a = new_node(tn, NK_DIRECTIVE, src, code, loc);
    Type* t = node_type("Code_Directive");
    put_str(a, t, "name", name, loc);
    put_u(a, t, "expression", ps_, operand, loc);
    return a;
  }

  // A string Code_Literal (the name in #import "M", #load "f", #library "l").
  u64 string_node(const std::string& text, int64_t code, SourceLoc at) {
    u64 a = new_node("Code_Literal", NK_LITERAL, nullptr, code, at);
    Type* t = node_type("Code_Literal");
    put_u(a, t, "value_type", 4, 3, at);  // STRING
    put_str(a, t, "_string", text, at);
    put_u(a, node_type("Code_Node"), "type", ps_, in_.type_id(in_.T.string_t), at);
    return a;
  }

  u64 ident_node(const std::string& name, const Node* src, int64_t code, SourceLoc loc) {
    u64 a = new_node("Code_Ident", NK_IDENT, src, code, loc);
    put_str(a, node_type("Code_Ident"), "name", name, loc);
    return a;
  }

  // The type a type expression denotes, as a Type_Info pointer (0: not checked).
  u64 denoted_type(const Node* src) {
    const Node* c = checked_twin(src);
    if (!c || c->kind >= NK::Block) return 0;
    auto* e = static_cast<const Expr*>(c);
    return e->cv.kind == ConstValue::TypeV && e->cv.t ? in_.type_id(e->cv.t) : 0;
  }

  // `*T`, `[]T`, `[N]T`, `[..]T` or a procedure type as a Code_Type_Instantiation.
  u64 type_inst_node(const Expr* e, int64_t code, SourceLoc loc) {
    u64 a = new_node("Code_Type_Instantiation", NK_TYPE_INST, e, code, loc);
    Type* t = node_type("Code_Type_Instantiation");
    u64 flags = 0;
    put_u(a, t, "variadic_index", 4, (u64)(uint32_t)-1, loc);
    if (e->kind == NK::PtrType) {
      flags = TI_POINTER;
      put_u(a, t, "pointer_to", ps_, expr_nodes(static_cast<const PtrType*>(e)->elem, code, loc), loc);
    } else if (e->kind == NK::ArrType) {
      auto* at = static_cast<const ArrType*>(e);
      flags = at->akind == ArrayKind::Fixed ? TI_FIXED : at->akind == ArrayKind::View ? TI_VIEW : TI_DYNAMIC;
      put_u(a, t, "array_element_type", ps_, expr_nodes(at->elem, code, loc), loc);
      put_u(a, t, "array_dimension", ps_, expr_nodes(at->count, code, loc), loc);
    } else {
      auto* pt = static_cast<const ProcTypeExpr*>(e);
      flags = TI_PROCEDURE | (pt->c_call ? TI_C_CALL : 0);
      std::vector<u64> params, returns;
      for (const Expr* x : pt->params) params.push_back(expr_nodes(x, code, loc));
      for (const Expr* x : pt->returns) returns.push_back(expr_nodes(x, code, loc));
      put_node_view(a, t, "argument_types", params, loc);
      put_node_view(a, t, "return_types", returns, loc);
      put_u(a, t, "variadic_index", 4, (u64)(uint32_t)pt->vararg, loc);
    }
    put_u(a, t, "inst_flags", 4, flags, loc);
    put_u(a, t, "result", ps_, denoted_type(e), loc);
    return a;
  }

  // A parameter as a Code_Declaration (its flags say using / ..T / $ / $$).
  u64 param_node(const Decl* d, int64_t code, SourceLoc loc) {
    u64 a = new_node("Code_Declaration", NK_DECLARATION, d, code, loc);
    if (const Node* c = checked_twin(d))
      for (Symbol* sym : static_cast<const Decl*>(c)->syms)
        if (sym) decl_nodes_[sym] = a;
    Type* t = node_type("Code_Declaration");
    put_str(a, t, "name", d->names.empty() ? std::string() : d->names[0].name, loc);
    put_u(a, t, "type_inst", ps_, expr_nodes(d->type_expr, code, loc), loc);
    if (!d->values.empty()) put_u(a, t, "expression", ps_, expr_nodes(d->values[0], code, loc), loc);
    put_u(a, t, "flags", 4, (d->is_using ? DECL_USING : 0) | (d->is_vararg ? DECL_VARARGS : 0) |
          (d->is_baked ? DECL_BAKED : 0) | (d->auto_bake ? DECL_AUTO_BAKED : 0), loc);
    return a;
  }

  // The Code_Procedure_Header of procedure p (named `name`), with its body when `with_body`.
  u64 header_node(const ProcLit* p, const std::string& name, int64_t code, SourceLoc loc, bool with_body) {
    u64 h = new_node("Code_Procedure_Header", NK_PROCEDURE_HEADER, p, code, loc);
    Type* ht = node_type("Code_Procedure_Header");
    Type* dt = node_type("Code_Declaration");
    put_str(h, ht, "name", name, loc);
    put_u(h, ht, "procedure_flags", 4, (p->is_poly || p->poly_returns ? PH_POLY : 0) | (p->is_macro ? PH_MACRO : 0) |
          (p->is_foreign ? PH_FOREIGN : 0) | (p->c_call ? PH_C_CALL : 0) | (p->is_compiler ? PH_COMPILER : 0) |
          (p->short_expr ? PH_SHORT_LAMBDA : 0) | (p->no_call ? PH_NO_CALL : 0) |
          (p->entry_point ? PH_ENTRY_POINT : 0) | (p->elsewhere ? PH_ELSEWHERE : 0), loc);
    put_notes(h, ht, "notes", p->notes, loc);
    std::vector<u64> args, rets;
    const Node* twin = checked_twin(p);
    Type* ptype = twin && static_cast<const Expr*>(twin)->type && static_cast<const Expr*>(twin)->type->kind == TypeKind::Proc
                      ? static_cast<const Expr*>(twin)->type : nullptr;
    for (size_t i = 0; i < p->params.size(); ++i) {
      u64 x = param_node(p->params[i], code, loc);
      Type* base = node_type("Code_Node");
      if (ptype && i < ptype->params.size() && !get_u(x, base, "type", ps_, loc))
        put_u(x, base, "type", ps_, in_.type_id(ptype->params[i]), loc);
      args.push_back(x);
    }
    for (size_t i = 0; i < p->returns.size(); ++i) {
      const ReturnSpec& r = p->returns[i];
      u64 x = new_node("Code_Declaration", NK_DECLARATION, nullptr, code, r.loc);
      put_str(x, dt, "name", r.name, loc);
      put_u(x, dt, "type_inst", ps_, expr_nodes(r.type_expr, code, loc), loc);
      if (ptype && i < ptype->returns.size()) put_u(x, node_type("Code_Node"), "type", ps_, in_.type_id(ptype->returns[i]), loc);
      rets.push_back(x);
    }
    put_node_view(h, ht, "arguments", args, loc);
    put_node_view(h, ht, "returns", rets, loc);
    if (with_body && p->short_expr) {  // (a short lambda: a body of `return expression;`)
      u64 b = new_node("Code_Procedure_Body", NK_PROCEDURE_BODY, nullptr, code, p->short_expr->loc);
      Type* bt = node_type("Code_Procedure_Body");
      put_u(b, bt, "header", ps_, h, loc);
      u64 r = new_node("Code_Return", NK_RETURN, nullptr, code, p->short_expr->loc);
      put_node_args(r, node_type("Code_Return"), "arguments_unsorted", {expr_nodes(p->short_expr, code, loc)}, loc);
      put_u(b, bt, "block", ps_, block_node({r}, code, p->short_expr->loc), loc);
      put_u(h, ht, "body_or_null", ps_, b, loc);
    } else if (with_body && p->body) {
      put_u(h, ht, "body_or_null", ps_, body_node(h, p->body, code, loc), loc);
    }
    return h;
  }

  // A Code_Block (made for syntax that has no block of its own) of the nodes given.
  u64 block_node(const std::vector<u64>& statements, int64_t code, SourceLoc at) {
    u64 b = new_node("Code_Block", NK_BLOCK, nullptr, code, at);
    put_node_view(b, node_type("Code_Block"), "statements", statements, at);
    return b;
  }
  // `[] Code_Argument` member f of the struct at a, of the expression nodes given.
  void put_node_args(u64 a, Type* t, const char* f, const std::vector<u64>& exprs, SourceLoc loc) {
    Type* argt = node_type("Code_Argument");
    u64 args = exprs.empty() ? 0 : heap_alloc((i64)exprs.size() * sz(argt), loc, al(argt));
    for (size_t i = 0; i < exprs.size(); ++i) {
      u64 ap = args + i * (u64)sz(argt);
      std::memset(at(ap, sz(argt), loc), 0, (size_t)sz(argt));
      put_u(ap, argt, "expression", ps_, exprs[i], loc);
    }
    u64 p = a + (u64)field(t, f);
    store_u(at(p, 8, loc), 8, exprs.size());
    store_u(at(p + 8, ps_, loc), ps_, args);
  }

  // `struct { ... }` as a Code_Struct.
  u64 struct_node(const StructDef* s, int64_t code, SourceLoc loc) {
    u64 a = new_node("Code_Struct", NK_STRUCT, s, code, loc);
    Type* t = node_type("Code_Struct");
    const Node* twin = checked_twin(s);
    Type* defined = twin ? static_cast<const StructDef*>(twin)->struct_type : nullptr;
    if (defined && s->params.empty() && !defined->is_poly_source)
      put_u(a, t, "defined_type", ps_, in_.type_id(defined), loc);
    put_u(a, t, "struct_flags", 4, s->is_union ? STRUCT_UNION : 0, loc);
    put_notes(a, t, "notes", s->notes, loc);
    if (!s->params.empty()) {
      std::vector<u64> params;
      for (const Decl* d : s->params) params.push_back(param_node(d, code, loc));
      put_u(a, t, "arguments_block", ps_, block_node(params, code, s->loc), loc);
    }
    std::vector<u64> members;
    for (const Decl* d : s->members) members.push_back(stmt_nodes(d, code, loc));
    put_u(a, t, "block", ps_, block_node(members, code, s->loc), loc);
    return a;
  }

  // `enum { ... }` as a Code_Enum.
  u64 enum_node(const EnumDef* e, int64_t code, SourceLoc loc) {
    u64 a = new_node("Code_Enum", NK_ENUM, e, code, loc);
    Type* t = node_type("Code_Enum");
    Type* dt = node_type("Code_Declaration");
    const Node* twin = checked_twin(e);
    Type* defined = twin ? static_cast<const EnumDef*>(twin)->enum_type : nullptr;
    if (defined) put_u(a, t, "defined_type", ps_, in_.type_id(defined), loc);
    put_u(a, t, "internal_type", ps_, expr_nodes(e->base_type, code, loc), loc);
    put_u(a, t, "enum_type_flags", 4, e->is_flags ? ENUM_FLAGS : 0, loc);
    put_notes(a, t, "notes", e->notes, loc);
    std::vector<u64> members;
    for (const EnumMemberDef& m : e->members) {
      u64 x = new_node("Code_Declaration", NK_DECLARATION, nullptr, code, m.loc);
      put_str(x, dt, "name", m.name, loc);
      put_u(x, dt, "expression", ps_, expr_nodes(m.value, code, loc), loc);
      put_u(x, dt, "flags", 4, DECL_CONSTANT, loc);
      put_notes(x, dt, "notes", m.notes, loc);
      if (defined) put_u(x, node_type("Code_Node"), "type", ps_, in_.type_id(defined), loc);
      members.push_back(x);
    }
    put_u(a, t, "block", ps_, block_node(members, code, e->loc), loc);
    return a;
  }

  u64 body_node(u64 header, const Block* body, int64_t code, SourceLoc loc) {
    u64 b = new_node("Code_Procedure_Body", NK_PROCEDURE_BODY, nullptr, code, body->loc);
    Type* bt = node_type("Code_Procedure_Body");
    put_u(b, bt, "header", ps_, header, loc);
    put_u(b, bt, "block", ps_, stmt_nodes(body, code, loc), loc);
    return b;
  }

  u64 expr_nodes(const Expr* e, int64_t code, SourceLoc loc) {
    if (!e) return 0;
    // (Checked syntax: through the conversions the checker inserted.)
    while (e->kind == NK::ImplicitConv || e->kind == NK::TupleGet)
      e = e->kind == NK::ImplicitConv ? static_cast<const ImplicitConv*>(e)->operand
                                      : static_cast<const TupleGet*>(e)->operand;
    switch (e->kind) {
      case NK::IntLit: case NK::FloatLit: case NK::StringLit: case NK::BoolLit: case NK::NullLit: {
        u64 a = new_node("Code_Literal", NK_LITERAL, e, code, loc);
        Type* t = node_type("Code_Literal");
        u64 tag = 0;
        switch (e->kind) {
          case NK::IntLit: tag = 0; put_u(a, t, "_u64", 8, (u64) static_cast<const IntLit*>(e)->value, loc); break;
          case NK::FloatLit: {
            tag = 1;
            double d = static_cast<const FloatLit*>(e)->value;
            u64 bits;
            std::memcpy(&bits, &d, 8);
            put_u(a, t, "_u64", 8, bits, loc);
            break;
          }
          case NK::BoolLit: tag = 2; put_u(a, t, "_u64", 8, static_cast<const BoolLit*>(e)->value ? 1 : 0, loc); break;
          case NK::StringLit: tag = 3; put_str(a, t, "_string", static_cast<const StringLit*>(e)->value, loc); break;
          default: tag = 4; break;  // null
        }
        put_u(a, t, "value_type", 4, tag, loc);
        return a;
      }
      case NK::Ident: {
        auto* id = static_cast<const Ident*>(e);
        u64 a = ident_node(id->name, e, code, loc);
        set_node_flags(a, id->backtick ? NODE_BACKTICK : 0, loc);
        Type* t = node_type("Code_Ident");
        put_u(a, t, "ident_flags", 4, (id->poly ? IDENT_POLY : 0) | (id->constraint_interface ? IDENT_INTERFACE : 0), loc);
        put_u(a, t, "constraint", ps_, expr_nodes(id->constraint, code, loc), loc);
        return a;
      }
      case NK::Unary: {
        auto* u = static_cast<const Unary*>(e);
        u64 op = 0;
        switch (u->op) {
          case UnOp::Neg: op = '-'; break; case UnOp::Plus: op = '+'; break; case UnOp::Not: op = '!'; break;
          case UnOp::BitNot: op = '~'; break; case UnOp::AddrOf: op = '*'; break; case UnOp::Deref: op = OP_DEREF; break;
        }
        u64 a = new_node("Code_Unary_Operator", NK_UNARY, e, code, loc);
        Type* t = node_type("Code_Unary_Operator");
        put_u(a, t, "operator_type", 4, op, loc);
        put_u(a, t, "subexpression", ps_, expr_nodes(u->operand, code, loc), loc);
        return a;
      }
      case NK::Binary: {
        auto* b = static_cast<const Binary*>(e);
        u64 a = new_node("Code_Binary_Operator", NK_BINARY, e, code, loc);
        Type* t = node_type("Code_Binary_Operator");
        put_u(a, t, "operator_type", 4, binop_code(b->op), loc);
        put_u(a, t, "left", ps_, expr_nodes(b->lhs, code, loc), loc);
        put_u(a, t, "right", ps_, expr_nodes(b->rhs, code, loc), loc);
        return a;
      }
      case NK::Member: {
        auto* m = static_cast<const Member*>(e);
        u64 a = new_node("Code_Binary_Operator", NK_BINARY, e, code, loc);
        Type* t = node_type("Code_Binary_Operator");
        put_u(a, t, "operator_type", 4, '.', loc);
        put_u(a, t, "left", ps_, expr_nodes(m->base, code, loc), loc);
        u64 r = ident_node(m->name, nullptr, code, m->loc);
        Type* base = node_type("Code_Node");
        put_u(r, base, "type", ps_, get_u(a, base, "type", ps_, loc), loc);  // (the member's type)
        put_u(a, t, "right", ps_, r, loc);
        return a;
      }
      case NK::Call: {
        auto* c = static_cast<const Call*>(e);
        u64 a = new_node("Code_Procedure_Call", NK_CALL, e, code, loc);
        Type* t = node_type("Code_Procedure_Call");
        put_u(a, t, "procedure_expression", ps_, expr_nodes(c->callee, code, loc), loc);
        std::vector<u64> exprs;
        put_args(a, t, "arguments_unsorted", c->args, code, loc, &exprs);
        put_node_view(a, t, "arguments_sorted", exprs, loc);
        return a;
      }
      case NK::StructLit: {
        auto* sl = static_cast<const StructLit*>(e);
        u64 a = new_node("Code_Literal", NK_LITERAL, e, code, loc);
        Type* t = node_type("Code_Literal");
        put_u(a, t, "value_type", 4, TAG_STRUCT, loc);
        Type* it = node_type("Code_Struct_Literal_Info");
        u64 info = heap_alloc(sz(it), loc, al(it));
        std::memset(at(info, sz(it), loc), 0, (size_t)sz(it));
        put_u(info, it, "type_expression", ps_, expr_nodes(sl->type_expr, code, loc), loc);
        put_args(info, it, "arguments", sl->args, code, loc);
        put_u(a, t, "struct_literal_info", ps_, info, loc);
        return a;
      }
      case NK::ArrayLit: {
        auto* al_ = static_cast<const ArrayLit*>(e);
        u64 a = new_node("Code_Literal", NK_LITERAL, e, code, loc);
        Type* t = node_type("Code_Literal");
        put_u(a, t, "value_type", 4, TAG_ARRAY, loc);
        Type* it = node_type("Code_Array_Literal_Info");
        u64 info = heap_alloc(sz(it), loc, al(it));
        std::memset(at(info, sz(it), loc), 0, (size_t)sz(it));
        put_u(info, it, "element_type", ps_, expr_nodes(al_->elem_type_expr, code, loc), loc);
        std::vector<u64> members;
        for (const Expr* x : al_->elems) members.push_back(expr_nodes(x, code, loc));
        put_node_view(info, it, "array_members", members, loc);
        put_u(a, t, "array_literal_info", ps_, info, loc);
        return a;
      }
      case NK::Directive: {
        auto* d = static_cast<const DirectiveExpr*>(e);
        if (d->name.rfind("import:", 0) == 0)  // `#import "M"` as an expression
          return directive_node("import", e, string_node(d->name.substr(7), code, e->loc), code, loc);
        if (const ProcLit* g = insert_generator(d)) {  // `#insert -> T { ... }` (the #insert's operand)
          u64 h = header_node(g, "", code, loc, true);
          Type* ht = node_type("Code_Procedure_Header");
          put_u(h, ht, "procedure_flags", 4, get_u(h, ht, "procedure_flags", 4, loc) | PH_INSERT_GENERATOR, loc);
          return h;
        }
        const DirectiveInfo* di = directive_info(d->name);
        if (!di || (d->message && d->name != "assert") || (di->operand != (d->operand != nullptr)))
          break;
        u64 a = directive_node(d->name, e, expr_nodes(d->operand, code, loc), code, loc);
        if (d->message) put_u(a, node_type("Code_Directive_Assert"), "message", ps_, expr_nodes(d->message, code, loc), loc);
        put_u(a, node_type("Code_Directive"), "directive_flags", 4,
              (d->host ? DIR_HOST : 0) | (d->stallable ? DIR_STALLABLE : 0), loc);
        return a;
      }
      case NK::Library: {
        auto* l = static_cast<const LibraryExpr*>(e);
        return directive_node(l->system ? "system_library" : "library", e, string_node(l->lib_name, code, e->loc),
                              code, loc);
      }
      case NK::CodeLit: {
        auto* c = static_cast<const CodeLit*>(e);
        return directive_node("code", e, c->code_expr ? expr_nodes(c->code_expr, code, loc)
                                                      : stmt_nodes(c->code_block, code, loc), code, loc);
      }
      case NK::Cast: case NK::AutoCast: {
        u64 a = new_node("Code_Cast", NK_CAST, e, code, loc);
        Type* t = node_type("Code_Cast");
        if (e->kind == NK::AutoCast) {
          put_u(a, t, "flags", 4, 1, loc);
          put_u(a, t, "expression", ps_, expr_nodes(static_cast<const AutoCast*>(e)->operand, code, loc), loc);
        } else {
          auto* c = static_cast<const Cast*>(e);
          put_u(a, t, "flags", 4, (c->truncate ? 2 : 0) | (c->no_check ? 4 : 0), loc);
          put_u(a, t, "target_type", ps_, expr_nodes(c->type_expr, code, loc), loc);
          put_u(a, t, "expression", ps_, expr_nodes(c->operand, code, loc), loc);
        }
        return a;
      }
      case NK::Index: {
        auto* ix = static_cast<const Index*>(e);
        u64 a = new_node("Code_Array_Subscript", NK_SUBSCRIPT, e, code, loc);
        Type* t = node_type("Code_Array_Subscript");
        put_u(a, t, "array_or_pointer_expression", ps_, expr_nodes(ix->base, code, loc), loc);
        put_u(a, t, "subscript_expression", ps_, expr_nodes(ix->index, code, loc), loc);
        return a;
      }
      case NK::PtrType: case NK::ArrType: case NK::ProcType: return type_inst_node(e, code, loc);
      case NK::ProcLit: {
        auto* p = static_cast<const ProcLit*>(e);
        return header_node(p, p->name, code, loc, true);
      }
      case NK::StructDef: return struct_node(static_cast<const StructDef*>(e), code, loc);
      case NK::EnumDef: return enum_node(static_cast<const EnumDef*>(e), code, loc);
      case NK::Ifx: {
        auto* x = static_cast<const Ifx*>(e);
        u64 a = new_node("Code_If_Expression", NK_IFX, e, code, loc);
        Type* t = node_type("Code_If_Expression");
        put_u(a, t, "condition", ps_, expr_nodes(x->cond, code, loc), loc);
        put_u(a, t, "then_expression", ps_, expr_nodes(x->then_e, code, loc), loc);
        put_u(a, t, "else_expression", ps_, expr_nodes(x->else_e, code, loc), loc);
        return a;
      }
      default:
        break;
    }
    return new_node("Code_Node", NK_OTHER, e, code, loc);
  }

  u64 stmt_nodes(const Stmt* s, int64_t code, SourceLoc loc) {
    if (!s) return 0;
    switch (s->kind) {
      case NK::Block: {
        auto* b = static_cast<const Block*>(s);
        u64 a = new_node("Code_Block", NK_BLOCK, s, code, loc);
        std::vector<u64> st;
        for (const Stmt* x : b->stmts) st.push_back(stmt_nodes(x, code, loc));
        put_node_view(a, node_type("Code_Block"), "statements", st, loc);
        return a;
      }
      case NK::ExprStmt: return expr_nodes(static_cast<const ExprStmt*>(s)->expr, code, loc);
      case NK::Decl: {
        auto* d = static_cast<const Decl*>(s);
        if (d->is_vararg || d->is_baked || d->auto_bake) break;  // (parameters: param_node)
        if (!d->place_name.empty()) {  // struct member `#place m;`
          u64 a = directive_node("place", s, ident_node(d->place_name, nullptr, code, s->loc), code, loc);
          return a;
        }
        if (d->insert)  // struct member `#insert x;`
          return directive_node("insert", s, expr_nodes(d->insert, code, loc), code, loc);
        if (d->names.size() != 1 || d->values.size() > 1) return compound_node(d, code, loc);
        u64 a = new_node("Code_Declaration", NK_DECLARATION, s, code, loc);
        if (const Node* c = checked_twin(s))  // the identifiers after it that name it resolve to this node
          for (Symbol* sym : static_cast<const Decl*>(c)->syms)
            if (sym) decl_nodes_[sym] = a;
        decl_fields(a, d, d->type_expr, code, loc);
        if (!d->values.empty()) put_u(a, node_type("Code_Declaration"), "expression", ps_, expr_nodes(d->values[0], code, loc), loc);
        return a;
      }
      case NK::StaticIf: {
        auto* si = static_cast<const StaticIf*>(s);
        u64 a = new_node("Code_If", NK_IF, s, code, loc);
        Type* t = node_type("Code_If");
        put_u(a, t, "condition", ps_, expr_nodes(si->cond, code, loc), loc);
        put_u(a, t, "if_flags", 4, IF_STATIC, loc);
        auto branch = [&](const std::vector<Stmt*>& stmts) {
          std::vector<u64> st;
          for (const Stmt* x : stmts) st.push_back(stmt_nodes(x, code, loc));
          return block_node(st, code, stmts.empty() ? s->loc : stmts[0]->loc);
        };
        put_u(a, t, "then_block", ps_, branch(si->then_s), loc);
        if (!si->else_s.empty()) put_u(a, t, "else_block", ps_, branch(si->else_s), loc);
        return a;
      }
      case NK::Using: {
        u64 a = new_node("Code_Using", NK_USING, s, code, loc);
        put_u(a, node_type("Code_Using"), "expression", ps_, expr_nodes(static_cast<const UsingStmt*>(s)->target, code, loc), loc);
        return a;
      }
      case NK::PushContext: {
        auto* pc = static_cast<const PushContext*>(s);
        u64 a = new_node("Code_Push_Context", NK_PUSH_CONTEXT, s, code, loc);
        Type* t = node_type("Code_Push_Context");
        put_u(a, t, "context_expression", ps_, expr_nodes(pc->ctx, code, loc), loc);
        put_u(a, t, "block", ps_, stmt_nodes(pc->body, code, loc), loc);
        return a;
      }
      case NK::Assign: {
        auto* as = static_cast<const Assign*>(s);
        size_t n;
        const auto* table = assign_table(&n);
        u64 op = 0;
        for (size_t i = 0; i < n; ++i)
          if (table[i].second == as->op) op = table[i].first;
        if (!op) break;
        u64 a = new_node("Code_Binary_Operator", NK_BINARY, s, code, loc);
        Type* t = node_type("Code_Binary_Operator");
        put_u(a, t, "operator_type", 4, op, loc);
        bool parallel = as->lhs.size() != 1 || as->rhs.size() != 1;  // `a, b = b, a;`: lists on both sides
        put_u(a, t, "left", ps_, parallel ? comma_node(as->lhs, code, s->loc, loc) : expr_nodes(as->lhs[0], code, loc), loc);
        put_u(a, t, "right", ps_, parallel ? comma_node(as->rhs, code, as->rhs.empty() ? s->loc : as->rhs[0]->loc, loc)
                                           : expr_nodes(as->rhs[0], code, loc), loc);
        return a;
      }
      case NK::If: {
        auto* i = static_cast<const If*>(s);
        u64 a = new_node("Code_If", NK_IF, s, code, loc);
        Type* t = node_type("Code_If");
        put_u(a, t, "condition", ps_, expr_nodes(i->cond, code, loc), loc);
        put_u(a, t, "then_block", ps_, stmt_nodes(i->then_s, code, loc), loc);
        put_u(a, t, "else_block", ps_, stmt_nodes(i->else_s, code, loc), loc);
        return a;
      }
      case NK::Switch: {
        auto* sw = static_cast<const Switch*>(s);
        u64 a = new_node("Code_If", NK_IF, s, code, loc);
        Type* t = node_type("Code_If");
        Type* ct = node_type("Code_Case");
        Type* bt = node_type("Code_Block");
        put_u(a, t, "condition", ps_, expr_nodes(sw->subject, code, loc), loc);
        put_u(a, t, "if_flags", 4, IF_SWITCH | (sw->complete ? IF_COMPLETE : 0), loc);
        std::vector<u64> cases;
        for (const SwitchCase& c : sw->cases) {
          u64 x = new_node("Code_Case", NK_CASE, nullptr, code, c.loc);
          std::vector<u64> more;
          for (size_t i = 0; i < c.values.size(); ++i) {
            u64 v = expr_nodes(c.values[i], code, loc);
            if (i == 0) put_u(x, ct, "condition", ps_, v, loc);
            else more.push_back(v);
          }
          put_node_view(x, ct, "more_conditions", more, loc);
          u64 body = new_node("Code_Block", NK_BLOCK, nullptr, code, c.loc);
          std::vector<u64> st;
          for (const Stmt* y : c.body) st.push_back(stmt_nodes(y, code, loc));
          put_node_view(body, bt, "statements", st, loc);
          put_u(x, ct, "then_block", ps_, body, loc);
          put_u(x, ct, "owning_if", ps_, a, loc);
          put_u(x, ct, "flags", 4, c.fallthrough ? CASE_THROUGH : 0, loc);
          cases.push_back(x);
        }
        u64 block = new_node("Code_Block", NK_BLOCK, nullptr, code, s->loc);
        put_node_view(block, bt, "statements", cases, loc);
        put_u(a, t, "then_block", ps_, block, loc);
        return a;
      }
      case NK::Insert: {
        auto* ins = static_cast<const Insert*>(s);
        u64 a = directive_node("insert", s, expr_nodes(ins->operand, code, loc), code, loc);
        Type* t = node_type("Code_Directive_Insert");
        put_u(a, t, "remove_block", ps_, stmt_nodes(ins->remove_code, code, loc), loc);
        put_u(a, t, "break_block", ps_, stmt_nodes(ins->break_code, code, loc), loc);
        put_u(a, t, "continue_block", ps_, stmt_nodes(ins->continue_code, code, loc), loc);
        return a;
      }
      case NK::While: {
        auto* w = static_cast<const While*>(s);
        u64 a = new_node("Code_While", NK_WHILE, s, code, loc);
        Type* t = node_type("Code_While");
        put_u(a, t, "condition", ps_, expr_nodes(w->cond, code, loc), loc);
        put_u(a, t, "block", ps_, stmt_nodes(w->body, code, loc), loc);
        return a;
      }
      case NK::For: {
        auto* f = static_cast<const For*>(s);
        u64 a = new_node("Code_For", NK_FOR, s, code, loc);
        Type* t = node_type("Code_For");
        put_str(a, t, "ident_name", f->it_name, loc);
        put_str(a, t, "index_name", f->index_name, loc);
        put_u(a, t, "iteration_expression", ps_, expr_nodes(f->range_lo ? f->range_lo : f->iterable, code, loc), loc);
        put_u(a, t, "iteration_expression_right", ps_, expr_nodes(f->range_hi, code, loc), loc);
        put_u(a, t, "block", ps_, stmt_nodes(f->body, code, loc), loc);
        put_u(a, t, "flags", 4, (f->by_pointer ? 1 : 0) | (f->reverse ? 2 : 0), loc);
        return a;
      }
      case NK::Return: {
        auto* r = static_cast<const Return*>(s);
        u64 a = new_node("Code_Return", NK_RETURN, s, code, loc);
        set_node_flags(a, r->backtick ? NODE_BACKTICK : 0, loc);
        Type* t = node_type("Code_Return");
        Type* argt = node_type("Code_Argument");
        u64 args = r->values.empty() ? 0 : heap_alloc((i64)r->values.size() * sz(argt), loc, al(argt));
        for (size_t i = 0; i < r->values.size(); ++i) {
          u64 ap = args + i * (u64)sz(argt);
          std::memset(at(ap, sz(argt), loc), 0, (size_t)sz(argt));
          put_u(ap, argt, "expression", ps_, expr_nodes(r->values[i], code, loc), loc);
        }
        u64 p = a + (u64)field(t, "arguments_unsorted");
        store_u(at(p, 8, loc), 8, r->values.size());
        store_u(at(p + 8, ps_, loc), ps_, args);
        return a;
      }
      case NK::Break: case NK::Continue: {
        auto* bc = static_cast<const BreakContinue*>(s);
        u64 a = new_node("Code_Break_Continue", s->kind == NK::Break ? NK_BREAK : NK_CONTINUE, s, code, loc);
        set_node_flags(a, bc->backtick ? NODE_BACKTICK : 0, loc);
        put_str(a, node_type("Code_Break_Continue"), "label", bc->label, loc);
        return a;
      }
      case NK::Defer: {
        auto* d = static_cast<const Defer*>(s);
        u64 a = new_node("Code_Defer", NK_DEFER, s, code, loc);
        set_node_flags(a, d->backtick ? NODE_BACKTICK : 0, loc);
        put_u(a, node_type("Code_Defer"), "statement", ps_, stmt_nodes(d->body, code, loc), loc);
        return a;
      }
      case NK::Import:
        return directive_node("import", s, string_node(static_cast<const Import*>(s)->module, code, s->loc), code, loc);
      case NK::Load:
        return directive_node("load", s, string_node(static_cast<const Load*>(s)->path, code, s->loc), code, loc);
      case NK::Remove: {
        u64 a = new_node("Code_Remove", NK_REMOVE, s, code, loc);
        put_str(a, node_type("Code_Remove"), "name", static_cast<const Remove*>(s)->name, loc);
        return a;
      }
      case NK::Asm: {
        u64 a = new_node("Code_Asm", NK_ASM, s, code, loc);
        put_str(a, node_type("Code_Asm"), "text", static_cast<const AsmStmt*>(s)->text, loc);
        return a;
      }
      default:
        break;
    }
    return new_node("Code_Node", NK_OTHER, s, code, loc);
  }

  // The parts of a Code_Declaration a declaration's names share: name (of
  // the first), type_inst, flags, notes, alignment, node_flags.
  void decl_fields(u64 a, const Decl* d, const Expr* type_expr, int64_t code, SourceLoc loc) {
    Type* t = node_type("Code_Declaration");
    put_str(a, t, "name", d->names.empty() ? std::string() : d->names[0].name, loc);
    put_u(a, t, "type_inst", ps_, expr_nodes(type_expr, code, loc), loc);
    put_u(a, t, "flags", 4, (d->is_const ? DECL_CONSTANT : 0) | (d->uninit ? DECL_UNINIT : 0) |
          (d->is_using ? DECL_USING : 0) | (d->is_as ? DECL_AS : 0), loc);
    put_notes(a, t, "notes", d->notes, loc);
    put_u(a, t, "alignment", ps_, expr_nodes(d->align, code, loc), loc);
    set_node_flags(a, d->backtick ? NODE_BACKTICK : 0, loc);
  }

  // A declaration of several names (or of one name with several values) as
  // a Code_Compound_Declaration: a Code_Declaration per name, and the values.
  u64 compound_node(const Decl* d, int64_t code, SourceLoc loc) {
    u64 a = new_node("Code_Compound_Declaration", NK_COMPOUND, d, code, loc);
    Type* base = node_type("Code_Node");
    put_u(a, base, "type", ps_, 0, loc);  // (a statement)
    set_node_flags(a, d->backtick ? NODE_BACKTICK : 0, loc);
    const Node* c = checked_twin(d);
    const Decl* cd = c && c->kind == NK::Decl ? static_cast<const Decl*>(c) : nullptr;
    std::vector<u64> members;
    for (size_t i = 0; i < d->names.size(); ++i) {
      u64 m = new_node("Code_Declaration", NK_DECLARATION, nullptr, code, d->names[i].loc);
      decl_fields(m, d, d->type_expr, code, loc);
      put_str(m, node_type("Code_Declaration"), "name", d->names[i].name, loc);
      if (cd && i < cd->syms.size() && cd->syms[i]) {
        decl_nodes_[cd->syms[i]] = m;
        if (Type* st = reported_type(cd->syms[i]->type)) put_u(m, base, "type", ps_, in_.type_id(st), loc);
      }
      members.push_back(m);
    }
    put_node_view(a, node_type("Code_Compound_Declaration"), "members", members, loc);
    if (!d->values.empty())
      put_u(a, node_type("Code_Compound_Declaration"), "comma_separated_assignment", ps_,
            comma_node(d->values, code, d->values[0]->loc, loc), loc);
    return a;
  }

  // Expressions as a Code_Comma_Separated_Arguments.
  u64 comma_node(const std::vector<Expr*>& exprs, int64_t code, SourceLoc at, SourceLoc loc) {
    u64 a = new_node("Code_Comma_Separated_Arguments", NK_COMMA, nullptr, code, at);
    std::vector<u64> xs;
    for (const Expr* x : exprs) xs.push_back(expr_nodes(x, code, loc));
    put_node_view(a, node_type("Code_Comma_Separated_Arguments"), "arguments", xs, loc);
    return a;
  }

  Val code_to_nodes(int64_t code, SourceLoc loc) {
    Expr* e = nullptr;
    Block* b = nullptr;
    SourceLoc where;
    in_.host.code_syntax(code, &e, &b, &where);
    TypingMode mode(*this, &in_.host.typecheck_code(code), false);
    return make_ptr(e ? expr_nodes(e, code, loc) : stmt_nodes(b, code, loc));
  }

  // ---- back to syntax

  struct NodeIn {
    u64 kind = 0;
    Node* src = nullptr;  // the syntax it was made from, or null
    int64_t code = 0;     // the Code value that was part of
    SourceLoc loc;
  };
  NodeIn read_node(u64 a, SourceLoc loc) {
    Type* base = node_type("Code_Node");
    NodeIn n;
    n.kind = get_u(a, base, "kind", sz(conc(field_type(base, "kind"))), loc);
    u64 sx = get_u(a, base, "ojay_syntax", 8, loc);
    if (sx > 0 && sx <= in_.syntax.size()) {
      n.src = in_.syntax[sx - 1].first;
      n.code = in_.syntax[sx - 1].second;
      n.loc = n.src->loc;
    } else {
      n.loc = loc;
    }
    if (n.kind > NK_ASM) err(loc, "compiler_get_code: a Code_Node has kind ", n.kind, ", which is not a Code_Node.Kind");
    return n;
  }
  AstContext& ast() { return in_.host.ast_context(); }
  int64_t nodes_code_ = 0;  // the Code value the nodes being read came from (the first one found)

  Expr* node_expr(u64 a, SourceLoc loc) {
    if (!a) return nullptr;
    NodeIn n = read_node(a, loc);
    if (n.code && !nodes_code_) nodes_code_ = n.code;
    SourceLoc l = n.loc;
    switch (n.kind) {
      case NK_OTHER:
        if (!n.src) err(loc, "compiler_get_code: a Code_Node of kind .OTHER that compiler_get_nodes did not make");
        if (n.src->kind >= NK::Block) err(loc, "compiler_get_code: a statement where an expression is needed");
        return static_cast<Expr*>(n.src);
      case NK_LITERAL: {
        Type* t = node_type("Code_Literal");
        u64 tag = get_u(a, t, "value_type", 4, loc);
        u64 v = get_u(a, t, "_u64", 8, loc);
        switch (tag) {
          case 0: return ast().make<IntLit>(l, (unsigned __int128)v);
          case 1: { double d; std::memcpy(&d, &v, 8); return ast().make<FloatLit>(l, d); }
          case 2: return ast().make<BoolLit>(l, v != 0);
          case 3: return ast().make<StringLit>(l, get_str(a, t, "_string", loc));
          case 4: return ast().make<NullLit>(l);
          case TAG_STRUCT: {
            Type* it = node_type("Code_Struct_Literal_Info");
            u64 info = get_u(a, t, "struct_literal_info", ps_, loc);
            if (!info) err(loc, "compiler_get_code: a STRUCT Code_Literal without struct_literal_info");
            u64 te = get_u(info, it, "type_expression", ps_, loc);
            auto* sl = ast().make<StructLit>(l, te ? node_expr(te, loc) : nullptr);
            sl->args = get_args(info, it, "arguments", loc);
            return sl;
          }
          case TAG_ARRAY: {
            Type* it = node_type("Code_Array_Literal_Info");
            u64 info = get_u(a, t, "array_literal_info", ps_, loc);
            if (!info) err(loc, "compiler_get_code: an ARRAY Code_Literal without array_literal_info");
            u64 et = get_u(info, it, "element_type", ps_, loc);
            auto* al_ = ast().make<ArrayLit>(l, et ? node_expr(et, loc) : nullptr);
            for (u64 m : get_node_view(info, it, "array_members", loc))
              al_->elems.push_back(need_expr(m, loc, "an array literal's member"));
            if (al_->elems.empty()) err(loc, "compiler_get_code: an array literal without members");
            return al_;
          }
        }
        err(loc, "compiler_get_code: a Code_Literal with value_type ", tag, " (INTEGER, FLOAT, BOOL, STRING, POINTER "
            "for null, STRUCT and ARRAY are supported)");
      }
      case NK_IDENT: {
        std::string name = get_str(a, node_type("Code_Ident"), "name", loc);
        if (name.empty()) err(loc, "compiler_get_code: a Code_Ident without a name");
        auto* id = ast().make<Ident>(l, name);
        id->backtick = backtick(a, loc);
        Type* t = node_type("Code_Ident");
        u64 flags = get_u(a, t, "ident_flags", 4, loc);
        id->poly = flags & IDENT_POLY;
        id->constraint_interface = flags & IDENT_INTERFACE;
        if (u64 c = get_u(a, t, "constraint", ps_, loc)) id->constraint = node_expr(c, loc);
        if ((id->constraint || id->constraint_interface) && !id->poly)
          err(loc, "compiler_get_code: a Code_Ident with a constraint (or INTERFACE) must be POLYMORPHIC ($", name, ")");
        if (id->constraint_interface && !id->constraint)
          err(loc, "compiler_get_code: a Code_Ident with INTERFACE needs a constraint");
        return id;
      }
      case NK_UNARY: {
        Type* t = node_type("Code_Unary_Operator");
        u64 op = get_u(a, t, "operator_type", 4, loc);
        Expr* x = need_expr(get_u(a, t, "subexpression", ps_, loc), loc, "Code_Unary_Operator.subexpression");
        UnOp u;
        switch (op) {
          case '-': u = UnOp::Neg; break; case '+': u = UnOp::Plus; break; case '!': u = UnOp::Not; break;
          case '~': u = UnOp::BitNot; break; case '*': u = UnOp::AddrOf; break;
          case OP_DEREF: u = UnOp::Deref; break;
          case OP_SPREAD: err(loc, "compiler_get_code: `..` (operator SPREAD) is only allowed as an argument (a "
                              "Code_Argument's expression)");
          default: err(loc, "compiler_get_code: unary operator ", op, " is not one ojay knows");
        }
        return ast().make<Unary>(l, u, x);
      }
      case NK_BINARY: {
        Type* t = node_type("Code_Binary_Operator");
        u64 op = get_u(a, t, "operator_type", 4, loc);
        u64 left = get_u(a, t, "left", ps_, loc), right = get_u(a, t, "right", ps_, loc);
        if (op == '.') {
          if (!right || read_node(right, loc).kind != NK_IDENT)
            err(loc, "compiler_get_code: the right side of a '.' operator must be a Code_Ident");
          return ast().make<Member>(l, left ? node_expr(left, loc) : nullptr,
                                    get_str(right, node_type("Code_Ident"), "name", loc));
        }
        BinOp b;
        if (!code_binop(op, &b)) err(loc, "compiler_get_code: binary operator ", op, " where an expression is needed");
        return ast().make<Binary>(l, b, need_expr(left, loc, "Code_Binary_Operator.left"),
                                  need_expr(right, loc, "Code_Binary_Operator.right"));
      }
      case NK_CALL: {
        Type* t = node_type("Code_Procedure_Call");
        Type* argt = node_type("Code_Argument");
        auto* c = ast().make<Call>(l, need_expr(get_u(a, t, "procedure_expression", ps_, loc), loc,
                                                "Code_Procedure_Call.procedure_expression"));
        (void)argt;
        c->args = get_args(a, t, "arguments_unsorted", loc);
        return c;
      }
      case NK_CAST: {
        Type* t = node_type("Code_Cast");
        u64 flags = get_u(a, t, "flags", 4, loc);
        Expr* x = need_expr(get_u(a, t, "expression", ps_, loc), loc, "Code_Cast.expression");
        if (flags & 1) return ast().make<AutoCast>(l, x);
        auto* c = ast().make<Cast>(l, need_expr(get_u(a, t, "target_type", ps_, loc), loc, "Code_Cast.target_type"), x);
        c->truncate = flags & 2;
        c->no_check = flags & 4;
        return c;
      }
      case NK_SUBSCRIPT: {
        Type* t = node_type("Code_Array_Subscript");
        return ast().make<Index>(l, need_expr(get_u(a, t, "array_or_pointer_expression", ps_, loc), loc, "the array"),
                                 need_expr(get_u(a, t, "subscript_expression", ps_, loc), loc, "the subscript"));
      }
      case NK_IFX: {
        Type* t = node_type("Code_If_Expression");
        return ast().make<Ifx>(l, need_expr(get_u(a, t, "condition", ps_, loc), loc, "the condition"),
                               need_expr(get_u(a, t, "then_expression", ps_, loc), loc, "then_expression"),
                               need_expr(get_u(a, t, "else_expression", ps_, loc), loc, "else_expression"));
      }
      case NK_DIRECTIVE: return directive_expr(a, n, loc);
      case NK_TYPE_INST: return type_inst_expr(a, l, loc);
      case NK_PROCEDURE_HEADER: return proc_from_header(a, n, loc);
      case NK_STRUCT: return struct_from_node(a, n, loc);
      case NK_ENUM: return enum_from_node(a, n, loc);
      case NK_PROCEDURE_BODY: err(loc, "compiler_get_code: a Code_Procedure_Body outside a Code_Procedure_Header (body_or_null)");
      case NK_COMMA:
        err(loc, "compiler_get_code: a Code_Comma_Separated_Arguments outside a parallel assignment or a "
            "Code_Compound_Declaration");
      default:
        err(loc, "compiler_get_code: a statement node (kind ", n.kind, ") where an expression is needed");
    }
  }

  // A Code_Directive as syntax (as an expression; `#insert` as a statement is
  // node_stmt's).
  Expr* directive_expr(u64 a, const NodeIn& n, SourceLoc loc) {
    Type* t = node_type("Code_Directive");
    std::string name = get_str(a, t, "name", loc);
    const DirectiveInfo* di = directive_info(name);
    if (!di) err(loc, "compiler_get_code: a Code_Directive named '", name, "', which is not one ojay makes nodes of "
                 "(run, insert, code, location, exists, procedure_of_call, bake_arguments, bake_constants, distinct, "
                 "isa, caller_location, procedure_name, this, assert, place, import, load, library, system_library)");
    u64 x = get_u(a, t, "expression", ps_, loc);
    if (di->operand && !x) err(loc, "compiler_get_code: #", name, " needs an expression (Code_Directive.expression)");
    if (!di->operand && x) err(loc, "compiler_get_code: #", name, " takes no expression");
    if (name == "library" || name == "system_library")
      return ast().make<LibraryExpr>(n.loc, name_operand(x, name, loc), name == "system_library");
    if (name == "import") {  // (the module was loaded with the code it came from)
      std::string module = name_operand(x, name, loc);
      if (!n.src || n.src->kind != NK::Directive || static_cast<const DirectiveExpr*>(n.src)->name != "import:" + module)
        err(loc, "compiler_get_code: #import \"", module, "\" where the code did not have it (modules and files are "
            "loaded before compile time: an #import can only stay as it was)");
      auto* d = ast().make<DirectiveExpr>(n.loc, "import:" + module, nullptr);
      d->module_id = static_cast<const DirectiveExpr*>(n.src)->module_id;
      return d;
    }
    if (name == "load") err(loc, "compiler_get_code: #load where an expression is needed");
    if (name == "code") {
      auto* c = ast().make<CodeLit>(n.loc);
      NodeIn xn = read_node(x, loc);
      if (is_stmt_node(x, xn)) {
        Stmt* st = node_stmt(x, loc);
        if (st->kind == NK::Block) {
          c->code_block = static_cast<Block*>(st);
        } else {
          c->code_block = ast().make<Block>(st->loc);
          c->code_block->stmts.push_back(st);
        }
      } else {
        c->code_expr = node_expr(x, loc);
      }
      return c;
    }
    Expr* operand = x ? node_expr(x, loc) : nullptr;
    if (di->call && operand->kind != NK::Call)
      err(loc, "compiler_get_code: the expression of #", name, " must be a Code_Procedure_Call");
    auto* d = ast().make<DirectiveExpr>(n.loc, name, operand);
    u64 dflags = get_u(a, t, "directive_flags", 4, loc);
    if (dflags && name != "run") err(loc, "compiler_get_code: directive_flags (HOST, STALLABLE) on #", name, " (only #run has them)");
    d->host = dflags & DIR_HOST;
    d->stallable = dflags & DIR_STALLABLE;
    if (name == "assert")
      if (u64 m = get_u(a, node_type("Code_Directive_Assert"), "message", ps_, loc)) d->message = node_expr(m, loc);
    if (n.src && n.src->kind == NK::Directive) {  // (what the node does not show: #insert,scope(...))
      auto* from = static_cast<const DirectiveExpr*>(n.src);
      d->insert_scope = from->insert_scope;
      d->scope_target = from->scope_target;
    }
    return d;
  }

  // The string a directive names (#import "M", #load "f", #library "l"): its
  // expression, a string Code_Literal.
  std::string name_operand(u64 x, const std::string& name, SourceLoc loc) {
    Type* lt = node_type("Code_Literal");
    if (read_node(x, loc).kind != NK_LITERAL || get_u(x, lt, "value_type", 4, loc) != 3)
      err(loc, "compiler_get_code: the expression of #", name, " must be a string Code_Literal");
    std::string text = get_str(x, lt, "_string", loc);
    if (text.empty()) err(loc, "compiler_get_code: #", name, " of an empty name");
    return text;
  }

  // Whether node a (read as n) is a statement: compiler_get_code makes a block of it.
  bool is_stmt_node(u64 a, const NodeIn& n) {
    if (n.kind == NK_BLOCK || n.kind == NK_DECLARATION || n.kind == NK_IF || n.kind == NK_WHILE ||
        n.kind == NK_FOR || n.kind == NK_RETURN || n.kind == NK_BREAK || n.kind == NK_CONTINUE ||
        n.kind == NK_DEFER || n.kind == NK_CASE || n.kind == NK_USING || n.kind == NK_PUSH_CONTEXT ||
        n.kind == NK_COMPOUND || n.kind == NK_REMOVE || n.kind == NK_ASM ||
        (n.kind == NK_OTHER && n.src && n.src->kind >= NK::Block))
      return true;
    if (n.kind == NK_DIRECTIVE) {
      if (n.src && (n.src->kind == NK::Insert || n.src->kind == NK::Import || n.src->kind == NK::Load)) return true;
      std::string name = get_str(a, node_type("Code_Directive"), "name", SourceLoc{});
      return name == "assert" || name == "place" || name == "load" || (name == "insert" && insert_has_options(a));
    }
    if (n.kind == NK_BINARY) {  // an assignment is a statement
      u64 op = get_u(a, node_type("Code_Binary_Operator"), "operator_type", 4, SourceLoc{});
      BinOp ignored;
      return op != '.' && !code_binop(op, &ignored);
    }
    return false;
  }
  bool insert_has_options(u64 a) {
    Type* t = node_type("Code_Directive_Insert");
    return get_u(a, t, "remove_block", ps_, SourceLoc{}) || get_u(a, t, "break_block", ps_, SourceLoc{}) ||
           get_u(a, t, "continue_block", ps_, SourceLoc{});
  }
  // An #insert option (remove / break / continue) as a block, or null.
  Block* option_block(u64 a, const char* what, SourceLoc loc) {
    if (!a) return nullptr;
    Stmt* s = node_stmt(a, loc);
    if (s->kind == NK::Block) return static_cast<Block*>(s);
    auto* b = ast().make<Block>(s->loc);
    b->stmts.push_back(s);
    (void)what;
    return b;
  }

  // A Code_Type_Instantiation as a type expression.
  Expr* type_inst_expr(u64 a, SourceLoc l, SourceLoc loc) {
    Type* t = node_type("Code_Type_Instantiation");
    u64 flags = get_u(a, t, "inst_flags", 4, loc);
    if (flags & TI_POINTER) return ast().make<PtrType>(l, need_expr(get_u(a, t, "pointer_to", ps_, loc), loc, "Code_Type_Instantiation.pointer_to"));
    if (flags & (TI_VIEW | TI_FIXED | TI_DYNAMIC)) {
      ArrayKind k = flags & TI_FIXED ? ArrayKind::Fixed : flags & TI_VIEW ? ArrayKind::View : ArrayKind::Dynamic;
      Expr* count = nullptr;
      if (k == ArrayKind::Fixed)
        count = need_expr(get_u(a, t, "array_dimension", ps_, loc), loc, "Code_Type_Instantiation.array_dimension");
      return ast().make<ArrType>(l, k, count, need_expr(get_u(a, t, "array_element_type", ps_, loc), loc,
                                                        "Code_Type_Instantiation.array_element_type"));
    }
    if (flags & TI_PROCEDURE) {
      auto* pt = ast().make<ProcTypeExpr>(l);
      for (u64 x : get_node_view(a, t, "argument_types", loc)) pt->params.push_back(need_expr(x, loc, "an argument type"));
      for (u64 x : get_node_view(a, t, "return_types", loc)) pt->returns.push_back(need_expr(x, loc, "a return type"));
      pt->c_call = flags & TI_C_CALL;
      int32_t v = (int32_t)get_u(a, t, "variadic_index", 4, loc);
      if (v >= (int32_t)pt->params.size()) err(loc, "compiler_get_code: Code_Type_Instantiation.variadic_index is ", v,
                                              ", but there are ", pt->params.size(), " argument types");
      pt->vararg = v < 0 ? -1 : v;
      return pt;
    }
    err(loc, "compiler_get_code: a Code_Type_Instantiation without POINTER, ARRAY_VIEW, ARRAY_FIXED, ARRAY_DYNAMIC or "
        "PROCEDURE in inst_flags");
  }

  // A Code_Procedure_Header as a procedure literal. What the nodes do not
  // show (#foreign's library, #modify, #program_export, ...) comes from the
  // procedure the header was made from.
  Expr* proc_from_header(u64 a, const NodeIn& n, SourceLoc loc) {
    Type* t = node_type("Code_Procedure_Header");
    Type* dt = node_type("Code_Declaration");
    auto* p = ast().make<ProcLit>(n.loc);
    const ProcLit* from = n.src && n.src->kind == NK::ProcLit ? static_cast<const ProcLit*>(n.src) : nullptr;
    if (from) {
      p->foreign_lib = from->foreign_lib;
      p->foreign_name = from->foreign_name;
      p->symmetric = from->symmetric;
      p->poly_returns = from->poly_returns;
      p->no_context = from->no_context;
      p->program_export = from->program_export;
      p->export_name = from->export_name;
      p->no_abc = from->no_abc;
      p->always_inline = from->always_inline;
      p->must = from->must;
      p->deprecated = from->deprecated;
      p->deprecated_note = from->deprecated_note;
      p->modify = from->modify;
      p->notes = from->notes;
      p->is_poly = from->is_poly;
    }
    p->name = get_str(a, t, "name", loc);
    u64 flags = get_u(a, t, "procedure_flags", 4, loc);
    p->is_macro = flags & PH_MACRO;
    p->is_foreign = flags & PH_FOREIGN;
    p->c_call = (flags & PH_C_CALL) || p->is_foreign;
    p->is_compiler = flags & PH_COMPILER;
    for (u64 x : get_node_view(a, t, "arguments", loc)) {
      if (!x || read_node(x, loc).kind != NK_DECLARATION)
        err(loc, "compiler_get_code: Code_Procedure_Header.arguments must be Code_Declarations");
      auto* d = ast().make<Decl>(read_node(x, loc).loc);
      std::string name = get_str(x, dt, "name", loc);
      if (name.empty()) err(loc, "compiler_get_code: an argument (Code_Declaration) without a name");
      d->names.push_back(DeclName{name, d->loc});
      u64 df = get_u(x, dt, "flags", 4, loc);
      d->is_using = df & DECL_USING;
      d->is_vararg = df & DECL_VARARGS;
      d->is_baked = df & DECL_BAKED;
      d->auto_bake = df & DECL_AUTO_BAKED;
      if (d->is_vararg) p->variadic = true;
      if (d->is_baked || d->auto_bake) p->is_poly = true;
      u64 ti = get_u(x, dt, "type_inst", ps_, loc), ex = get_u(x, dt, "expression", ps_, loc);
      if (ti) d->type_expr = node_expr(ti, loc);
      if (ex) d->values.push_back(node_expr(ex, loc));
      if (!ti && !ex && !(flags & PH_SHORT_LAMBDA))
        err(loc, "compiler_get_code: argument '", name, "' has neither a type_inst nor an expression");
      p->params.push_back(d);
    }
    for (u64 x : get_node_view(a, t, "returns", loc)) {
      if (!x || read_node(x, loc).kind != NK_DECLARATION)
        err(loc, "compiler_get_code: Code_Procedure_Header.returns must be Code_Declarations");
      ReturnSpec r;
      r.loc = read_node(x, loc).loc;
      r.name = get_str(x, dt, "name", loc);
      r.type_expr = need_expr(get_u(x, dt, "type_inst", ps_, loc), loc, "a result's type_inst");
      p->returns.push_back(r);
    }
    u64 body = get_u(a, t, "body_or_null", ps_, loc);
    if (flags & PH_INSERT_GENERATOR) {  // `#insert -> T { ... }`: #run of a call of it
      if (!p->params.empty() || p->returns.size() != 1 || !body || (flags & (PH_SHORT_LAMBDA | PH_MACRO | PH_FOREIGN)))
        err(loc, "compiler_get_code: an INSERT_GENERATOR has no arguments, one result and a body");
      u64 block = get_u(body, node_type("Code_Procedure_Body"), "block", ps_, loc);
      if (!block || read_node(block, loc).kind != NK_BLOCK)
        err(loc, "compiler_get_code: Code_Procedure_Body.block must be a Code_Block");
      p->body = static_cast<Block*>(node_stmt(block, loc));
      p->name = "#insert";
      return ast().make<DirectiveExpr>(n.loc, "run", ast().make<Call>(n.loc, p));
    }
    if (flags & PH_SHORT_LAMBDA) {
      // `=> expression`: a body of one `return expression;` (or the expression).
      if (p->is_foreign || p->is_macro) err(loc, "compiler_get_code: a SHORT_LAMBDA cannot be .FOREIGN or .MACRO");
      u64 block = body ? get_u(body, node_type("Code_Procedure_Body"), "block", ps_, loc) : 0;
      std::vector<u64> st = block && read_node(block, loc).kind == NK_BLOCK
                                ? get_node_view(block, node_type("Code_Block"), "statements", loc) : std::vector<u64>{};
      if (st.size() != 1 || !st[0])
        err(loc, "compiler_get_code: the body of a SHORT_LAMBDA must be a Code_Block of one statement (a Code_Return "
            "of the expression)");
      NodeIn sn = read_node(st[0], loc);
      if (sn.kind == NK_RETURN) {
        Type* rt = node_type("Code_Return");
        u64 pa = st[0] + (u64)field(rt, "arguments_unsorted");
        if (load_u(at(pa, 8, loc), 8) != 1)
          err(loc, "compiler_get_code: the Code_Return of a SHORT_LAMBDA must have one argument");
        u64 data = load_u(at(pa + 8, ps_, loc), ps_);
        p->short_expr = need_expr(get_u(data, node_type("Code_Argument"), "expression", ps_, loc), loc,
                                  "the SHORT_LAMBDA's expression");
      } else if (is_stmt_node(st[0], sn)) {
        err(loc, "compiler_get_code: the body of a SHORT_LAMBDA must be a Code_Return or an expression");
      } else {
        p->short_expr = node_expr(st[0], loc);
      }
      p->lambda = true;
      return p;
    }
    if (body) {
      if (p->is_foreign) err(loc, "compiler_get_code: a #foreign procedure (procedure_flags .FOREIGN) has a body");
      if (read_node(body, loc).kind != NK_PROCEDURE_BODY)
        err(loc, "compiler_get_code: Code_Procedure_Header.body_or_null must be a Code_Procedure_Body");
      u64 block = get_u(body, node_type("Code_Procedure_Body"), "block", ps_, loc);
      if (!block || read_node(block, loc).kind != NK_BLOCK)
        err(loc, "compiler_get_code: Code_Procedure_Body.block must be a Code_Block");
      p->body = static_cast<Block*>(node_stmt(block, loc));
    } else if (!p->is_foreign) {
      err(loc, "compiler_get_code: a Code_Procedure_Header without a body (body_or_null) that is not .FOREIGN");
    }
    return p;
  }

  // The text of each `[] *Code_Note` of member f of the struct at a.
  std::vector<std::string> get_notes(u64 a, Type* t, const char* f, SourceLoc loc) {
    std::vector<std::string> out;
    for (u64 x : get_node_view(a, t, f, loc)) {
      if (!x) continue;
      std::string text = get_str(x, node_type("Code_Note"), "text", loc);
      if (text.empty()) err(loc, "compiler_get_code: a Code_Note without text");
      out.push_back(text);
    }
    return out;
  }
  // A branch of an #if (a Code_Block, which opens no scope there, or one statement) as statements.
  std::vector<Stmt*> branch_stmts(u64 a, SourceLoc loc) {
    std::vector<Stmt*> out;
    if (!a) return out;
    if (read_node(a, loc).kind == NK_BLOCK) {
      for (u64 x : get_node_view(a, node_type("Code_Block"), "statements", loc))
        if (Stmt* s = node_stmt(x, loc)) out.push_back(s);
    } else if (Stmt* s = node_stmt(a, loc)) {
      out.push_back(s);
    }
    return out;
  }
  // The Code_Declarations of Code_Block b as declarations (struct members or parameters).
  std::vector<Decl*> block_decls(u64 b, const char* what, SourceLoc loc) {
    std::vector<Decl*> out;
    if (!b) return out;
    if (read_node(b, loc).kind != NK_BLOCK) err(loc, "compiler_get_code: ", what, " must be a Code_Block");
    for (u64 x : get_node_view(b, node_type("Code_Block"), "statements", loc)) {
      Stmt* s = node_stmt(x, loc);
      if (s && s->kind == NK::Insert) {  // a struct member `#insert x;`
        auto* ins = static_cast<Insert*>(s);
        if (ins->remove_code || ins->break_code || ins->continue_code)
          err(loc, "compiler_get_code: a struct member #insert with options (remove, break, continue)");
        auto* d = ast().make<Decl>(s->loc);
        d->insert = ins->operand;
        s = d;
      }
      if (!s || s->kind != NK::Decl) err(loc, "compiler_get_code: ", what, " must hold only declarations");
      out.push_back(static_cast<Decl*>(s));
    }
    return out;
  }

  // A Code_Struct as a struct definition (its #modify, which the node does
  // not show, from the struct it was made from).
  Expr* struct_from_node(u64 a, const NodeIn& n, SourceLoc loc) {
    Type* t = node_type("Code_Struct");
    auto* s = ast().make<StructDef>(n.loc);
    s->is_union = get_u(a, t, "struct_flags", 4, loc) & STRUCT_UNION;
    s->notes = get_notes(a, t, "notes", loc);
    for (Decl* d : block_decls(get_u(a, t, "arguments_block", ps_, loc), "Code_Struct.arguments_block", loc)) {
      if (d->is_const || d->is_using || d->names.size() != 1)
        err(loc, "compiler_get_code: a struct parameter must be a variable declaration ($T: Type, $N: int)");
      d->is_baked = true;
      s->params.push_back(d);
    }
    if (s->is_union && !s->params.empty()) err(loc, "compiler_get_code: a union with parameters");
    u64 block = get_u(a, t, "block", ps_, loc);
    if (!block) err(loc, "compiler_get_code: Code_Struct.block is null");
    s->members = block_decls(block, "Code_Struct.block", loc);
    if (n.src && n.src->kind == NK::StructDef) s->modify = static_cast<const StructDef*>(n.src)->modify;
    if (s->modify && s->params.empty()) err(loc, "compiler_get_code: a struct with #modify needs its parameters");
    return s;
  }

  // A Code_Enum as an enum definition.
  Expr* enum_from_node(u64 a, const NodeIn& n, SourceLoc loc) {
    Type* t = node_type("Code_Enum");
    Type* dt = node_type("Code_Declaration");
    auto* e = ast().make<EnumDef>(n.loc);
    e->is_flags = get_u(a, t, "enum_type_flags", 4, loc) & ENUM_FLAGS;
    e->notes = get_notes(a, t, "notes", loc);
    if (u64 bt = get_u(a, t, "internal_type", ps_, loc)) e->base_type = node_expr(bt, loc);
    u64 block = get_u(a, t, "block", ps_, loc);
    if (!block || read_node(block, loc).kind != NK_BLOCK) err(loc, "compiler_get_code: Code_Enum.block must be a Code_Block");
    for (u64 x : get_node_view(block, node_type("Code_Block"), "statements", loc)) {
      if (!x || read_node(x, loc).kind != NK_DECLARATION)
        err(loc, "compiler_get_code: Code_Enum.block must hold only Code_Declarations (the members)");
      EnumMemberDef m;
      m.loc = read_node(x, loc).loc;
      m.name = get_str(x, dt, "name", loc);
      if (m.name.empty()) err(loc, "compiler_get_code: an enum member (Code_Declaration) without a name");
      if (u64 v = get_u(x, dt, "expression", ps_, loc)) m.value = node_expr(v, loc);
      m.notes = get_notes(x, dt, "notes", loc);
      e->members.push_back(std::move(m));
    }
    return e;
  }

  Expr* need_expr(u64 a, SourceLoc loc, const char* what) {
    if (!a) err(loc, "compiler_get_code: ", what, " is null");
    return node_expr(a, loc);
  }

  // A Code_If with if_flags .SWITCH as a switch statement.
  Stmt* switch_stmt(u64 a, SourceLoc l, u64 flags, SourceLoc loc) {
    Type* t = node_type("Code_If");
    Type* ct = node_type("Code_Case");
    Type* bt = node_type("Code_Block");
    auto* sw = ast().make<Switch>(l, need_expr(get_u(a, t, "condition", ps_, loc), loc, "Code_If.condition"));
    sw->complete = flags & IF_COMPLETE;
    if (get_u(a, t, "else_block", ps_, loc)) err(loc, "compiler_get_code: a switch (Code_If with .SWITCH) has an else_block");
    u64 block = get_u(a, t, "then_block", ps_, loc);
    if (!block || read_node(block, loc).kind != NK_BLOCK)
      err(loc, "compiler_get_code: a switch's then_block must be a Code_Block of Code_Case nodes");
    for (u64 x : get_node_view(block, bt, "statements", loc)) {
      if (!x || read_node(x, loc).kind != NK_CASE)
        err(loc, "compiler_get_code: a switch's then_block must hold only Code_Case nodes");
      SwitchCase c;
      c.loc = read_node(x, loc).loc;
      u64 cond = get_u(x, ct, "condition", ps_, loc);
      std::vector<u64> more = get_node_view(x, ct, "more_conditions", loc);
      if (!cond && !more.empty()) err(loc, "compiler_get_code: a Code_Case with more_conditions but no condition");
      if (cond) c.values.push_back(node_expr(cond, loc));
      for (u64 m : more) c.values.push_back(need_expr(m, loc, "a Code_Case condition"));
      u64 body = get_u(x, ct, "then_block", ps_, loc);
      if (body) {
        if (read_node(body, loc).kind != NK_BLOCK) err(loc, "compiler_get_code: Code_Case.then_block must be a Code_Block");
        for (u64 y : get_node_view(body, bt, "statements", loc))
          if (Stmt* st = node_stmt(y, loc)) c.body.push_back(st);
      }
      c.fallthrough = get_u(x, ct, "flags", 4, loc) & CASE_THROUGH;
      sw->cases.push_back(std::move(c));
    }
    return sw;
  }

  Stmt* node_stmt(u64 a, SourceLoc loc) {
    if (!a) return nullptr;
    NodeIn n = read_node(a, loc);
    if (n.code && !nodes_code_) nodes_code_ = n.code;
    SourceLoc l = n.loc;
    switch (n.kind) {
      case NK_OTHER:
        if (!n.src) err(loc, "compiler_get_code: a Code_Node of kind .OTHER that compiler_get_nodes did not make");
        if (n.src->kind >= NK::Block) return static_cast<Stmt*>(n.src);
        return ast().make<ExprStmt>(l, static_cast<Expr*>(n.src));
      case NK_BLOCK: {
        Type* t = node_type("Code_Block");
        auto* b = ast().make<Block>(l);
        u64 p = a + (u64)field(t, "statements");
        i64 cnt = (i64)load_u(at(p, 8, loc), 8);
        u64 data = load_u(at(p + 8, ps_, loc), ps_);
        for (i64 i = 0; i < cnt; ++i)
          if (Stmt* s = node_stmt(load_u(at(data + (u64)(i * ps_), ps_, loc), ps_), loc)) b->stmts.push_back(s);
        return b;
      }
      case NK_DECLARATION: {
        Type* t = node_type("Code_Declaration");
        auto* d = ast().make<Decl>(l);
        std::string name = get_str(a, t, "name", loc);
        u64 ti = get_u(a, t, "type_inst", ps_, loc), ex = get_u(a, t, "expression", ps_, loc);
        if (name.empty() && !(ti && read_node(ti, loc).kind == NK_STRUCT && !ex))
          err(loc, "compiler_get_code: a Code_Declaration without a name (only an anonymous struct member, whose "
              "type_inst is a Code_Struct, has none)");
        d->names.push_back(DeclName{name, l});
        decl_flags(d, a, loc);
        if (ti) d->type_expr = node_expr(ti, loc);
        if (ex) d->values.push_back(node_expr(ex, loc));
        if (!ti && !ex) err(loc, "compiler_get_code: a Code_Declaration needs a type_inst or an expression");
        return d;
      }
      case NK_COMPOUND: {
        Type* t = node_type("Code_Compound_Declaration");
        Type* dt = node_type("Code_Declaration");
        auto* d = ast().make<Decl>(l);
        std::vector<u64> members = get_node_view(a, t, "members", loc);
        if (members.empty()) err(loc, "compiler_get_code: a Code_Compound_Declaration without members");
        for (u64 m : members) {
          if (!m || read_node(m, loc).kind != NK_DECLARATION)
            err(loc, "compiler_get_code: Code_Compound_Declaration.members must be Code_Declarations");
          std::string name = get_str(m, dt, "name", loc);
          if (name.empty()) err(loc, "compiler_get_code: a member of a Code_Compound_Declaration without a name");
          d->names.push_back(DeclName{name, read_node(m, loc).loc});
        }
        decl_flags(d, members[0], loc);  // (the first member's: the members share them)
        d->backtick = d->backtick || backtick(a, loc);
        if (u64 ti = get_u(members[0], dt, "type_inst", ps_, loc)) d->type_expr = node_expr(ti, loc);
        if (u64 csa = get_u(a, t, "comma_separated_assignment", ps_, loc)) {
          d->values = comma_exprs(csa, loc);
        } else {  // (or each member's expression)
          for (u64 m : members)
            if (u64 ex = get_u(m, dt, "expression", ps_, loc)) d->values.push_back(node_expr(ex, loc));
          if (!d->values.empty() && d->values.size() != members.size())
            err(loc, "compiler_get_code: some members of a Code_Compound_Declaration have an expression and some do not");
        }
        if (!d->type_expr && d->values.empty())
          err(loc, "compiler_get_code: a Code_Compound_Declaration needs a type_inst (its first member's) or values");
        return d;
      }
      case NK_REMOVE: {
        std::string name = get_str(a, node_type("Code_Remove"), "name", loc);
        if (name.empty()) err(loc, "compiler_get_code: a Code_Remove without a name");
        return ast().make<Remove>(l, name);
      }
      case NK_ASM:
        return ast().make<AsmStmt>(l, get_str(a, node_type("Code_Asm"), "text", loc), l);
      case NK_BINARY: {
        Type* t = node_type("Code_Binary_Operator");
        u64 op = get_u(a, t, "operator_type", 4, loc);
        size_t cnt;
        const auto* table = assign_table(&cnt);
        for (size_t i = 0; i < cnt; ++i)
          if (table[i].first == op) {
            auto* as = ast().make<Assign>(l, table[i].second);
            u64 left = get_u(a, t, "left", ps_, loc), right = get_u(a, t, "right", ps_, loc);
            if (left && read_node(left, loc).kind == NK_COMMA) as->lhs = comma_exprs(left, loc);  // `a, b = ...`
            else as->lhs.push_back(need_expr(left, loc, "the left side of an assignment"));
            if (right && read_node(right, loc).kind == NK_COMMA) as->rhs = comma_exprs(right, loc);
            else as->rhs.push_back(need_expr(right, loc, "the right side of an assignment"));
            if (as->lhs.empty() || as->rhs.empty()) err(loc, "compiler_get_code: an assignment with an empty side");
            return as;
          }
        break;
      }
      case NK_IF: {
        Type* t = node_type("Code_If");
        u64 flags = get_u(a, t, "if_flags", 4, loc);
        if (flags & IF_SWITCH) return switch_stmt(a, l, flags, loc);
        if (flags & IF_STATIC) {
          auto* si = ast().make<StaticIf>(l, need_expr(get_u(a, t, "condition", ps_, loc), loc, "Code_If.condition"));
          if (!get_u(a, t, "then_block", ps_, loc)) err(loc, "compiler_get_code: Code_If.then_block is null");
          si->then_s = branch_stmts(get_u(a, t, "then_block", ps_, loc), loc);
          si->else_s = branch_stmts(get_u(a, t, "else_block", ps_, loc), loc);
          return si;
        }
        Expr* c = need_expr(get_u(a, t, "condition", ps_, loc), loc, "Code_If.condition");
        Stmt* th = node_stmt(get_u(a, t, "then_block", ps_, loc), loc);
        if (!th) err(loc, "compiler_get_code: Code_If.then_block is null");
        return ast().make<If>(l, c, th, node_stmt(get_u(a, t, "else_block", ps_, loc), loc));
      }
      case NK_WHILE: {
        Type* t = node_type("Code_While");
        Expr* c = need_expr(get_u(a, t, "condition", ps_, loc), loc, "Code_While.condition");
        Stmt* body = node_stmt(get_u(a, t, "block", ps_, loc), loc);
        if (!body) err(loc, "compiler_get_code: Code_While.block is null");
        return ast().make<While>(l, c, body);
      }
      case NK_FOR: {
        Type* t = node_type("Code_For");
        auto* f = ast().make<For>(l);
        std::string it = get_str(a, t, "ident_name", loc), ix = get_str(a, t, "index_name", loc);
        f->it_name = it.empty() ? "it" : it;
        f->index_name = ix.empty() ? "it_index" : ix;
        f->named = f->it_name != "it" || f->index_name != "it_index";
        u64 flags = get_u(a, t, "flags", 4, loc);
        f->by_pointer = flags & 1;
        f->reverse = flags & 2;
        Expr* lo = need_expr(get_u(a, t, "iteration_expression", ps_, loc), loc, "Code_For.iteration_expression");
        u64 hi = get_u(a, t, "iteration_expression_right", ps_, loc);
        if (hi) {
          f->range_lo = lo;
          f->range_hi = node_expr(hi, loc);
        } else {
          f->iterable = lo;
        }
        f->body = node_stmt(get_u(a, t, "block", ps_, loc), loc);
        if (!f->body) err(loc, "compiler_get_code: Code_For.block is null");
        return f;
      }
      case NK_RETURN: {
        Type* t = node_type("Code_Return");
        Type* argt = node_type("Code_Argument");
        auto* r = ast().make<Return>(l);
        r->backtick = backtick(a, loc);
        u64 p = a + (u64)field(t, "arguments_unsorted");
        i64 cnt = (i64)load_u(at(p, 8, loc), 8);
        u64 data = load_u(at(p + 8, ps_, loc), ps_);
        for (i64 i = 0; i < cnt; ++i)
          r->values.push_back(need_expr(get_u(data + (u64)(i * sz(argt)), argt, "expression", ps_, loc), loc,
                                        "Code_Argument.expression"));
        return r;
      }
      case NK_BREAK: case NK_CONTINUE: {
        auto* bc = ast().make<BreakContinue>(n.kind == NK_BREAK ? NK::Break : NK::Continue, l,
                                             get_str(a, node_type("Code_Break_Continue"), "label", loc));
        bc->backtick = backtick(a, loc);
        return bc;
      }
      case NK_DEFER: {
        Stmt* body = node_stmt(get_u(a, node_type("Code_Defer"), "statement", ps_, loc), loc);
        if (!body) err(loc, "compiler_get_code: Code_Defer.statement is null");
        auto* d = ast().make<Defer>(l, body);
        d->backtick = backtick(a, loc);
        return d;
      }
      case NK_DIRECTIVE: {
        Type* t = node_type("Code_Directive");
        std::string dname = get_str(a, t, "name", loc);
        if (dname == "place") {  // a struct member `#place m;`
          u64 x = get_u(a, t, "expression", ps_, loc);
          if (!x || read_node(x, loc).kind != NK_IDENT)
            err(loc, "compiler_get_code: the expression of #place must be a Code_Ident (the member)");
          auto* d = ast().make<Decl>(l);
          d->place_name = get_str(x, node_type("Code_Ident"), "name", loc);
          if (d->place_name.empty()) err(loc, "compiler_get_code: #place's Code_Ident has no name");
          return d;
        }
        if ((dname == "import" && n.src && n.src->kind == NK::Import) || dname == "load") {
          // (the module or file was loaded with the code it came from)
          std::string text = name_operand(get_u(a, t, "expression", ps_, loc), dname, loc);
          bool same = n.src && (n.src->kind == NK::Import ? static_cast<const Import*>(n.src)->module == text
                                                          : n.src->kind == NK::Load && static_cast<const Load*>(n.src)->path == text);
          if (!same)
            err(loc, "compiler_get_code: #", dname, " \"", text, "\" where the code did not have it (modules and files "
                "are loaded before compile time: an #", dname, " can only stay as it was)");
          return static_cast<Stmt*>(n.src);
        }
        if (dname != "insert") break;
        auto* ins = ast().make<Insert>(l, need_expr(get_u(a, t, "expression", ps_, loc), loc, "#insert's expression"));
        Type* it = node_type("Code_Directive_Insert");
        ins->remove_code = option_block(get_u(a, it, "remove_block", ps_, loc), "remove", loc);
        ins->break_code = option_block(get_u(a, it, "break_block", ps_, loc), "break", loc);
        ins->continue_code = option_block(get_u(a, it, "continue_block", ps_, loc), "continue", loc);
        if (n.src && n.src->kind == NK::Insert) {
          auto* from = static_cast<const Insert*>(n.src);
          ins->insert_scope = from->insert_scope;
          ins->scope_target = from->scope_target;
        }
        return ins;
      }
      case NK_USING:
        return ast().make<UsingStmt>(l, need_expr(get_u(a, node_type("Code_Using"), "expression", ps_, loc), loc,
                                                  "Code_Using.expression"));
      case NK_PUSH_CONTEXT: {
        Type* t = node_type("Code_Push_Context");
        Expr* c = need_expr(get_u(a, t, "context_expression", ps_, loc), loc, "Code_Push_Context.context_expression");
        u64 b = get_u(a, t, "block", ps_, loc);
        if (!b || read_node(b, loc).kind != NK_BLOCK) err(loc, "compiler_get_code: Code_Push_Context.block must be a Code_Block");
        return ast().make<PushContext>(l, c, static_cast<Block*>(node_stmt(b, loc)));
      }
      case NK_CASE:
        err(loc, "compiler_get_code: a Code_Case outside a switch (the then_block of a Code_If with if_flags .SWITCH)");
      default:
        break;
    }
    return ast().make<ExprStmt>(l, node_expr(a, loc));
  }

  // A Code_Declaration's flags, notes, alignment and backtick, on d.
  void decl_flags(Decl* d, u64 a, SourceLoc loc) {
    Type* t = node_type("Code_Declaration");
    u64 flags = get_u(a, t, "flags", 4, loc);
    d->is_const = flags & DECL_CONSTANT;
    d->uninit = flags & DECL_UNINIT;
    d->is_using = flags & DECL_USING;
    d->is_as = flags & DECL_AS;
    if (d->is_using && d->is_const) err(loc, "compiler_get_code: a Code_Declaration with both IS_CONSTANT and USING");
    d->notes = get_notes(a, t, "notes", loc);
    if (u64 al = get_u(a, t, "alignment", ps_, loc)) d->align = node_expr(al, loc);
    d->backtick = backtick(a, loc);
  }
  // The expressions of a Code_Comma_Separated_Arguments.
  std::vector<Expr*> comma_exprs(u64 a, SourceLoc loc) {
    if (read_node(a, loc).kind != NK_COMMA) return {node_expr(a, loc)};
    std::vector<Expr*> out;
    for (u64 x : get_node_view(a, node_type("Code_Comma_Separated_Arguments"), "arguments", loc))
      out.push_back(need_expr(x, loc, "a Code_Comma_Separated_Arguments argument"));
    if (out.empty()) err(loc, "compiler_get_code: a Code_Comma_Separated_Arguments without arguments");
    return out;
  }

  Val nodes_to_code(u64 root, SourceLoc loc) {
    if (!root) err(loc, "compiler_get_code: the root is null");
    nodes_code_ = 0;
    NodeIn n = read_node(root, loc);
    Expr* e = nullptr;
    Block* b = nullptr;
    bool stmt = is_stmt_node(root, n);
    if (!stmt) {
      e = node_expr(root, loc);
    } else {
      Stmt* s = node_stmt(root, loc);
      if (s->kind == NK::Block) {
        b = static_cast<Block*>(s);
      } else {
        b = ast().make<Block>(s->loc);
        b->stmts.push_back(s);
      }
    }
    Val v(8);
    store_u(v.data(), 8, (u64)in_.host.make_code(e, b, nodes_code_));
    return v;
  }

  // ---- the message loop (module Compiler)

  // `[] *Code_Note` of `notes`, at member f of the struct at a.
  void put_notes(u64 a, Type* t, const char* f, const std::vector<std::string>& notes, SourceLoc loc) {
    std::vector<u64> ns;
    for (const std::string& n : notes) {
      u64 x = new_node("Code_Note", 18, nullptr, 0, loc);
      put_str(x, node_type("Code_Note"), "text", n, loc);
      ns.push_back(x);
    }
    put_node_view(a, t, f, ns, loc);
  }

  // Messages: one Code_Procedure_Header per procedure (a declaration's
  // expression, and the header of its body once that is checked).
  std::unordered_map<const ProcLit*, u64> header_nodes_;
  void put_enclosing_load(u64 a, SourceLoc at, SourceLoc loc) {
    if (auto f = file_messages_.find(at.file); f != file_messages_.end() && at.line)
      put_u(a, node_type("Code_Node"), "enclosing_load", ps_, f->second, loc);
  }
  u64 message_header(const ProcLit* p, const std::string& name, SourceLoc loc) {
    auto it = header_nodes_.find(p);
    if (it != header_nodes_.end()) return it->second;
    TypingMode mode(*this, nullptr, true);
    u64 h = header_node(p, name, 0, loc, false);
    put_enclosing_load(h, p->loc, loc);
    header_nodes_[p] = h;
    return h;
  }
  // A checked procedure body (for .TYPECHECKED), as typechecked nodes.
  u64 message_body(const ProcLit* p, SourceLoc loc) {
    TypingMode mode(*this, nullptr, true);
    u64 h = message_header(p, p->name, loc);
    Type* ht = node_type("Code_Procedure_Header");
    if (u64 b = get_u(h, ht, "body_or_null", ps_, loc)) return b;
    // The parameters (now declared) resolve to the header's arguments.
    std::vector<u64> args = get_node_view(h, ht, "arguments", loc);
    for (size_t i = 0; i < p->params.size() && i < args.size(); ++i)
      for (Symbol* sym : p->params[i]->syms)
        if (sym) decl_nodes_[sym] = args[i];
    u64 b = body_node(h, p->body, 0, loc);
    put_enclosing_load(b, p->body->loc, loc);
    put_u(h, ht, "body_or_null", ps_, b, loc);
    return b;
  }

  // A top-level declaration as a Code_Declaration (for .TYPECHECKED).
  u64 declaration_node(Symbol* s, SourceLoc loc) {
    Decl* d = s->decl;
    TypingMode mode(*this, nullptr, true);
    u64 a = new_node("Code_Declaration", NK_DECLARATION, d, 0, loc);
    decl_nodes_[s] = a;  // (before its parts, which may name it)
    Type* t = node_type("Code_Declaration");
    Type* base = node_type("Code_Node");
    if (d) {
      put_u(a, base, "l0", 4, s->loc.line, loc);
      put_u(a, base, "c0", 4, s->loc.col, loc);
    }
    put_enclosing_load(a, s->loc, loc);
    put_str(a, t, "name", s->name, loc);
    bool is_const = d && d->is_const;
    put_u(a, t, "flags", 4, is_const ? 1 : 0, loc);
    Expr* value = d && s->decl_index < d->values.size() ? d->values[s->decl_index] : nullptr;
    std::vector<std::string> notes;
    if (d) notes = d->notes;
    switch (s->kind) {
      case SymKind::Proc: case SymKind::PolyProc: {
        ProcLit* p = s->kind == SymKind::Proc ? s->proc : (value && value->kind == NK::ProcLit ? static_cast<ProcLit*>(value) : nullptr);
        u64 h;
        Type* ht = node_type("Code_Procedure_Header");
        if (p) {
          h = message_header(p, s->name, loc);
          notes.insert(notes.end(), p->notes.begin(), p->notes.end());
        } else {
          h = new_node("Code_Procedure_Header", NK_PROCEDURE_HEADER, nullptr, 0, loc);
          put_str(h, ht, "name", s->name, loc);
        }
        if (s->kind == SymKind::PolyProc)
          put_u(h, ht, "procedure_flags", 4, get_u(h, ht, "procedure_flags", 4, loc) | PH_POLY, loc);
        if (s->kind == SymKind::Proc && s->type) {
          put_u(h, base, "type", ps_, in_.type_id(s->type), loc);
          put_u(a, base, "type", ps_, in_.type_id(s->type), loc);
        }
        put_u(a, t, "expression", ps_, h, loc);
        break;
      }
      case SymKind::Type: case SymKind::PolyStruct: {
        put_u(a, base, "type", ps_, in_.type_id(in_.T.type_t), loc);
        Type* defined = s->kind == SymKind::Type ? s->cv.t : nullptr;
        if (defined) notes.insert(notes.end(), defined->struct_notes.begin(), defined->struct_notes.end());
        if (defined && conc(defined)->kind == TypeKind::Struct) {
          u64 x = value && value->kind == NK::StructDef ? struct_node(static_cast<StructDef*>(value), 0, loc)
                                                        : new_node("Code_Struct", NK_STRUCT, value, 0, loc);
          put_u(x, node_type("Code_Struct"), "defined_type", ps_, in_.type_id(defined), loc);
          put_u(x, base, "type", ps_, in_.type_id(in_.T.type_t), loc);
          put_u(a, t, "expression", ps_, x, loc);
        } else if (value) {
          put_u(a, t, "expression", ps_, expr_nodes(value, 0, loc), loc);
        }
        break;
      }
      default:
        if (Type* st = reported_type(s->type)) put_u(a, base, "type", ps_, in_.type_id(st), loc);
        if (d && d->type_expr) put_u(a, t, "type_inst", ps_, expr_nodes(d->type_expr, 0, loc), loc);
        if (value) put_u(a, t, "expression", ps_, expr_nodes(value, 0, loc), loc);
        break;
    }
    put_notes(a, t, "notes", notes, loc);
    return a;
  }

  std::map<std::pair<int64_t, int>, u64> import_messages_;  // (workspace, module unit) -> its Message_Import
  std::unordered_map<uint32_t, u64> file_messages_;  // source file -> its Message_File

  Val wait_for_message(SourceLoc loc) {
    InterpHost::CompilerMessage m = in_.host.compiler_next_message(loc);
    const char* tn = m.kind == 4   ? "Message_Typechecked"
                     : m.kind == 3 ? "Message_Phase"
                     : m.kind == 2 ? "Message_Import"
                     : m.kind == 1 ? "Message_File"
                                   : "Message_Complete";
    Type* t = node_type(tn);
    u64 a = heap_alloc(sz(t), loc, al(t));
    std::memset(at(a, sz(t), loc), 0, (size_t)sz(t));
    Type* base = node_type("Message");
    put_u(a, base, "kind", 4, (u64)m.kind, loc);
    put_u(a, base, "workspace", 8, (u64)m.workspace, loc);
    if (m.kind == 5) put_u(a, t, "error_code", 4, (u64)(uint32_t)m.error_code, loc);
    if (m.kind == 3) {
      put_u(a, t, "phase", 4, (u64)m.phase, loc);
      put_str(a, t, "executable_name", m.executable_name, loc);
      put_u(a, t, "executable_write_failed", 1, m.write_failed ? 1 : 0, loc);
    }
    if (m.kind == 2) {
      put_str(a, t, "module_name", m.name, loc);
      put_str(a, t, "fully_pathed_filename", m.path, loc);
      import_messages_[{m.workspace, m.unit}] = a;
    }
    if (m.kind == 1) {
      put_str(a, t, "fully_pathed_filename", m.path, loc);
      auto it = import_messages_.find({m.workspace, m.unit});
      if (m.unit && it != import_messages_.end()) put_u(a, t, "enclosing_import", ps_, it->second, loc);
      file_messages_[m.file] = a;
    }
    if (m.kind == 4) {
      Type* item = conc(field_type(t, "declarations"))->elem;  // Typechecked(Code_Declaration)
      in_.host.prepare_type(item);  // (laid out also when the program never names it)
      int64_t isz = sz(item);
      u64 items = m.declarations.empty() ? 0 : heap_alloc((i64)m.declarations.size() * isz, loc, al(item));
      for (size_t i = 0; i < m.declarations.size(); ++i) {
        u64 ip = items + i * (u64)isz;
        std::memset(at(ip, isz, loc), 0, (size_t)isz);
        put_u(ip, item, "expression", ps_, declaration_for(m.declarations[i], loc), loc);
      }
      u64 p = a + (u64)field(t, "declarations");
      store_u(at(p, 8, loc), 8, m.declarations.size());
      store_u(at(p + 8, ps_, loc), ps_, items);
      Type* bitem = conc(field_type(t, "procedure_bodies"))->elem;  // Typechecked(Code_Procedure_Body)
      in_.host.prepare_type(bitem);
      int64_t bsz = sz(bitem);
      u64 bodies = m.bodies.empty() ? 0 : heap_alloc((i64)m.bodies.size() * bsz, loc, al(bitem));
      for (size_t i = 0; i < m.bodies.size(); ++i) {
        u64 ip = bodies + i * (u64)bsz;
        std::memset(at(ip, bsz, loc), 0, (size_t)bsz);
        put_u(ip, bitem, "expression", ps_, message_body(m.bodies[i], loc), loc);
      }
      u64 q = a + (u64)field(t, "procedure_bodies");
      store_u(at(q, 8, loc), 8, m.bodies.size());
      store_u(at(q + 8, ps_, loc), ps_, bodies);
    }
    return make_ptr(a);
  }

  // ------------------------------------------------------------------ default values

  bool needs_default(Type* t) {
    t = conc(t);
    if (!t->is_struct() && !t->is_fixed_array()) return false;
    auto it = needs_default_.find(t);
    if (it != needs_default_.end()) return it->second;
    bool r = false;
    if (t->is_fixed_array()) {
      r = t->count > 0 && needs_default(t->elem);
    } else if (!t->is_union) {
      for (auto& f : t->fields) r |= f.default_value != nullptr || needs_default(f.type);
    }
    return needs_default_[t] = r;
  }

  // The initial value of a variable of type t, honoring struct member defaults.
  Val default_val(Type* t, SourceLoc loc) {
    t = conc(t);
    if (!needs_default(t)) return Val(sz(t));
    auto it = defaults_.find(t);
    if (it != defaults_.end()) return it->second;
    Val v(sz(t));
    if (t->is_fixed_array()) {
      Val e = default_val(t->elem, loc);
      for (int64_t i = 0; i < t->count; ++i) std::memcpy(v.data() + i * e.size(), e.data(), (size_t)e.size());
    } else {
      for (auto& f : t->fields) {
        if (f.uninit) continue;
        Val fv;
        if (f.default_value) fv = eval(f.default_value);
        else if (needs_default(f.type)) fv = default_val(f.type, loc);
        else continue;
        std::memcpy(v.data() + f.offset, fv.data(), (size_t)fv.size());
      }
    }
    defaults_[t] = v;
    return v;
  }

  // ------------------------------------------------------------------ variables

  u64 global_addr(Symbol* s, SourceLoc loc) {
    auto it = globals_.find(s);
    if (it != globals_.end()) return it->second;
    if (!s->extern_name.empty())
      err(loc, "'", s->name, "' is declared #elsewhere: it does not exist at compile time");
    // Each evaluation starts from the initial values; writes are not kept.
    u64 a = alloc(static_, sz(s->type), std::max(al(s->type), s->align), loc);
    globals_[s] = a;
    if (s->decl && s->decl->uninit) return a;
    Val v = s->init ? eval(s->init) : default_val(s->type, loc);
    if (s->init && conc(s->init->type) != conc(s->type)) v = convert(v, s->init->type, s->type, loc);
    store(a, v, loc);
    return a;
  }

  // The current Context: the default context's global until a push_context.
  u64 context_addr(SourceLoc loc) {
    if (!context_) {
      Symbol* dc = in_.host.default_context();
      if (!dc) err(loc, "internal error: the context is used but was not set up");
      context_ = global_addr(dc, loc);
    }
    return context_;
  }

  u64 var_addr(Symbol* s, SourceLoc loc) {
    if (s->is_context) return context_addr(loc);
    if (s->is_global) return global_addr(s, loc);
    auto& vars = frames_.back()->vars;
    if (s->interp_slot < 0 || (size_t)s->interp_slot >= vars.size() || !vars[(size_t)s->interp_slot])
      err(loc, "'", s->name, "' is a local variable of the enclosing procedure; it does not exist during "
          "compile-time execution");
    return vars[(size_t)s->interp_slot];
  }

  // Makes local variable `s` of the current procedure live at address `a`.
  void bind(Symbol* s, u64 a) {
    if (s->interp_slot < 0) s->interp_slot = in_.slot_counts[s->owner]++;
    auto& vars = frames_.back()->vars;
    if ((size_t)s->interp_slot >= vars.size()) vars.resize((size_t)s->interp_slot + 1, 0);
    vars[(size_t)s->interp_slot] = a;
  }

  // ------------------------------------------------------------------ statements

  Flow exec_scoped(Stmt* const* stmts, size_t n) {
    Frame& f = *frames_.back();
    size_t mark = stack_.bytes.size();
    size_t defer_mark = f.defers.size();
    Flow fl = Flow::Normal;
    for (size_t i = 0; i < n; ++i) {
      fl = exec(stmts[i]);
      if (fl != Flow::Normal) break;
    }
    if (f.defers.size() > defer_mark) {
      Stmt* target = flow_target_;
      for (size_t j = f.defers.size(); j-- > defer_mark;) exec_body(f.defers[j]);  // they cannot break or return
      f.defers.resize(defer_mark);
      flow_target_ = target;
    }
    stack_.bytes.resize(mark);  // the scope's locals and temporaries
    return fl;
  }
  Flow exec_scoped(const std::vector<Stmt*>& stmts) { return exec_scoped(stmts.data(), stmts.size()); }
  Flow exec_body(Stmt* s) {
    if (s->kind == NK::Block) return exec_scoped(static_cast<Block*>(s)->stmts);
    return exec_scoped(&s, 1);
  }

  // A loop's view of the flow out of its body: true if the loop must stop
  // (break out of it, or something leaving it entirely).
  bool loop_exit(Flow& fl, Stmt* loop) {
    if (fl == Flow::Normal) return false;
    if ((fl == Flow::Break || fl == Flow::Continue) && flow_target_ == loop) {
      bool brk = fl == Flow::Break;
      fl = Flow::Normal;
      return brk;
    }
    return true;
  }

  Flow exec(Stmt* s) {
    step(s->loc);
    size_t args_mark = args_.size();
    try {
      return exec_inner(s);
    } catch (const FlowEscape& fe) {  // out of a macro expansion inside this statement's expressions
      args_.resize(args_mark);
      return fe.flow;
    }
  }

  ActiveExpansion& active_expansion(MacroExpansion* x, SourceLoc loc) {
    for (size_t i = expansions_.size(); i-- > 0;)
      if (expansions_[i].x == x) return expansions_[i];
    err(loc, "internal error: macro expansion is not active");
  }

  // An inlined #expand macro: runs its statements; its value is set by a
  // `return` in it (Return::expand_target).
  Val eval_expansion(MacroExpansion* x) {
    Frame& f = *frames_.back();
    size_t mark = f.defers.size();
    Val result(sz(x->type));
    expansions_.push_back({x, &mark, &result});
    Flow fl = Flow::Normal;
    for (Stmt* st : x->body->stmts) {
      fl = exec(st);
      if (fl != Flow::Normal) break;
    }
    if (fl == Flow::Break && flow_target_ == x->body) fl = Flow::Normal;  // the macro returned
    if (f.defers.size() > mark) {
      Stmt* target = flow_target_;
      for (size_t j = f.defers.size(); j-- > mark;) exec_body(f.defers[j]);
      f.defers.resize(mark);
      flow_target_ = target;
    }
    expansions_.pop_back();
    // Locals of the expansion stay on the stack until the caller's scope ends:
    // `x := ... declares variables of that scope.
    if (fl != Flow::Normal) throw FlowEscape{fl};
    return result;
  }

  Flow exec_inner(Stmt* s) {
    switch (s->kind) {
      case NK::Block: return exec_scoped(static_cast<Block*>(s)->stmts);
      case NK::ExprStmt: {
        Expr* e = static_cast<ExprStmt*>(s)->expr;
        if (e->kind != NK::Directive) eval_any(e);  // #assert / #run: done by the checker
        return Flow::Normal;
      }
      case NK::Decl: {
        auto* d = static_cast<Decl*>(s);
        exec_decl(d);
        for (Stmt* x : d->extra_stmts) {
          Flow fl = exec(x);
          if (fl != Flow::Normal) return fl;
        }
        return Flow::Normal;
      }
      case NK::Using: return Flow::Normal;
      case NK::Assign: exec_assign(static_cast<Assign*>(s)); return Flow::Normal;
      case NK::If: {
        auto* i = static_cast<If*>(s);
        if (truth(eval(i->cond), i->cond->type)) return exec_body(i->then_s);
        if (i->else_s) return exec_body(i->else_s);
        return Flow::Normal;
      }
      case NK::Switch: return exec_switch(static_cast<Switch*>(s));
      case NK::While: {
        auto* w = static_cast<While*>(s);
        for (;;) {
          step(w->loc);
          size_t mark = stack_.bytes.size();
          bool c = truth(eval(w->cond), w->cond->type);
          stack_.bytes.resize(mark);
          if (!c) return Flow::Normal;
          Flow fl = exec_body(w->body);
          if (loop_exit(fl, w)) return fl;
        }
      }
      case NK::For: return exec_for(static_cast<For*>(s));
      case NK::Remove: return exec_remove(static_cast<Remove*>(s));
      case NK::Return: return exec_return(static_cast<Return*>(s));
      case NK::Break:
      case NK::Continue:
        if (static_cast<BreakContinue*>(s)->lowered) return exec(static_cast<BreakContinue*>(s)->lowered);
        if (static_cast<BreakContinue*>(s)->leave) {  // `break x` of a for_expansion loop
          flow_target_ = static_cast<BreakContinue*>(s)->leave->body;
          return Flow::Break;
        }
        flow_target_ = static_cast<BreakContinue*>(s)->target;
        return s->kind == NK::Break ? Flow::Break : Flow::Continue;
      case NK::Defer: {
        auto* d = static_cast<Defer*>(s);
        if (d->backtick) {  // `defer: runs when the macro caller's scope ends
          ActiveExpansion& a = active_expansion(d->target, d->loc);
          auto& defers = frames_.back()->defers;
          defers.insert(defers.begin() + (std::ptrdiff_t)*a.defer_mark, d->body);
          ++*a.defer_mark;
          return Flow::Normal;
        }
        frames_.back()->defers.push_back(d->body);
        return Flow::Normal;
      }
      case NK::Insert:  // inserted code runs in place
        for (Stmt* x : static_cast<Insert*>(s)->result->stmts) {
          Flow fl = exec(x);
          if (fl != Flow::Normal) return fl;
        }
        return Flow::Normal;
      case NK::StaticIf: {
        auto* si = static_cast<StaticIf*>(s);
        for (Stmt* x : si->taken == 1 ? si->then_s : si->else_s) {
          Flow fl = exec(x);
          if (fl != Flow::Normal) return fl;
        }
        return Flow::Normal;
      }
      case NK::Asm:
        err(s->loc, "#asm cannot run during compile-time execution (it is code for the target machine)");
      case NK::PushContext: {
        auto* pc = static_cast<PushContext*>(s);
        Val v = eval(pc->ctx);  // the block runs with a copy of the context it was given
        u64 ctx = alloc_stack(pc->ctx->type, pc->loc);
        store(ctx, v, pc->loc);
        struct Restore {
          u64& cur;
          u64 old;
          ~Restore() { cur = old; }
        } restore{context_, context_addr(pc->loc)};
        context_ = ctx;
        return exec_body(pc->body);  // runs the block's defers before the context is restored
      }
      default:
        err(s->loc, "internal error: unexpected statement during compile-time execution");
    }
  }

  // The values of a declaration or assignment whose right side is one
  // multi-value call, converted to the target types.
  std::vector<Val> tuple_values(Expr* call, const std::vector<Type*>& to) {
    Val tup = eval(call);
    Type* tt = call->type;
    std::vector<Val> out;
    for (size_t i = 0; i < to.size(); ++i) {
      Val v(sz(tt->elems[i]));
      std::memcpy(v.data(), tup.data() + tuple_off(tt, i), (size_t)v.size());
      out.push_back(convert(v, tt->elems[i], to[i], call->loc));
    }
    return out;
  }

  void exec_decl(Decl* d) {
    if (d->is_const) return;
    if (d->syms.size() == 1) {
      Symbol* s = d->syms[0];
      if (!d->values.empty()) {
        Val v = eval(d->values[0]);
        u64 a = alloc_var(s, d->loc);
        bind(s, a);
        store(a, v, d->loc);
      } else {
        u64 a = alloc_var(s, d->loc);
        bind(s, a);
        if (!d->uninit && needs_default(s->type)) store(a, default_val(s->type, d->loc), d->loc);
      }
      return;
    }
    std::vector<Val> vals;
    if (d->values.size() == 1 && d->names.size() > 1) {
      std::vector<Type*> to;
      for (Symbol* s : d->syms) to.push_back(s->type);
      vals = tuple_values(d->values[0], to);
    } else {
      for (Expr* v : d->values) vals.push_back(eval(v));
    }
    for (size_t i = 0; i < d->syms.size(); ++i) {
      Symbol* s = d->syms[i];
      u64 a = alloc_var(s, d->loc);
      bind(s, a);
      if (!vals.empty()) store(a, vals[i], d->loc);
      else if (!d->uninit && needs_default(s->type)) store(a, default_val(s->type, d->loc), d->loc);
    }
  }

  void exec_assign(Assign* a) {
    if (a->overload_call) return eval_any(a->overload_call);
    if (a->op == Tok::Eq) {
      if (a->rhs.size() == 1 && a->lhs.size() > 1) {
        std::vector<u64> addrs;
        std::vector<Type*> to;
        for (Expr* l : a->lhs) {
          addrs.push_back(lval(l));
          to.push_back(l->type);
        }
        std::vector<Val> vals = tuple_values(a->rhs[0], to);
        for (size_t i = 0; i < addrs.size(); ++i) store(addrs[i], vals[i], a->loc);
        return;
      }
      if (a->lhs.size() == 1) {
        Val v = eval(a->rhs[0]);
        store(lval(a->lhs[0]), v, a->loc);
        return;
      }
      // Parallel assignment: evaluate everything first.
      std::vector<Val> vals;
      for (Expr* r : a->rhs) vals.push_back(eval(r));
      std::vector<u64> addrs;
      for (Expr* l : a->lhs) addrs.push_back(lval(l));
      for (size_t i = 0; i < vals.size(); ++i) store(addrs[i], vals[i], a->loc);
      return;
    }
    Expr* l = a->lhs[0];
    Expr* r = a->rhs[0];
    u64 addr = lval(l);
    Val cur = load(addr, l->type, a->loc);
    Val rv = eval(r);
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
      case Tok::RotlEq: op = BinOp::Rotl; break;
      case Tok::RotrEq: op = BinOp::Rotr; break;
      default: op = BinOp::Shr; break;
    }
    store(addr, arith(op, cur, rv, l->type, r->type, a->loc), a->loc);
  }

  bool equal(const Val& a, const Val& b, Type* t, SourceLoc loc) {
    t = conc(t);
    if (t->kind == TypeKind::String) return read_string(a, loc) == read_string(b, loc);
    if (t->kind == TypeKind::Float) return get_float(a, t) == get_float(b, t);
    if (t->kind == TypeKind::Bool) return (a.data()[0] != 0) == (b.data()[0] != 0);
    return get_int(a, t) == get_int(b, t);
  }

  Flow exec_switch(Switch* sw) {
    Val v = eval(sw->subject);
    Type* t = sw->subject->type;
    int start = -1, fallback = -1;
    for (size_t i = 0; i < sw->cases.size() && start < 0; ++i) {
      if (sw->cases[i].values.empty()) fallback = (int)i;
      for (Expr* cv : sw->cases[i].values)
        if (equal(v, eval(cv), t, cv->loc)) {
          start = (int)i;
          break;
        }
    }
    if (start < 0) start = fallback;
    if (start < 0) return Flow::Normal;
    for (size_t i = (size_t)start; i < sw->cases.size(); ++i) {
      Flow fl = exec_scoped(sw->cases[i].body);
      if (fl != Flow::Normal) return fl;
      if (!sw->cases[i].fallthrough) break;
    }
    return Flow::Normal;
  }

  // Active array loops with `remove it`: the array's address and the index variable.
  std::unordered_map<For*, std::pair<u64, u64>> remove_loops_;

  Flow exec_remove(Remove* r) {
    if (r->lowered) return exec(r->lowered);
    For* f = r->target;
    auto [arr, idx_a] = remove_loops_.at(f);
    Type* et = conc(f->iterable->type)->elem;
    int64_t esz = sz(et);
    i64 count = load_i64(arr, r->loc);
    u64 data = load_ptr(arr + 8, r->loc);
    i64 i = load_i64(idx_a, r->loc);
    if (i < 0 || i >= count) err(r->loc, "remove: the element at index ", i, " is gone (count ", count, ")");
    std::memmove(at(data + (u64)(i * esz), esz, r->loc), at(data + (u64)((count - 1) * esz), esz, r->loc), (size_t)esz);
    store_i64(arr, count - 1, r->loc);
    if (!f->reverse) store_i64(idx_a, i - 1, r->loc);
    return Flow::Normal;
  }

  Flow exec_for(For* f) {
    if (f->expansion) return exec(f->expansion);  // a for_expansion
    u64 it_a = alloc_stack(f->it_sym->type, f->loc);
    u64 idx_a = alloc_stack(T.s64, f->loc);
    bind(f->it_sym, it_a);
    if (f->index_sym) bind(f->index_sym, idx_a);
    if (f->range_lo) {
      Type* t = conc(f->range_lo->type);
      u64 lo = get_int(eval(f->range_lo), t);
      u64 hi = get_int(eval(f->range_hi), t);
      bool s = sgn(t);
      auto le = [&](u64 x, u64 y) { return s ? (i64)x <= (i64)y : x <= y; };
      if (!le(lo, hi)) return Flow::Normal;
      u64 last = f->reverse ? lo : hi;
      store(it_a, make_int(t, f->reverse ? hi : lo), f->loc);
      store_i64(idx_a, 0, f->loc);
      for (;;) {
        step(f->loc);
        Flow fl = exec_body(f->body);
        if (loop_exit(fl, f)) return fl;
        u64 cur = get_int(load(it_a, t, f->loc), t);
        if (f->reverse ? le(cur, last) : le(last, cur)) return Flow::Normal;
        store(it_a, make_int(t, f->reverse ? cur - 1 : cur + 1), f->loc);
        store_i64(idx_a, load_i64(idx_a, f->loc) + 1, f->loc);
      }
    }
    Type* at_t = conc(f->iterable->type);
    i64 count;
    u64 data;
    if (f->has_remove) {  // count and data are read again each iteration
      u64 arr = addr_of(f->iterable);
      auto saved = remove_loops_.find(f) != remove_loops_.end() ? std::optional(remove_loops_[f]) : std::nullopt;
      remove_loops_[f] = {arr, idx_a};
      int64_t esz = sz(at_t->elem);
      store_i64(idx_a, f->reverse ? load_i64(arr, f->loc) - 1 : 0, f->loc);
      Flow result = Flow::Normal;
      for (;;) {
        i64 i = load_i64(idx_a, f->loc);
        if (f->reverse ? i < 0 : i >= load_i64(arr, f->loc)) break;
        step(f->loc);
        u64 ep = load_ptr(arr + 8, f->loc) + (u64)(i * esz);
        store(it_a, f->by_pointer ? make_ptr(ep) : load(ep, at_t->elem, f->iterable->loc), f->loc);
        Flow fl = exec_body(f->body);
        if (loop_exit(fl, f)) {
          result = fl;
          break;
        }
        i64 cur = load_i64(idx_a, f->loc);
        store_i64(idx_a, f->reverse ? cur - 1 : cur + 1, f->loc);
      }
      if (saved) remove_loops_[f] = *saved;
      else remove_loops_.erase(f);
      return result;
    }
    if (at_t->is_fixed_array()) {
      data = addr_of(f->iterable);
      count = at_t->count;
    } else {
      std::tie(count, data) = view_parts(eval(f->iterable));
    }
    int64_t esz = sz(at_t->elem);
    store_i64(idx_a, f->reverse ? count - 1 : 0, f->loc);
    for (;;) {
      i64 i = load_i64(idx_a, f->loc);
      if (f->reverse ? i < 0 : i >= count) return Flow::Normal;
      step(f->loc);
      u64 ep = data + (u64)(i * esz);
      store(it_a, f->by_pointer ? make_ptr(ep) : load(ep, at_t->elem, f->iterable->loc), f->loc);
      Flow fl = exec_body(f->body);
      if (loop_exit(fl, f)) return fl;
      i64 cur = load_i64(idx_a, f->loc);
      store_i64(idx_a, f->reverse ? cur - 1 : cur + 1, f->loc);
    }
  }

  Flow exec_return(Return* r) {
    if (r->expand_target) {  // leaves the macro expansion with its value
      ActiveExpansion& a = active_expansion(r->expand_target, r->loc);
      if (!r->values.empty()) *a.result = return_value(r, r->expand_target->macro->type->returns);
      flow_target_ = r->expand_target->body;
      return Flow::Break;
    }
    Frame& f = *frames_.back();
    if (!f.proc->type->returns.empty()) f.ret = return_value(r, f.proc->type->returns);
    return Flow::Return;
  }

  // The value a return statement gives for results `rets` (a tuple if several).
  Val return_value(Return* r, const std::vector<Type*>& rets) {
    if (rets.size() == 1 || r->values.size() == 1) return eval(r->values[0]);
    Type* tt = T.tuple(rets);
    Val tup(tt->size);
    for (size_t i = 0; i < rets.size(); ++i) {
      Val v = eval(r->values[i]);
      std::memcpy(tup.data() + tuple_off(tt, i), v.data(), (size_t)v.size());
    }
    return tup;
  }

  // ------------------------------------------------------------------ addresses

  bool addressable(Expr* e) {
    if (e->is_const()) return false;
    switch (e->kind) {
      case NK::Ident: return static_cast<Ident*>(e)->sym->kind == SymKind::Var;
      case NK::Unary: return static_cast<Unary*>(e)->op == UnOp::Deref;
      case NK::Index: return true;
      case NK::Member: {
        auto* m = static_cast<Member*>(e);
        return m->mkind == MemberKind::Field || m->mkind == MemberKind::ArrayCount ||
               m->mkind == MemberKind::ArrayData || m->mkind == MemberKind::ArrayAllocated ||
               m->mkind == MemberKind::ArrayAllocator || m->mkind == MemberKind::StringCount ||
               m->mkind == MemberKind::StringData;
      }
      default: return false;
    }
  }

  // The address of any value: lvalues directly, other values in a temporary.
  u64 addr_of(Expr* e) {
    if (addressable(e)) return lval(e);
    Val v = eval(e);
    u64 a = alloc_stack(e->type, e->loc);
    store(a, v, e->loc);
    return a;
  }

  u64 lval(Expr* e) {
    switch (e->kind) {
      case NK::Ident: return var_addr(static_cast<Ident*>(e)->sym, e->loc);
      case NK::Unary: return get_ptr(eval(static_cast<Unary*>(e)->operand));
      case NK::Index: return index_addr(static_cast<Index*>(e));
      case NK::Member: return member_addr(static_cast<Member*>(e));
      default: break;
    }
    err(e->loc, "internal error: expression is not addressable");
  }

  u64 member_addr(Member* m) {
    u64 base = m->through_pointer ? get_ptr(eval(m->base)) : addr_of(m->base);
    Type* bt = m->through_pointer ? m->base->type->elem : m->base->type;
    switch (m->mkind) {
      case MemberKind::Field:
        for (int i : m->field_path) {
          base += (u64)bt->fields[i].offset;
          bt = bt->fields[i].type;
        }
        return base;
      case MemberKind::ArrayCount:
      case MemberKind::StringCount:
        return base;
      case MemberKind::ArrayData:
      case MemberKind::StringData:
        return base + 8;
      case MemberKind::ArrayAllocated:
        return base + (u64)dyn_allocated_off();
      case MemberKind::ArrayAllocator:
        return base + (u64)dyn_allocator_off();
      default:
        err(m->loc, "internal error: member is not addressable");
    }
  }

  u64 index_addr(Index* ix) {
    Type* bt = conc(ix->base->type);
    auto checked = [&](i64 i, i64 count) {
      if ((u64)i >= (u64)count)
        err(ix->loc, "array index ", i, " is out of bounds (count is ", count, ")");
    };
    switch (bt->kind) {
      case TypeKind::Array: {
        int64_t esz = sz(bt->elem);
        if (bt->is_fixed_array()) {
          u64 base = addr_of(ix->base);
          i64 i = (i64)get_int(eval(ix->index), ix->index->type);
          checked(i, bt->count);
          return base + (u64)(i * esz);
        }
        auto [count, data] = view_parts(eval(ix->base));
        i64 i = (i64)get_int(eval(ix->index), ix->index->type);
        checked(i, count);
        return data + (u64)(i * esz);
      }
      case TypeKind::String: {
        auto [count, data] = view_parts(eval(ix->base));
        i64 i = (i64)get_int(eval(ix->index), ix->index->type);
        checked(i, count);
        return data + (u64)i;
      }
      case TypeKind::Pointer: {
        u64 p = get_ptr(eval(ix->base));
        i64 i = (i64)get_int(eval(ix->index), ix->index->type);
        return trunc_bits(p + (u64)(i * sz(bt->elem)), ps_ * 8);
      }
      default:
        err(ix->loc, "internal error: bad index base");
    }
  }

  // ------------------------------------------------------------------ expressions

  // Evaluates an expression whose value may be void or unused.
  void eval_any(Expr* e) {
    if (e->is_const()) return;
    if (e->kind == NK::Call) {
      eval_call(static_cast<Call*>(e));
      return;
    }
    eval(e);
  }

  Val eval(Expr* e) {
    if (e->is_const()) return const_val(e->cv, e->type, e->loc);
    switch (e->kind) {
      case NK::Ident: {
        Symbol* s = static_cast<Ident*>(e)->sym;
        if (s->kind == SymKind::Proc) return make_ptr(in_.proc_id(s->proc));
        if (s->kind != SymKind::Var) err(e->loc, "internal error: '", s->name, "' has no value");
        return load(var_addr(s, e->loc), s->type, e->loc);
      }
      case NK::Unary: return eval_unary(static_cast<Unary*>(e));
      case NK::Binary: return eval_binary(static_cast<Binary*>(e));
      case NK::Call: return eval_call(static_cast<Call*>(e));
      case NK::Index: return load(index_addr(static_cast<Index*>(e)), e->type, e->loc);
      case NK::Member: return eval_member(static_cast<Member*>(e));
      case NK::Cast: {
        auto* c = static_cast<Cast*>(e);
        return conversion(c->operand, c->type, c->loc);
      }
      case NK::ImplicitConv: {
        auto* ic = static_cast<ImplicitConv*>(e);
        return conversion(ic->operand, ic->type, ic->loc);
      }
      case NK::TupleGet: {
        auto* g = static_cast<TupleGet*>(e);
        Val tup = eval(g->operand);
        Val v(sz(g->type));
        std::memcpy(v.data(), tup.data() + tuple_off(g->operand->type, (size_t)g->index), (size_t)v.size());
        return v;
      }
      case NK::StructLit: {
        auto* s = static_cast<StructLit*>(e);
        Type* t = s->type;
        Val v = t->is_union ? Val(sz(t)) : default_val(t, s->loc);
        if (t->has_place) {  // no defaults of members that overlap a given one (as codegen does)
          v = Val(sz(t));
          for (size_t i = 0; i < t->fields.size(); ++i) {
            const StructField& f = t->fields[i];
            bool overridden = false;
            for (size_t j = 0; j < s->field_values.size(); ++j)
              overridden |= j != i && s->field_values[j] && fields_overlap(t, i, j);
            if (overridden || f.uninit) continue;
            Val fv;
            if (f.default_value) fv = eval(f.default_value);
            else if (needs_default(f.type)) fv = default_val(f.type, s->loc);
            else continue;
            std::memcpy(v.data() + f.offset, fv.data(), (size_t)fv.size());
          }
        }
        for (size_t i = 0; i < s->field_values.size(); ++i) {
          if (!s->field_values[i]) continue;
          Val fv = eval(s->field_values[i]);
          std::memcpy(v.data() + t->fields[i].offset, fv.data(), (size_t)fv.size());
        }
        return v;
      }
      case NK::ArrayLit: {
        auto* a = static_cast<ArrayLit*>(e);
        Val v(sz(a->type));
        int64_t esz = sz(a->type->elem);
        for (size_t i = 0; i < a->elems.size(); ++i) {
          Val x = eval(a->elems[i]);
          std::memcpy(v.data() + (int64_t)i * esz, x.data(), (size_t)x.size());
        }
        return v;
      }
      case NK::ProcLit: return make_ptr(in_.proc_id(static_cast<ProcLit*>(e)));
      case NK::Expansion: return eval_expansion(static_cast<MacroExpansion*>(e));
      case NK::Ifx: {
        auto* x = static_cast<Ifx*>(e);
        return truth(eval(x->cond), x->cond->type) ? eval(x->then_e) : eval(x->else_e);
      }
      case NK::Directive:
        if (static_cast<DirectiveExpr*>(e)->name == "compile_time") return make_bool(true);
        err(e->loc, "this #run needs its own result (it is evaluated while it is being computed)");
      default:
        break;
    }
    err(e->loc, "internal error: cannot evaluate this expression at compile time");
  }

  Val eval_member(Member* m) {
    switch (m->mkind) {
      case MemberKind::Field: {
        if (m->through_pointer || addressable(m->base)) return load(member_addr(m), m->type, m->loc);
        Val b = eval(m->base);
        int64_t off = 0;
        Type* bt = m->base->type;
        for (int i : m->field_path) {
          off += bt->fields[i].offset;
          bt = bt->fields[i].type;
        }
        Val v(sz(m->type));
        std::memcpy(v.data(), b.data() + off, (size_t)v.size());
        return v;
      }
      case MemberKind::ArrayData:
        if (m->base->type->is_fixed_array() || (m->through_pointer && m->base->type->elem->is_fixed_array()))
          return m->through_pointer ? eval(m->base) : make_ptr(addr_of(m->base));
        [[fallthrough]];
      case MemberKind::ArrayCount:
      case MemberKind::ArrayAllocated:
      case MemberKind::StringCount:
      case MemberKind::StringData: {
        if (m->through_pointer) return load(member_addr(m), m->type, m->loc);
        Val b = eval(m->base);
        int64_t off = (m->mkind == MemberKind::ArrayCount || m->mkind == MemberKind::StringCount) ? 0
                      : m->mkind == MemberKind::ArrayAllocated                                    ? dyn_allocated_off()
                                                                                                  : 8;
        Val v(sz(m->type));
        std::memcpy(v.data(), b.data() + off, (size_t)v.size());
        return v;
      }
      case MemberKind::ArrayAllocator:
        return load(member_addr(m), m->type, m->loc);
      case MemberKind::AnyType:
      case MemberKind::AnyValue: {
        Val b = eval(m->base);
        return make_ptr(get_ptr(b, m->mkind == MemberKind::AnyType ? 0 : ps_));
      }
      default:
        err(m->loc, "internal error: unresolved member");
    }
  }

  Val eval_unary(Unary* u) {
    switch (u->op) {
      case UnOp::AddrOf:
        if (u->type->is_proc()) return eval(u->operand);
        return make_ptr(lval(u->operand));
      case UnOp::Deref: return load(get_ptr(eval(u->operand)), u->type, u->loc);
      case UnOp::Not: return make_bool(!truth(eval(u->operand), u->operand->type));
      case UnOp::Plus: return eval(u->operand);
      case UnOp::Neg: {
        Val v = eval(u->operand);
        Type* t = conc(u->type);
        if (t->kind == TypeKind::Float) return make_float(t, -get_float(v, t));
        return make_int(t, 0 - get_int(v, t));
      }
      case UnOp::BitNot: {
        Type* t = conc(u->type);
        return make_int(t, ~get_int(eval(u->operand), t));
      }
    }
    err(u->loc, "internal error: bad unary operator");
  }

  Val compare(BinOp op, const Val& a, const Val& b, Type* t, SourceLoc loc) {
    t = conc(t);
    if (t->kind == TypeKind::String) {
      bool eq = read_string(a, loc) == read_string(b, loc);
      return make_bool(op == BinOp::Eq ? eq : !eq);
    }
    int c;
    if (t->kind == TypeKind::Float) {
      double x = get_float(a, t), y = get_float(b, t);
      switch (op) {
        case BinOp::Eq: return make_bool(x == y);
        case BinOp::Ne: return make_bool(!(x == y));
        case BinOp::Lt: return make_bool(x < y);
        case BinOp::Le: return make_bool(x <= y);
        case BinOp::Gt: return make_bool(x > y);
        default: return make_bool(x >= y);
      }
    }
    if (t->kind == TypeKind::Bool) {
      int x = a.data()[0] != 0, y = b.data()[0] != 0;
      c = x < y ? -1 : x > y;
    } else if (sgn(t)) {
      i64 x = (i64)get_int(a, t), y = (i64)get_int(b, t);
      c = x < y ? -1 : x > y;
    } else {
      u64 x = get_int(a, t), y = get_int(b, t);
      c = x < y ? -1 : x > y;
    }
    switch (op) {
      case BinOp::Eq: return make_bool(c == 0);
      case BinOp::Ne: return make_bool(c != 0);
      case BinOp::Lt: return make_bool(c < 0);
      case BinOp::Le: return make_bool(c <= 0);
      case BinOp::Gt: return make_bool(c > 0);
      default: return make_bool(c >= 0);
    }
  }

  Val arith(BinOp op, const Val& a, const Val& b, Type* t, Type* bt, SourceLoc loc) {
    t = conc(t);
    bt = conc(bt);
    if (t->is_pointer()) {
      i64 off = (i64)get_int(b, bt);
      if (op == BinOp::Sub) off = -off;
      return make_ptr(trunc_bits(get_ptr(a) + (u64)(off * elem_size(t)), ps_ * 8));
    }
    if (op == BinOp::Rotl || op == BinOp::Rotr) {
      int w = bits(t);
      u64 mask = w == 64 ? ~0ull : ((1ull << w) - 1);
      u64 x = get_int(a, t) & mask;
      int n = (int)((((i64)get_int(b, bt) % w) + w) % w);
      if (op == BinOp::Rotr) n = (w - n) % w;
      return make_int(t, n == 0 ? x : (((x << n) | (x >> (w - n))) & mask));
    }
    if (op == BinOp::Shl || op == BinOp::Shr) {
      i64 amount = (i64)get_int(b, bt);
      if (amount < 0 || amount >= bits(t))
        err(loc, "shift amount ", amount, " is out of range for ", type_name(t), " (", bits(t), " bits)");
      u64 x = get_int(a, t);
      if (op == BinOp::Shl) return make_int(t, x << amount);
      return make_int(t, sgn(t) ? (u64)((i64)x >> amount) : x >> amount);
    }
    if (t->kind == TypeKind::Float) {
      if (t->bits == 32) {
        float x = (float)get_float(a, t), y = (float)get_float(b, t), r;
        switch (op) {
          case BinOp::Add: r = x + y; break;
          case BinOp::Sub: r = x - y; break;
          case BinOp::Mul: r = x * y; break;
          case BinOp::Div: r = x / y; break;
          default: err(loc, "internal error: bad float operator");
        }
        return make_float(t, r);
      }
      double x = get_float(a, t), y = get_float(b, t), r;
      switch (op) {
        case BinOp::Add: r = x + y; break;
        case BinOp::Sub: r = x - y; break;
        case BinOp::Mul: r = x * y; break;
        case BinOp::Div: r = x / y; break;
        default: err(loc, "internal error: bad float operator");
      }
      return make_float(t, r);
    }
    u64 x = get_int(a, t), y = get_int(b, t);
    bool s = sgn(t);
    switch (op) {
      case BinOp::Add: return make_int(t, x + y);
      case BinOp::Sub: return make_int(t, x - y);
      case BinOp::Mul: return make_int(t, x * y);
      case BinOp::Div:
      case BinOp::Mod: {
        if (y == 0) err(loc, op == BinOp::Div ? "division by zero" : "division by zero (in '%')");
        if (s) {
          i64 sx = (i64)x, sy = (i64)y;
          if (sy == -1 && sx == (i64)sext(u64(1) << (bits(t) - 1), bits(t)))
            err(loc, "integer overflow: ", sx, (op == BinOp::Div ? " / " : " % "), "-1 does not fit in ",
                type_name(t));
          return make_int(t, (u64)(op == BinOp::Div ? sx / sy : sx % sy));
        }
        return make_int(t, op == BinOp::Div ? x / y : x % y);
      }
      case BinOp::BitAnd: return make_int(t, x & y);
      case BinOp::BitOr: return make_int(t, x | y);
      case BinOp::BitXor: return make_int(t, x ^ y);
      default: break;
    }
    err(loc, "internal error: bad integer operator");
  }

  Val eval_binary(Binary* bin) {
    if (bin->op == BinOp::LogAnd || bin->op == BinOp::LogOr) {
      bool l = truth(eval(bin->lhs), bin->lhs->type);
      if (bin->op == BinOp::LogAnd ? !l : l) return make_bool(l);
      return make_bool(truth(eval(bin->rhs), bin->rhs->type));
    }
    Type* lt = conc(bin->lhs->type);
    Type* rt = conc(bin->rhs->type);
    Val a = eval(bin->lhs);
    Val b = eval(bin->rhs);
    switch (bin->op) {
      case BinOp::Eq: case BinOp::Ne: case BinOp::Lt: case BinOp::Le: case BinOp::Gt: case BinOp::Ge:
        return compare(bin->op, a, b, lt, bin->loc);
      default:
        break;
    }
    if (bin->op == BinOp::Sub && lt->is_pointer() && rt->is_pointer()) {
      i64 diff = (i64)(sext(get_ptr(a), ps_ * 8) - sext(get_ptr(b), ps_ * 8));
      return make_int(T.s64, (u64)(diff / elem_size(lt)));
    }
    return arith(bin->op, a, b, lt, rt, bin->loc);
  }

  // Converts the value of `e` to type `to` (casts and implicit conversions).
  Val conversion(Expr* e, Type* to, SourceLoc loc) {
    Type* from = conc(e->type);
    to = conc(to);
    if (to->kind == TypeKind::Any) {
      if (from->kind == TypeKind::Any) return eval(e);
      u64 addr = addr_of(e);
      Val any(sz(T.any_t));
      store_u(any.data(), ps_, in_.type_id(from));
      store_u(any.data() + ps_, ps_, addr);
      return any;
    }
    if (from->kind == TypeKind::Array && to->is_view()) {
      if (from->is_fixed_array()) return make_string(from->count, addr_of(e));  // a view has a string's layout
      auto [count, data] = view_parts(eval(e));
      return make_string(count, data);
    }
    return convert(eval(e), from, to, loc);
  }

  Val convert(const Val& v, Type* from, Type* to, SourceLoc loc) {
    from = conc(from);
    to = conc(to);
    if (from == to || from->underlying() == to->underlying()) return v;  // distinct types: the same bytes
    if (intlike(from) && intlike(to)) return make_int(to, get_int(v, from));
    if (intlike(from) && to->kind == TypeKind::Float) {
      u64 x = get_int(v, from);
      if (to->bits == 32) return make_float(to, sgn(from) ? (float)(i64)x : (float)x);
      return make_float(to, sgn(from) ? (double)(i64)x : (double)x);
    }
    if (from->kind == TypeKind::Float && intlike(to)) {
      // The value, truncated toward zero, must fit (otherwise the compiled
      // program's result would be undefined).
      double d = get_float(v, from);
      bool ok = sgn(to) ? d >= -std::ldexp(1.0, bits(to) - 1) && d < std::ldexp(1.0, bits(to) - 1)
                        : d > -1.0 && d < std::ldexp(1.0, bits(to));
      if (!ok) err(loc, "cannot convert ", d, " to ", type_name(to), " (out of range)");
      return make_int(to, sgn(to) ? (u64)(i64)d : (u64)d);
    }
    if (from->kind == TypeKind::Float && to->kind == TypeKind::Float) return make_float(to, get_float(v, from));
    if (from->kind == TypeKind::Bool && intlike(to)) return make_int(to, v.data()[0] != 0);
    if (intlike(from) && to->kind == TypeKind::Bool) return make_bool(get_int(v, from) != 0);
    if (ptrlike(from) && ptrlike(to)) return make_ptr(get_ptr(v));
    if (ptrlike(from) && intlike(to)) return make_int(to, get_ptr(v));
    if (intlike(from) && ptrlike(to)) return make_ptr(trunc_bits(get_int(v, from), ps_ * 8));
    err(loc, "internal error: unsupported conversion from ", type_name(from), " to ", type_name(to));
  }

  // ------------------------------------------------------------------ calls

  Val eval_call(Call* c) {
    if (c->builtin != Builtin::None) return eval_builtin(c);
    ProcLit* p = nullptr;
    Ident* id = c->callee->kind == NK::Ident ? static_cast<Ident*>(c->callee) : nullptr;
    if (id && id->sym->kind == SymKind::Proc) {
      p = id->sym->proc;
    } else {
      u64 f = get_ptr(eval(c->callee));
      if (f == 0) err(c->loc, "call through a null procedure pointer");
      p = in_.proc_of_id(f);
      if (!p) err(c->loc, "call through an invalid procedure pointer (", hex(f), ")");
    }
    size_t base = args_.size();
    for (Expr* a : c->resolved_args) {
      Val v = eval(a);  // may use args_ itself
      args_.push_back(std::move(v));
    }
    Val r = invoke(p, base, c->loc);
    args_.resize(base);
    return r;
  }

  // Calls p with the arguments args_[base...].
  Val invoke(ProcLit* p, size_t base, SourceLoc loc) {
    if (p->is_foreign)
      err(loc, "cannot call #foreign procedure ", proc_name(p), " at compile time (foreign code is only "
          "available in the compiled program)");
    if (p->elsewhere)
      err(loc, "cannot call #elsewhere procedure ", proc_name(p), " at compile time (it is defined in another object)");
    if (!p->body) err(loc, "internal error: procedure ", proc_name(p), " has no body");
    step(loc);
    if ((int)frames_.size() > Interpreter::kMaxCallDepth)
      err(loc, "compile-time execution exceeded the call depth limit of ", Interpreter::kMaxCallDepth,
          " (infinite recursion?)");
    in_.host.prepare_proc(p);
    Frame f;
    f.proc = p;
    f.call_loc = loc;
    size_t mark = stack_.bytes.size();
    frames_.push_back(&f);
    for (size_t i = 0; i < p->params.size(); ++i) {
      Symbol* s = p->params[i]->syms[0];
      u64 a = alloc_stack(s->type, p->params[i]->loc);
      store(a, args_[base + i], loc);
      bind(s, a);
    }
    Flow fl = exec_scoped(p->body->stmts);
    if (fl != Flow::Return && !p->type->returns.empty())
      err(p->loc, "procedure ", proc_name(p), " ended without returning a value");
    frames_.pop_back();
    stack_.bytes.resize(mark);
    return std::move(f.ret);
  }

  // ------------------------------------------------------------------ built-ins

  // print / sprint: the formatted text, as the runtime's format() makes it.
  std::string format(Call* c) {
    auto& a = c->resolved_args;
    std::string fmt = read_string(eval(a[0]), a[0]->loc);
    std::vector<std::pair<Type*, u64>> args;  // the Any values
    if (c->spread_args) {  // `..array`: Any values in memory
      auto [count, data] = view_parts(eval(a[1]));
      for (i64 i = 0; i < (i64)count; ++i) {
        u64 any = data + (u64)(i * 2 * ps_);
        args.push_back({in_.type_of_id(load_ptr(any, c->loc)), load_ptr(any + (u64)ps_, c->loc)});
      }
    } else {
      for (size_t i = 1; i + 1 < a.size(); ++i) {
        Val any = eval(a[i]);
        args.push_back({in_.type_of_id(get_ptr(any, 0)), get_ptr(any, ps_)});
      }
    }
    std::string out;
    size_t next = 0, start = 0;
    for (size_t i = 0; i < fmt.size(); ++i) {
      if (fmt[i] != '%') continue;
      out.append(fmt, start, i - start);
      if (i + 1 < fmt.size() && fmt[i + 1] == '%') {
        out += '%';
        ++i;
      } else if (next < args.size()) {
        print_value(out, args[next].first, args[next].second, 0, c->loc);
        ++next;
      } else {
        out += '%';
      }
      start = i + 1;
    }
    out.append(fmt, start, std::string::npos);
    return out;
  }

  static void fmt_u64(std::string& o, u64 v) { o += std::to_string(v); }
  static void fmt_s64(std::string& o, i64 v) { o += std::to_string(v); }

  // Matches out_f64 in the runtime.
  static void fmt_f64(std::string& o, double x) {
    if (x != x) {
      o += "NaN";
      return;
    }
    if (x < 0 || (x == 0 && std::signbit(x))) {
      o += '-';
      x = -x;
    }
    if (x > 1.7976931348623157e308) {
      o += "inf";
      return;
    }
    int exp10 = 0;
    if (x >= 1e15) {
      while (x >= 10.0) {
        x /= 10.0;
        ++exp10;
      }
    }
    u64 ip = (u64)x;
    double frac = x - (double)ip;
    u64 fp = (u64)(frac * 1000000.0 + 0.5);
    if (fp >= 1000000) {
      ip += 1;
      fp -= 1000000;
    }
    fmt_u64(o, ip);
    if (fp) {
      char digits[6];
      for (int i = 5; i >= 0; --i) {
        digits[i] = (char)('0' + fp % 10);
        fp /= 10;
      }
      int n = 6;
      while (n > 0 && digits[n - 1] == '0') --n;
      o += '.';
      o.append(digits, (size_t)n);
    }
    if (exp10) {
      o += "e+";
      fmt_u64(o, (u64)exp10);
    }
  }

  void print_enum(std::string& o, Type* t, u64 addr, SourceLoc loc) {
    i64 val = (i64)get_int(load(addr, t, loc), t);
    if (!t->is_flags) {
      for (auto& m : t->members)
        if ((i64)m.value == val) {
          o += m.name;
          return;
        }
      fmt_s64(o, val);
      return;
    }
    if (val == 0) {
      for (auto& m : t->members)
        if (m.value == 0) {
          o += m.name;
          return;
        }
      o += "0";
      return;
    }
    u64 rest = (u64)val;
    bool first = true;
    for (auto& m : t->members) {
      u64 bitsv = (u64)m.value;
      if (bitsv && (rest & bitsv) == bitsv) {
        if (!first) o += " | ";
        o += m.name;
        rest &= ~bitsv;
        first = false;
      }
    }
    if (rest) {
      if (!first) o += " | ";
      fmt_u64(o, rest);
    }
  }

  // Matches print_value in the runtime.
  // As print_members in the runtime: anonymous members are shown inline.
  void print_members(std::string& o, Type* t, u64 addr, int depth, bool& first, SourceLoc loc) {
    size_t n = t->is_union && !t->fields.empty() ? 1 : t->fields.size();
    for (size_t i = 0; i < n; ++i) {
      const StructField& f = t->fields[i];
      if (f.anonymous) {
        print_members(o, conc(f.type), addr + (u64)f.offset, depth, first, loc);
        continue;
      }
      if (f.type->kind == TypeKind::Void) continue;  // a marker
      if (!first) o += ", ";
      first = false;
      print_value(o, f.type, addr + (u64)f.offset, depth + 1, loc);
    }
  }

  void print_value(std::string& o, Type* t, u64 addr, int depth, SourceLoc loc) {
    if (!t) {
      o += "(unknown)";
      return;
    }
    if (depth > 32) {
      o += "...";
      return;
    }
    t = conc(t);
    switch (t->kind) {
      case TypeKind::Void: o += "void"; return;
      case TypeKind::Bool: o += *at(addr, 1, loc) ? "true" : "false"; return;
      case TypeKind::Int: {
        u64 v = get_int(load(addr, t, loc), t);
        if (t->is_signed) fmt_s64(o, (i64)v);
        else fmt_u64(o, v);
        return;
      }
      case TypeKind::Float: fmt_f64(o, get_float(load(addr, t, loc), t)); return;
      case TypeKind::String: o += read_string(load(addr, t, loc), loc); return;
      case TypeKind::Pointer:
      case TypeKind::Proc: {
        u64 p = load_ptr(addr, loc);
        o += p ? hex(p) : "null";
        return;
      }
      case TypeKind::Array: {
        i64 count;
        u64 data;
        if (t->is_fixed_array()) {
          count = t->count;
          data = addr;
        } else {
          std::tie(count, data) = view_parts(load(addr, t, loc));
        }
        o += '[';
        for (i64 i = 0; i < count; ++i) {
          if (i) o += ", ";
          print_value(o, t->elem, data + (u64)(i * sz(t->elem)), depth + 1, loc);
        }
        o += ']';
        return;
      }
      case TypeKind::Struct: {
        o += '{';
        bool first = true;
        print_members(o, t, addr, depth, first, loc);
        o += '}';
        return;
      }
      case TypeKind::Enum: print_enum(o, t, addr, loc); return;
      case TypeKind::Any: {
        Val any = load(addr, t, loc);
        print_value(o, in_.type_of_id(get_ptr(any, 0)), get_ptr(any, ps_), depth + 1, loc);
        return;
      }
      case TypeKind::TypeT: {
        Type* ty = in_.type_of_id(load_ptr(addr, loc));
        o += ty ? type_name(ty) : "(null type)";
        return;
      }
      default: o += "(unknown)"; return;
    }
  }

  void write_out(const std::string& s, bool to_stderr) {
    FILE* f = to_stderr ? stderr : stdout;
    std::fwrite(s.data(), 1, s.size(), f);
    std::fflush(f);
  }

  // ---- allocation (as in codegen: through __allocate once the program uses
  // the context, otherwise the heap directly)

  enum Mode { ALLOCATE = 0, RESIZE = 1, FREE = 2 };

  // An allocation with the Allocator at `allocator` (0: context.allocator).
  u64 allocate(Mode mode, i64 size, i64 old_size, u64 old, u64 allocator, SourceLoc loc) {
    ProcLit* p = in_.host.allocate_proc();
    if (!p) {
      switch (mode) {
        case ALLOCATE: return heap_alloc(size, loc);
        case RESIZE: return heap_realloc(old, size, loc);
        case FREE: heap_free(old, loc); return 0;
      }
    }
    const auto& ps = p->type->params;
    size_t base = args_.size();
    args_.push_back(make_int(ps[0], (u64)mode));
    args_.push_back(make_int(T.s64, (u64)size));
    args_.push_back(make_int(T.s64, (u64)old_size));
    args_.push_back(make_ptr(old));
    args_.push_back(make_ptr(allocator));
    Val r = invoke(p, base, loc);
    args_.resize(base);
    return get_ptr(r);
  }
  u64 allocator_arg(Call* c) { return c->allocator ? addr_of(c->allocator) : 0; }

  // New / NewArray of `size` bytes of t: as the compiled program does, with
  // __allocate_aligned when t is aligned more than the heap guarantees.
  u64 allocate_for(Type* t, i64 size, u64 allocator, SourceLoc loc) {
    if (al(t) <= T.heap_align()) return allocate(ALLOCATE, size, 0, 0, allocator, loc);
    ProcLit* p = in_.host.allocate_aligned_proc();
    if (!p || !in_.host.allocate_proc()) return heap_alloc(size, loc, al(t));
    size_t base = args_.size();
    args_.push_back(make_int(T.s64, (u64)size));
    args_.push_back(make_int(T.s64, (u64)al(t)));
    args_.push_back(make_ptr(allocator));
    Val r = invoke(p, base, loc);
    args_.resize(base);
    return get_ptr(r);
  }

  // As __ojay_array_reserve in the runtime.
  void reserve(u64 arr, int64_t esz, i64 needed, SourceLoc loc, bool exact = false, Type* elem = nullptr) {
    i64 allocated = load_i64(arr + (u64)dyn_allocated_off(), loc);
    if (allocated >= needed) return;
    i64 cap = needed;
    if (!exact) {
      cap = allocated * 2;
      if (cap < 8) cap = 8;
      if (cap < needed) cap = needed;
    }
    u64 allocator = arr + (u64)dyn_allocator_off();
    // Items it does not own (a baked #run result: allocated 0): copied into new memory.
    u64 borrowed = allocated == 0 ? load_ptr(arr + 8, loc) : 0;
    if (borrowed) store_ptr(arr + 8, 0, loc);
    u64 data;
    if (in_.host.allocate_proc()) {
      // The array keeps the allocator it first grew with: context.allocator then.
      if (load_ptr(allocator, loc) == 0) {
        u64 ctx = context_addr(loc);  // context.allocator is the Context's first member
        std::memmove(at(allocator, 2 * ps_, loc), at(ctx, 2 * ps_, loc), (size_t)(2 * ps_));
      }
      if (elem && al(elem) > T.heap_align()) {  // a new aligned block, as the runtime does
        u64 old = load_ptr(arr + 8, loc);
        data = allocate_for(elem, cap * esz, allocator, loc);
        i64 n = load_i64(arr, loc) * esz;
        if (old && n > 0) std::memmove(at(data, n, loc), at(old, n, loc), (size_t)n);
        if (old) allocate(FREE, 0, 0, old, allocator, loc);
      } else {
        data = allocate(RESIZE, cap * esz, allocated * esz, load_ptr(arr + 8, loc), allocator, loc);
      }
    } else if (elem && al(elem) > T.heap_align()) {
      u64 old = load_ptr(arr + 8, loc);
      data = heap_alloc(cap * esz, loc, al(elem));
      i64 n = load_i64(arr, loc) * esz;
      if (old && n > 0) std::memmove(at(data, n, loc), at(old, n, loc), (size_t)n);
      heap_free(old, loc);
    } else {
      data = heap_realloc(load_ptr(arr + 8, loc), cap * esz, loc);
    }
    if (borrowed) {
      i64 n = load_i64(arr, loc) * esz;
      if (n > 0) std::memmove(at(data, n, loc), at(borrowed, n, loc), (size_t)n);
    }
    store_ptr(arr + 8, data, loc);
    store_i64(arr + (u64)dyn_allocated_off(), cap, loc);
  }

  // The memory a dynamic array owns (null for a baked one: allocated 0).
  u64 owned_data(u64 arr, SourceLoc loc) {
    return load_i64(arr + (u64)dyn_allocated_off(), loc) > 0 ? load_ptr(arr + 8, loc) : 0;
  }

  Val math1(Builtin b, const Val& x, Type* t) {
    double d = get_float(x, t);
    if (conc(t)->bits == 32) {
      float f = (float)d, r = 0;
      switch (b) {
        case Builtin::Sqrt: r = std::sqrt(f); break;
        case Builtin::Floor: r = std::floor(f); break;
        case Builtin::Ceil: r = std::ceil(f); break;
        case Builtin::Round: r = std::round(f); break;
        case Builtin::Sin: r = std::sin(f); break;
        case Builtin::Cos: r = std::cos(f); break;
        case Builtin::Tan: r = std::tan(f); break;
        case Builtin::Exp: r = std::exp(f); break;
        case Builtin::Log: r = std::log(f); break;
        default: break;
      }
      return make_float(t, r);
    }
    double r = 0;
    switch (b) {
      case Builtin::Sqrt: r = std::sqrt(d); break;
      case Builtin::Floor: r = std::floor(d); break;
      case Builtin::Ceil: r = std::ceil(d); break;
      case Builtin::Round: r = std::round(d); break;
      case Builtin::Sin: r = std::sin(d); break;
      case Builtin::Cos: r = std::cos(d); break;
      case Builtin::Tan: r = std::tan(d); break;
      case Builtin::Exp: r = std::exp(d); break;
      case Builtin::Log: r = std::log(d); break;
      default: break;
    }
    return make_float(t, r);
  }

  Val eval_builtin(Call* c) {
    auto& a = c->resolved_args;
    SourceLoc loc = c->loc;
    switch (c->builtin) {
      case Builtin::Print: {
        std::string s = format(c);
        bool to_stderr = a.back() && truth(eval(a.back()), a.back()->type);
        write_out(s, to_stderr);
        return make_int(T.s64, s.size());
      }
      case Builtin::Sprint: {
        std::string s = format(c);
        u64 data = allocate(ALLOCATE, (int64_t)s.size() + 1, 0, 0, allocator_arg(c), loc);
        if (!s.empty()) std::memcpy(at(data, (int64_t)s.size(), loc), s.data(), s.size());
        return make_string((i64)s.size(), data);
      }
      case Builtin::WriteString: {
        std::string s = read_string(eval(a[0]), loc);
        bool to_stderr = a[1] && truth(eval(a[1]), a[1]->type);
        write_out(s, to_stderr);
        return Val();
      }
      case Builtin::Alloc: {
        i64 n = (i64)get_int(eval(a[0]), a[0]->type);
        return make_ptr(allocate(ALLOCATE, n, 0, 0, allocator_arg(c), loc));
      }
      case Builtin::Free: {
        Val v = eval(a[0]);
        allocate(FREE, 0, 0, a[0]->type->is_pointer() ? get_ptr(v) : view_parts(v).second, allocator_arg(c), loc);
        return Val();
      }
      case Builtin::Realloc: {
        u64 p = get_ptr(eval(a[0]));
        i64 n = (i64)get_int(eval(a[1]), a[1]->type);
        i64 old = (i64)get_int(eval(a[2]), a[2]->type);
        return make_ptr(allocate(RESIZE, n, old, p, allocator_arg(c), loc));
      }
      case Builtin::RawAlloc: return make_ptr(heap_alloc((i64)get_int(eval(a[0]), a[0]->type), loc));
      case Builtin::RawAllocAligned: {
        i64 n = (i64)get_int(eval(a[0]), a[0]->type);
        return make_ptr(heap_alloc(n, loc, (i64)get_int(eval(a[1]), a[1]->type)));
      }
      case Builtin::RawFree: heap_free(get_ptr(eval(a[0])), loc); return Val();
      case Builtin::HeapCall: {
        i64 mode = (i64)get_int(eval(a[0]), a[0]->type);
        i64 size = (i64)get_int(eval(a[1]), a[1]->type);
        i64 old_size = (i64)get_int(eval(a[2]), a[2]->type);
        u64 old = get_ptr(eval(a[3]));
        u64 heap = get_ptr(eval(a[4]));
        return make_ptr(heap_call(mode, size, old_size, old, heap, loc));
      }
      case Builtin::CodeToNodes: return code_to_nodes((int64_t)load_u(eval(a[0]).data(), 8), loc);
      case Builtin::NodesToCode: return nodes_to_code(get_ptr(eval(a[0])), loc);
      case Builtin::CompilerIntercept:
        {
          int64_t w = (int64_t)get_int(eval(a[0]), a[0]->type);
          in_.host.compiler_intercept(w, load_u(eval(a[1]).data(), 1) != 0, loc);
        }
        return Val();
      case Builtin::CompilerWaitForMessage: return wait_for_message(loc);
      case Builtin::WorkspaceCall: {
        int op = (int)get_int(eval(a[0]), a[0]->type);
        int64_t w = (int64_t)get_int(eval(a[1]), a[1]->type);
        Val v = eval(a[2]);
        i64 n = (i64)load_u(v.data(), 8);
        u64 d = load_u(v.data() + 8, ps_);
        std::string text = n > 0 ? std::string((const char*)at(d, n, loc), (size_t)n) : std::string();
        Val r(8);
        store_u(r.data(), 8, (u64)in_.host.workspace_call(op, w, text, loc));
        return r;
      }
      case Builtin::WorkspaceString: {
        int op = (int)get_int(eval(a[0]), a[0]->type);
        int64_t w = (int64_t)get_int(eval(a[1]), a[1]->type);
        std::string text = in_.host.workspace_string(op, w, loc);
        return make_string((i64)text.size(), text.empty() ? 0 : intern(text, loc));
      }
      case Builtin::AddBuildString: {
        Val v = eval(a[0]);
        i64 n = (i64)load_u(v.data(), 8);
        u64 d = load_u(v.data() + 8, ps_);
        std::string text = n > 0 ? std::string((const char*)at(d, n, loc), (size_t)n) : std::string();
        bool is_file = load_u(eval(a[1]).data(), 1) != 0;
        eval(a[2]);
        in_.host.compiler_add_build_string(text, is_file, loc);
        return Val();
      }
      case Builtin::RawRealloc: {
        u64 p = get_ptr(eval(a[0]));
        i64 n = (i64)get_int(eval(a[1]), a[1]->type);
        eval(a[2]);  // the old size: known from the allocation
        return make_ptr(heap_realloc(p, n, loc));
      }
      case Builtin::New: {
        u64 p = allocate_for(c->type_arg, sz(c->type_arg), allocator_arg(c), loc);
        if (!c->no_init && needs_default(c->type_arg)) store(p, default_val(c->type_arg, loc), loc);
        else if (!c->no_init && sz(c->type_arg)) std::memset(at(p, sz(c->type_arg), loc), 0, (size_t)sz(c->type_arg));
        return make_ptr(p);
      }
      case Builtin::NewArray: {
        Type* et = c->type_arg;
        i64 n = (i64)get_int(eval(a[0]), a[0]->type);
        if (n < 0) err(loc, "NewArray with a negative count (", n, ")");
        u64 p = allocate_for(et, n * sz(et), allocator_arg(c), loc);
        if (c->no_init) {
          // left as it is
        } else if (!needs_default(et)) {
          if (n * sz(et) > 0) std::memset(at(p, n * sz(et), loc), 0, (size_t)(n * sz(et)));
        } else {
          Val d = default_val(et, loc);
          for (i64 i = 0; i < n; ++i) store(p + (u64)(i * sz(et)), d, loc);
        }
        return make_string(n, p);
      }
      case Builtin::ArrayAdd: {
        Type* et = c->type_arg;
        u64 arr = get_ptr(eval(a[0]));
        Val value;
        bool has_value = a.size() == 2;
        if (has_value) value = eval(a[1]);  // evaluated before growing
        i64 count = load_i64(arr, loc);
        reserve(arr, sz(et), count + 1, loc, false, et);
        u64 slot = load_ptr(arr + 8, loc) + (u64)(count * sz(et));
        if (has_value) store(slot, value, loc);
        else if (needs_default(et)) store(slot, default_val(et, loc), loc);
        store_i64(arr, count + 1, loc);
        return has_value ? Val() : make_ptr(slot);
      }
      case Builtin::ArrayReserve: {
        u64 arr = get_ptr(eval(a[0]));
        i64 n = (i64)get_int(eval(a[1]), a[1]->type);
        reserve(arr, sz(c->type_arg), n, loc, true, c->type_arg);
        return Val();
      }
      case Builtin::ArrayFree: {
        if (!conc(a[0]->type)->is_dynamic()) {  // a view: freed with context.allocator
          allocate(FREE, 0, 0, view_parts(eval(a[0])).second, 0, loc);
          return Val();
        }
        u64 arr = addr_of(a[0]);  // freed with its own allocator
        allocate(FREE, 0, 0, owned_data(arr, loc), arr + (u64)dyn_allocator_off(), loc);
        return Val();
      }
      case Builtin::ArrayReset: {
        u64 arr = get_ptr(eval(a[0]));
        allocate(FREE, 0, 0, owned_data(arr, loc), arr + (u64)dyn_allocator_off(), loc);
        std::memset(at(arr, dyn_allocator_off(), loc), 0, (size_t)dyn_allocator_off());  // it keeps its allocator
        return Val();
      }
      case Builtin::Assert: {
        if (truth(eval(a[0]), a[0]->type)) return Val();
        std::string msg = a[1] ? read_string(eval(a[1]), a[1]->loc) : "";
        std::string where;
        if (a[2]) where = " at " + read_string(eval(a[2]), a[2]->loc) + ":" +
                          std::to_string((i64)get_int(eval(a[3]), a[3]->type));
        err(loc, "assertion failed", where, msg.empty() ? "" : ": ", msg);
      }
      case Builtin::CommandLineArguments:
        return make_string(0, 0);  // compile time: no program arguments (a view has a string's layout)
      case Builtin::Exit: {
        i64 code = (i64)get_int(eval(a[0]), a[0]->type);
        err(loc, "exit(", code, ") was called during compile-time execution");
      }
      case Builtin::Memcpy: {
        u64 dst = get_ptr(eval(a[0]));
        u64 src = get_ptr(eval(a[1]));
        i64 n = (i64)get_int(eval(a[2]), a[2]->type);
        if (n < 0) err(loc, "memcpy with a negative size (", n, ")");
        if (n) std::memmove(at(dst, n, loc), at(src, n, loc), (size_t)n);
        return Val();
      }
      case Builtin::Memset: {
        u64 dst = get_ptr(eval(a[0]));
        u64 v = get_int(eval(a[1]), a[1]->type);
        i64 n = (i64)get_int(eval(a[2]), a[2]->type);
        if (n < 0) err(loc, "memset with a negative size (", n, ")");
        if (n) std::memset(at(dst, n, loc), (int)(v & 0xff), (size_t)n);
        return Val();
      }
      case Builtin::ToCString: {
        std::string s = read_string(eval(a[0]), loc);
        u64 p = allocate(ALLOCATE, (int64_t)s.size() + 1, 0, 0, 0, loc);
        if (!s.empty()) std::memcpy(at(p, (int64_t)s.size(), loc), s.data(), s.size());
        at(p + s.size(), 1, loc)[0] = 0;
        return make_ptr(p);
      }
      case Builtin::Sqrt: case Builtin::Floor: case Builtin::Ceil: case Builtin::Round: case Builtin::Sin:
      case Builtin::Cos: case Builtin::Tan: case Builtin::Exp: case Builtin::Log:
        return math1(c->builtin, eval(a[0]), c->type);
      case Builtin::Pow:
      case Builtin::Atan2: {
        Type* t = conc(c->type);
        double x = get_float(eval(a[0]), t), y = get_float(eval(a[1]), t);
        if (t->bits == 32) {
          float r = c->builtin == Builtin::Pow ? std::pow((float)x, (float)y) : std::atan2((float)x, (float)y);
          return make_float(t, r);
        }
        return make_float(t, c->builtin == Builtin::Pow ? std::pow(x, y) : std::atan2(x, y));
      }
      case Builtin::VolatileLoad:
      case Builtin::VolatileStore:
        err(loc, c->builtin == Builtin::VolatileLoad ? "volatile_load" : "volatile_store",
            " accesses memory-mapped hardware, which does not exist during compile-time execution");
      case Builtin::SizeOf:
        return make_int(T.s64, (u64)sz(c->type_arg));
      case Builtin::TypeOf:
      case Builtin::TypeInfo:
        return make_ptr(in_.type_id(c->type_arg));
      case Builtin::InitializerOf:
        return eval(c->resolved_args[0]);
      default:
        err(loc, "this built-in procedure is not available during compile-time execution");
    }
  }
};

}  // namespace

Interpreter::Interpreter(TypeTable& types, const SourceManager& sm, InterpHost& host)
    : impl_(std::make_unique<Impl>(types, sm, host)) {}

Interpreter::~Interpreter() = default;

ConstValue Interpreter::run(Expr* e, SourceLoc run_loc, bool want_result) {
  ConstValue out;
  auto body = [&] {
    Machine m(*impl_, run_loc);
    out = m.run(e, want_result);
  };
  with_big_stack(body);
  return out;
}

}  // namespace ojay
